#include "EditorApplication.h"
#include "EditorGraphics.h"   // the project's copy of the graphics fields
#include "ImporterCommon.h"   // Importer::setAutoLodOnImport
#include "LandscapeFarBake.h"  // the baked far landscape in the editor
#include <Window/Window.h>           // hiddenWindowRequested — no OS windows of ImGui's own
#include <ContentManager/HAsset.h>   // asset type of a just-saved file
#include <ContentManager/GpuArrayCook.h>   // texture arrays cooked for the GPU on load
#include <cstring>
#include <Diagnostics/EngineProfiler.h> // HE_DUMP_GPUTIME turns live GPU timing on
#include "AssetThumbnailCache.h" // renderer-owned Content-Browser tiles (freed on shutdown)
#include "ProjectHubPanel.h"     // the Hub's card pictures (freed on shutdown)
#include "ProjectThumbnail.h"    // the picture a project is closed on
#include "CollabPresenceBar.h"   // ditto for the collaboration avatars
#include "EditorUI.h"
#include "EditorTabs.h"            // retarget / dedupe the open asset tabs
#include "AssetIdentity.h"        // an asset's identity is its UUID, not the tab's path string
#include "ProjectPreflight.h"      // engine-content check in front of the first project open
#include "TeamSyncView.h"          // a conflict notification opens its window
#include "SceneDiskWatch.h"        // the open scene's file stamp: our own save is not a pull
#include "EditorTheme.h"           // the brand palette every piece of chrome derives from
#include "EditorWidgets.h"         // mouseCursorForUI
#include "LevelScriptPanel.h"      // kTabPath — the level script is a virtual tab
#include "HorizonCodeClassPanel.h" // the class tabs an MCP client may author
#include "UIEditorPanel.h"         // …and the Designer tabs it may author widgets in
#include "InputAssetPanel.h"       // …and the Input Asset tabs it must not write behind
#include "MaterialEditorPanel.h"   // …and the Material Editor tabs, for the same reason
#include "GameInstancePanel.h"     // kTabPath — same, for the project graph
#include "CppClassEditorPanel.h"   // isCppSourceAsset (the Source/ tree)
#include "EditorAssetTypeCache.h"  // .hasset header sniff (the TYPE, not the extension)
#include "ConsolePanel.h"          // the log sink behind Window ▸ Console
#include "HcExecTrace.h"           // the runtime's exec listener behind the node highlighting
#include "HcEditorUtil.h"          // the audio-bus pin dropdown
#include "ThemeAssetPanel.h"       // applyProjectTheme — the project's theme, in the editor
#include "TypeAssetPanel.h"        // the MCP type tools ask this tab whether it is dirty
#include "ParticleGraphEditorPanel.h"        // …and the MCP particle tools ask this one
#include "AnimatorStateMachineEditorPanel.h" // …and the animator tools these two
#include "BlendSpacePanel.h"
#include "SkeletalMeshEditorPanel.h"         // …and the clip tools this one, by CLIP path
#include "CinematicPanel.h"                  // …and the sequence tools this one
#include "PlannerBoardView.h"
#include "PlannerPanel.h"                    // ...and the Planner tools reach the tab's workspace through this one
#include "PlannerWorkspace.h"                // its saved hook: planner edits sync like saves
#include "TaskBoardPanel.h"                  // …and the task tools edit through this one's board
#include "ViewportPanel.h"         // appendGroundGrid — the scene view's scale reference
#include <HorizonScene/CellPhysics.h>  // cellHolds: the play physics world waits for unbuilt cells
#include <HorizonScene/CellSplit.h>    // the HE_DUMP_PLAYCELLS witness splits its own scene
#include "StreamingDebugView.h"    // a split scene's streaming cells in the scene view
#include "LandscapeWorldTools.h"   // a finished tile-landscape pack build is taken in here
#include "CameraBookmarks.h"       // the digit-key views, persisted with the camera
#include "EditorShortcuts.h"       // the rebound keys, persisted the same way
#include "ShortcutsPage.h"         // …under the key the Preferences page writes them to
#include "ViewportViewMode.h"      // HE_DUMP_VIEWMODE / HE_DUMP_GBUFFER → HE::ViewMode
#include "EditorBackendChoice.h"   // HE_DUMP_RHI against the config's RHI
#include "StructuralSync.h"        // which new entities get a create, and what one covers
#include "McpBridge.h"             // the listener m_mcp points at
#include "McpToolsApi.h"           // the engine API, turned into tools by the registry itself
#include "McpCameraGizmos.h"       // the MCP clients' screenshot cameras, drawn in the viewport
#include "ViewportOverlays.h"      // selection boxes + collider outlines, shared with the dump
#include "SplineTool.h"            // Spline mode: the tool's state for the overlay, the dump witness
#include <HorizonScene/SplineCurve.h> // the witness aims its hover at a point on the curve
#include <glm/gtc/matrix_transform.hpp> // perspective — the witness's mouse-to-ground view
#include "ExportDialogPanel.h"     // the packing worker the MCP build tools start
#include "GameLogicBuildPanel.h"   // …and the native compile they start the other way
#include "BuildProgressDialog.h"   // …and the one window both of them report into
#include "HcFallbackReport.h"      // which classes an export had to ship interpreted
#include "EditorRewards.h"         // setSystemMotionQuery — Reduced Motion's "Follow System"
#include "EditorSystemMotion.h"    // …and the system query it follows
#include "ProjectLaunchOpen.h"     // a .heproj double-clicked in the file manager
#include "HeprojRegistration.h"    // …and the editor making .heproj its own at start
#include "SelfUpdateDialog.h"      // …and dropping what older updates left beside the install
#include "HorizonVersion.h"
#include <Diagnostics/Profiler.h>
#include <Application/AppIcon.h>    // hePngWrite — the HE_DUMP_SCENEIMAGE witness writes a PNG
#include <Platform/ProjectWriteGate.h>   // the export lock: refuse a save while a pack is reading the files
#include <Platform/PathSafety.h>    // an asset path off the wire must stay in the project
#include <Platform/Process.h>       // git config for the identity fix
#include <Diagnostics/Log.h>
#ifdef HE_HAVE_LIBSSH2
#include <ContentSync/EngineContentSync.h> // EngineContent manifest fetch, driven by the SFTP probe
#include <ContentSync/ContentServerClient.h> // Thema 194: the new HTTP content server, checked alongside the SFTP probe
#include "EngineContentPublishDialog.h"    // takeRunSucceeded / shutdown
#endif
#ifdef HE_HAVE_LIBSSH2
static void installContentSyncFailureListener();   // defined with the SFTP probe below
#endif
static void onProjectWriteRefused(const char* what);   // ProjectWriteGate handler, below
#include <HorizonScene/HorizonScene.h>
#include <HorizonCode/HcClassResolve.h>
#include <HorizonScene/Components/EnvironmentComponent.h>
#include <HorizonScene/Components/CameraComponent.h>
#include <HorizonScene/Components/AudioSourceComponent.h>  // HE_DUMP_ICONTEST witness
#include <HorizonScene/Components/TransformComponent.h>
#include <HorizonScene/TransformHierarchy.h>  // world pose composed from the parent chain
#include <HorizonScene/Components/LightComponent.h>
#include <HorizonScene/Components/MeshComponent.h>
#include <HorizonScene/Components/MaterialComponent.h>
#include <ContentManager/DefaultAssets.h>
#include <Types/TypeRegistry.h>    // project-open refresh of struct/enum defs
#include <Scripting/ScriptTypes.h> // setScriptLogTag — the project's script log prefix
#include <Hpak/ProjectExporter.h>  // sceneUuidForPath + levelScriptKeyForUuid: the level script's key in PIE
#include <CppTypesHeaderGen.h>     // Source/Generated/GameTypes.h (C++ projects)
#include <MaterialGraph/AutoLandscapeMaterial.h>
#include <MaterialGraph/MaterialGraph.h>
#include <MaterialGraph/UIEffectMaterials.h>   // HE_DUMP_UITEST=effects
#include <HorizonRendering/GiLandscape.h>   // HE_DUMP_AUTOLANDMIRROR: the GI auto entry
#include <material/MaterialShaderLibrary.h> // HE_DUMP_MATPRECOMPILE witness
#include <material/MaterialShaderBake.h>
#include <glm/gtc/quaternion.hpp>
#include <HorizonScene/TerrainSystem.h>
#include <HorizonScene/TrailSystem.h>
#include <HorizonScene/TerrainPaint.h>
#include <HorizonScene/TerrainSculpt.h>
#include <HorizonScene/TerrainGenerate.h>
#include <HorizonScene/WaterBrush.h>
#include <HorizonScene/WaterLake.h>
#include <HorizonScene/WaterMesh.h>
#include <HorizonScene/WaterSpray.h>
#include <HorizonScene/WaterQuery.h>
#include <HorizonScene/Components/TerrainComponent.h>
#include <HorizonScene/Components/LandscapeWorldComponent.h>   // HE_DUMP_TILEWORLD
#include <HorizonScene/Components/LandscapeStampComponent.h>   // HE_DUMP_STAMP
#include <HorizonScene/Components/FoliageComponent.h>   // HE_DUMP_FOLIAGETEST witness
#include <HorizonScene/FoliageSystem.h>
#include <HorizonScene/LayerMeshPresets.h>   // HE_DUMP_AUTOLANDMESHES witness
#include "AutoLodDialog.h"                    // HE_AUTOLOD_BAKE witness
#include <HorizonScene/LandscapeHlod.h>        // HE_DUMP_HLODBAKE / HE_DUMP_HLODFAR witnesses
#include <HorizonScene/LandscapeHlodBaker.h>
#include <HorizonScene/RvtProducer.h>
#include <HorizonScene/RvtLandscape.h>
#include <HorizonScene/RvtBaseBake.h>           // HE_DUMP_RVTBASE witness
#include <MaterialGraph/RvtSplit.h>   // matSetRvtEnabled
#include <HorizonScene/AnimationSystem.h>
#include <HorizonScene/AnimationBlendSystem.h>
#include <HorizonScene/AnimationStateMachineSystem.h>
#include <HorizonScene/PropertyAnimationSystem.h>
#include <HorizonScene/NavigationSystem.h>
#include <HorizonScene/ParticleSystem.h>
#include <HorizonScene/WeatherSystem.h>
#include <HorizonScene/WorldWidgetSystem.h>
#include <HorizonRendering/WorldWidgetPlates.h>
#include <HorizonScene/RopeTrailSystem.h>
#include <HorizonScene/Components/RopeComponent.h>
#include <HorizonScene/Components/TrailComponent.h>
#include <HorizonScene/SceneSystems.h>
#include <HorizonScene/RootMotion.h>
#include <HorizonScene/SequenceSystem.h>
#include <HorizonScene/AnimationNotify.h>              // kNotifyDominanceAlpha — which half of a blend leads
#include <HorizonScene/AnimationPreview.h>             // rootMotionPath — the line under the selected figure
#include <HorizonScene/AnimationIk.h>                  // findJointByName — the head the look-at line starts at
#include <HorizonScene/Components/RootMotionComponent.h>
#include <HorizonScene/Components/SkeletalMeshComponent.h>
#include <HorizonScene/Components/AnimatorComponent.h>
#include <HorizonScene/Components/AnimatorBlendComponent.h>
#include <HorizonScene/Components/AnimatorStateMachineComponent.h>
#include <HorizonScene/ScriptContext.h>
#include <HorizonScene/HcWatchEvents.h>            // Scripting.HorizonCode.watchVariable delivery
#include <HorizonScene/CollisionSystem.h>
#include <HorizonScene/AnimationNotifySystem.h>
#include <HorizonScene/TimerSystem.h>
#include <HorizonScene/StorageEvents.h>
#include <HorizonScene/PlatformEvents.h>
#include <HorizonScene/AntiCheat/AntiCheatEvents.h>   // OnCheatDetected through every frontend
#include <HorizonScene/Net/NetEvents.h>               // the session's events, likewise
#include <HorizonScene/WidgetScriptEvents.h>           // the widgets' events, for Lua/Python
#include <HorizonScene/ScriptApi.h>
#include <HorizonScene/EngineApi.h>
#include <HorizonScene/EnvironmentPush.h>      // makeEnvironmentSettings (shared with the game runtime)
#include <HorizonScene/WaterRipples.h>         // pushRipples + the HE_DUMP_WATERRIPPLE witness's RippleField
#include <HorizonScene/FlyCameraController.h>  // free-fly PIE camera (shared with the game runtime)
#include <HorizonScene/CameraRigController.h>  // first/third person rig (shared with the game runtime)
#include <HorizonScene/Components/ScriptComponent.h>
#include <HorizonScene/Components/CameraRigComponent.h>  // HE_DUMP_COOKTEST witness
#include <HorizonScene/Components/SaveStateComponent.h>  // HE_DUMP_COOKTEST witness
#include <HorizonScene/CookedStatic.h>                   // HE_DUMP_COOKTEST row witness
#include <ContentManager/Assets.h>
#include <Renderer/RendererFactory.h>
#include <DebugDraw/DebugDraw.h>
#include <Diagnostics/Logger.h>
#include <SDL3/SDL.h>

#include <chrono>
#include <cmath>
#include <algorithm>
#include <functional>               // the host services a Ctx carries (see g_host)
#include <filesystem>
#include <string>
#include <array>
#include <future>
#include <thread>
#include <cstdlib>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <vector>
#include <nlohmann/json.hpp>

// stb_image — declaration only (implementation in stb_image_impl.cpp)
#include "vendor/stb_image.h"

#ifdef HE_IMGUI_ENABLED
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_opengl3.h>
#ifdef _WIN32
#include <SDL3/SDL.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_dx12.h>
#include "DeferredSlotFreeList.h" // the SRV heap's free-list, deferred behind a fence
#include <d3d11.h>
#include <d3d12.h>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;
// Backend renderer headers — included only in this translation unit
#include <Backends/D3D11/D3D11Renderer.h>
#include <Backends/D3D12/D3D12Renderer.h>
// Modern folder/file picker (IFileOpenDialog)
#include <shobjidl.h>

// ─── Free-list SRV descriptor heap allocator for D3D12 ImGui ─────────────────
// The pattern from the official ImGui DX12 example, plus a deferred free: a
// freed slot only comes back once a fence signalled on the queue at free time
// has passed, i.e. once no submitted frame can still read its descriptor (see
// DeferredSlotFreeList.h — the viewport re-registration on a Dock-Splitter drag
// used to get its own slot straight back and rewrite it under a running frame,
// Thema 113). Must be kept alive for the entire ImGui lifetime.
struct D3D12DescriptorHeapAllocator
{
	ID3D12DescriptorHeap*       Heap            = nullptr;
	D3D12_CPU_DESCRIPTOR_HANDLE HeapStartCpu    = {};
	D3D12_GPU_DESCRIPTOR_HANDLE HeapStartGpu    = {};
	UINT                        Increment       = 0;
	DeferredSlotFreeList        Slots;
	ID3D12CommandQueue*         Queue           = nullptr; // not owned (the renderer's)
	ID3D12Fence*                Fence           = nullptr;
	HANDLE                      FenceEvent      = nullptr;
	UINT64                      FenceValue      = 0;

	void Create(ID3D12Device* device, ID3D12DescriptorHeap* heap, ID3D12CommandQueue* queue)
	{
		Heap = heap;
		D3D12_DESCRIPTOR_HEAP_DESC desc = heap->GetDesc();
		HeapStartCpu  = heap->GetCPUDescriptorHandleForHeapStart();
		HeapStartGpu  = heap->GetGPUDescriptorHandleForHeapStart();
		Increment     = device->GetDescriptorHandleIncrementSize(desc.Type);
		Slots.reset((int)desc.NumDescriptors);
		// Without a fence (no queue, or CreateFence failed) frees are immediate,
		// which is the old behaviour — worse, but not worse than before.
		if (queue && SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&Fence))))
		{
			Queue      = queue;
			FenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		}
	}
	void Destroy()
	{
		// ImGui_ImplDX12_Shutdown just freed its textures, each with a Signal
		// still queued; the renderer's own flush comes later (Application.cpp,
		// m_renderer->Shutdown). Let those land before the fence goes away.
		if (Fence && FenceEvent && Fence->GetCompletedValue() < FenceValue &&
		    SUCCEEDED(Fence->SetEventOnCompletion(FenceValue, FenceEvent)))
			WaitForSingleObject(FenceEvent, INFINITE);
		if (Fence)      { Fence->Release(); Fence = nullptr; }
		if (FenceEvent) { CloseHandle(FenceEvent); FenceEvent = nullptr; }
		Queue = nullptr;
		Heap  = nullptr;
		Slots.clear();
	}

	void Alloc(D3D12_CPU_DESCRIPTOR_HANDLE* out_cpu, D3D12_GPU_DESCRIPTOR_HANDLE* out_gpu)
	{
		if (Fence) Slots.reclaim(Fence->GetCompletedValue());
		int idx = -1;
		if (!Slots.alloc(idx) && Fence && Slots.hasPending())
		{
			// Every free slot is still parked behind a frame in flight: wait for
			// the oldest one rather than fail — a few ms, and only on a heap that
			// is otherwise full.
			const UINT64 v = Slots.oldestPending();
			if (Fence->GetCompletedValue() < v && FenceEvent &&
			    SUCCEEDED(Fence->SetEventOnCompletion(v, FenceEvent)))
				WaitForSingleObject(FenceEvent, INFINITE);
			Slots.reclaim(Fence->GetCompletedValue());
			Slots.alloc(idx);
		}
		IM_ASSERT(idx >= 0 && "ImGui D3D12 SRV heap exhausted");
		if (idx < 0) { out_cpu->ptr = 0; out_gpu->ptr = 0; return; }
		out_cpu->ptr = HeapStartCpu.ptr + (SIZE_T)(idx * Increment);
		out_gpu->ptr = HeapStartGpu.ptr + (UINT64)(idx * Increment);
	}
	void Free(D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE gpu)
	{
		int idx = (int)((cpu.ptr - HeapStartCpu.ptr) / Increment);
		// The signal lands behind everything already submitted, so the fence
		// passes it once the last frame that could name this slot is done.
		if (Queue && Fence && SUCCEEDED(Queue->Signal(Fence, FenceValue + 1)))
			Slots.retire(idx, ++FenceValue);
		else
			Slots.release(idx);
		(void)gpu;
	}
};
#endif
#ifdef HE_IMGUI_VULKAN_ENABLED
#include <vulkan/vulkan.h>
#include <imgui_impl_vulkan.h>
#include <Backends/Vulkan/VulkanRenderer.h>
#endif
#ifdef HE_IMGUI_METAL_ENABLED
#include "ImGuiMetalBridge.h"
#include <Backends/Metal/MetalRenderer.h>
#endif
#endif // HE_IMGUI_ENABLED

// File-local alias. It used to arrive transitively from the public
// HorizonRendering/ShaderManager.h, which declared it at global scope and so
// leaked `fs` into every consumer of that header. Must stay outside the
// backend #ifdefs — the non-Metal builds use it too.
namespace fs = std::filesystem;

namespace
{
// HE_DUMP_UITEST=world built its scene (HE_DUMP_WORLDLIVE then changes it during the capture).
bool s_worldPlateWitness = false;
// ── The host half of every HE::impl::Ctx this file builds ─────────────────────
// The editor's twin of the block in GameApplication.cpp, and deliberately the
// same shape: what a Ctx carries that belongs to the APPLICATION rather than to
// the current scene or play session. Filled once in OnInit; the scene-scoped
// handles (world, physics, content) stay per-call, because entering and leaving
// play mode replaces the physics world.
//
// One place builds a Ctx here, which is the whole point: a call site that
// assembles its own leaves fields out, and a left-out field is not an error but
// a silent neutral return — eleven audio rows behaved that way for as long as
// nobody filled `audio`.
struct HostCtxParts
{
	AudioEngine*          audio    = nullptr;
	HorizonCode::Runtime* runtime  = nullptr;
	EntityHost*           entities = nullptr;
	// "Create/destroy an object of this class" as this host means it — the very
	// lambdas the HorizonCode services get, so a spawn from a Create Object
	// node, from Lua and from Python is one operation and not three.
	std::function<uint32_t(const std::string&, const float*, const float*)> createObject;
	std::function<void(uint32_t)> destroyObject;
	std::function<void()>         quit;
	// Two of the four window rows, and deliberately not the other two.
	//
	// windowSize and requestRedraw are answerable here: a previewed graph asking
	// how big its surface is deserves a number rather than a silent zero, and
	// asking for a frame is what an event-driven app does (A2).
	//
	// setWindowTitle and setWindowSize stay UNBOUND on purpose, and so do
	// minimize/maximize (plan F3). A graph running in the preview must not
	// rename, resize, minimise or maximise the editor — that is not the window
	// it thinks it is talking to. Unbound is an ordinary state here: the row
	// logs once and does nothing, which is the honest answer to "this host will
	// not do that".
	std::function<glm::vec2()> windowSize;
	std::function<void()>      requestRedraw;
	// The anti-cheat host (preview mode), so a graph's Respond To Report and a
	// Lua onCheatDetected reach the same object here as in the shipped game.
	HE::AntiCheat::AntiCheatHost* antiCheat = nullptr;
	// The multiplayer session, for the reason the anti-cheat host above is here:
	// a previewed graph's Host Session and a Lua lobby script must reach the
	// same session in the preview as in the shipped game.
	NetGameSession* net = nullptr;
};
// One editor per process; cleared in OnShutdown so nothing here outlives the
// object its lambdas capture.
HostCtxParts g_host;

// The editor's half of every Ctx, and what Lua and Python get through
// ScriptContext::HostServices::bindCtx, so a previewed script reaches exactly
// what a previewed graph does — the window size and a redraw, and NOT the tray,
// the menu bar or a second window (see Ctx for why the editor leaves those out).
void bindHostCtx(HE::impl::Ctx& c)
{
	c.audio         = g_host.audio;
	c.runtime       = g_host.runtime;
	c.entities      = g_host.entities;
	c.createObject  = g_host.createObject;
	c.destroyObject = g_host.destroyObject;
	c.requestQuit   = g_host.quit;
	c.windowSize    = g_host.windowSize;
	c.requestRedraw = g_host.requestRedraw;
	c.antiCheat     = g_host.antiCheat;
	c.net           = g_host.net;
}

// The only Ctx factory in this file. `self` is the calling HorizonCode instance
// (0 for everything that is not a graph — the PIE scene-request pump, Lua,
// Python).
HE::impl::Ctx apiCtx(HorizonWorld* world, PhysicsWorld* physics, ContentManager* content,
                    uint32_t self = 0)
{
	HE::impl::Ctx c;
	c.world   = world;
	c.physics = physics;
	c.content = content;
	c.self    = self;
	bindHostCtx(c);
	return c;
}
} // namespace

std::string getRHIName(HE::RendererBackend backend)
{
	switch (backend)
	{
	case HE::RendererBackend::OpenGL: return "OpenGL";
	case HE::RendererBackend::D3D11: return "D3D11";
	case HE::RendererBackend::D3D12: return "D3D12";
	case HE::RendererBackend::Vulkan: return "Vulkan";
	case HE::RendererBackend::Metal: return "Metal";
	case HE::RendererBackend::Software: return "Software";
	default: return "Unknown";
	}
}

EditorApplication::EditorApplication(std::string startupPath)
	: HE::Application(std::move(startupPath))
	, m_mcp(std::make_unique<HE::Ed::McpBridge>())
{
}

EditorApplication::~EditorApplication()
{
	// Before any member goes: stopping the bridge reports every connection to
	// the client-gone hooks, and the lock hook reaches m_mcpLocks and m_collab,
	// which are not all declared before m_mcp. OnShutdown normally did this
	// already, and stop() is then a no-op.
	m_mcp->stop();
}

// The remembered window (config.json keys WindowX/Y/W/H/Maximized). A config
// from before this existed has none of them: WindowW stays 0 → not valid.
static HE::Ed::SavedWindowPlacement loadSavedWindowPlacement(const GlobalState& gs)
{
	HE::Ed::SavedWindowPlacement s;
	s.normal.x  = gs.getCustomConfigInt("WindowX", 0);
	s.normal.y  = gs.getCustomConfigInt("WindowY", 0);
	s.normal.w  = gs.getCustomConfigInt("WindowW", 0);
	s.normal.h  = gs.getCustomConfigInt("WindowH", 0);
	s.maximized = gs.getCustomConfigBool("WindowMaximized", false);
	s.valid     = s.normal.w > 0 && s.normal.h > 0;
	return s;
}

// Usable bounds of every display, primary first. Needs SDL's video subsystem,
// which Window::Init has up by the time resolveRect runs.
static std::vector<HE::Ed::PlacementRect> usableDisplayRects()
{
	std::vector<HE::Ed::PlacementRect> out;
	const SDL_DisplayID primary = SDL_GetPrimaryDisplay();
	int n = 0;
	SDL_DisplayID* ids = SDL_GetDisplays(&n);
	auto add = [&](SDL_DisplayID id)
	{
		SDL_Rect r{};
		if (SDL_GetDisplayUsableBounds(id, &r) && r.w > 0 && r.h > 0)
			out.push_back({ r.x, r.y, r.w, r.h });
	};
	if (primary) add(primary);
	for (int i = 0; ids && i < n; ++i)
		if (ids[i] != primary) add(ids[i]);
	SDL_free(ids);
	return out;
}

HE::ApplicationConfig EditorApplication::GetConfig() const
{
	HE::ApplicationConfig cfg;
	cfg.windowprops.title  = "Horizon Engine Editor  " HE_VERSION_FULL;
	cfg.windowprops.width  = 1600;
	cfg.windowprops.height = 900;
	cfg.windowprops.vsync  = true;
	cfg.windowprops.mode   = HE::WindowMode::Windowed;
	// Last session's size, position and maximized state. Not in a hidden run:
	// that is a script's window, and it must neither move nor depend on where
	// the person last left theirs. Wayland cannot report or set a position, so
	// there only the size and the maximized state come back.
	if (!HE::hiddenWindowRequested())
	{
		const HE::Ed::SavedWindowPlacement saved = loadSavedWindowPlacement(*m_globalState);
		cfg.windowprops.resolveRect = [saved](HE::WindowProps& wp)
		{
			const HE::Ed::ResolvedWindowPlacement r =
				HE::Ed::resolveWindowPlacement(saved, usableDisplayRects());
			if (!r.applied) return;
			const char* drv = SDL_GetCurrentVideoDriver();
			wp.restoreRect     = true;
			wp.restorePosition = r.setPosition && !(drv && std::strcmp(drv, "wayland") == 0);
			wp.x = r.rect.x;  wp.y = r.rect.y;
			wp.width  = static_cast<uint32_t>(r.rect.w);
			wp.height = static_cast<uint32_t>(r.rect.h);
			wp.startMaximized = r.maximized;
		};
	}
	// The config's RHI, unless HE_DUMP_RHI forces another one (EditorBackendChoice.h).
	cfg.backend = HE::Ed::resolveEditorBackend(m_globalState->getSelectedRHI(),
	                                           std::getenv("HE_DUMP_RHI"));
	// Every editor build on this machine shares one config.json, so a dev build with
	// Vulkan can leave RHI=Vulkan behind for a release build without it — whose window
	// then asked SDL for Vulkan and aborted on start. Such a choice falls back.
	if (!RendererFactory::Available(cfg.backend))
	{
#ifdef __APPLE__
		const HE::RendererBackend fallback = HE::RendererBackend::Metal;
#else
		const HE::RendererBackend fallback = HE::RendererBackend::OpenGL;
#endif
		static bool warned = false;   // GetConfig runs more than once per start
		if (!std::exchange(warned, true))
			HE_LOG_WARN(Editor, "EditorApplication: RHI '%s' is not in this build — using '%s'",
			            getRHIName(cfg.backend).c_str(), getRHIName(fallback).c_str());
		cfg.backend = fallback;
	}

	// ── Startup splash ──────────────────────────────────────────────────────
	// The EDITOR asks for one; it is off by default in HorizonCore so that a
	// shipped game does not open a window with our logo in it (see SplashConfig).
	// Same HC_Logo.png the Project Hub and the macOS menu bar load, from the
	// EditorDeps tree the post-build step drops next to the executable.
	cfg.splash.enabled  = true;
	cfg.splash.title    = "Horizon Engine Editor";
	cfg.splash.subtitle = HE_VERSION_FULL;
	{
		const char* basePath = SDL_GetBasePath();
		cfg.splash.logoPath = std::string(basePath ? basePath : "") + "Images/HC_Logo.png";
	}
	// A headless dump run has nobody to show it to, and on CI there may be no
	// display to put it on at all.
	if (const char* p = std::getenv("HE_DUMP_PATH"); p && *p)
		cfg.splash.enabled = false;

	return cfg;
}

std::unique_ptr<IRenderer> EditorApplication::CreateRenderer()
{
	m_backend = GetConfig().backend;
	HE_LOG_INFO(Editor, "%s", "EditorApplication: creating renderer");
	return RendererFactory::Create(m_backend);
}

// The prefix every script log line of THIS project carries (HE::scriptLogLine).
// The editor is where the two ends meet: ProjectScriptLanguage lives in the tool
// layer, the log tag in HE_Core, and neither may include the other — so the
// translation happens here, in the application that knows both.
static const char* scriptLogTagFor(ProjectScriptLanguage lang)
{
	switch (lang)
	{
	case ProjectScriptLanguage::Lua:    return "[Lua] ";
	case ProjectScriptLanguage::Python: return "[Python] ";
	// A C++ project also authors HorizonCode graphs, so this tag sits on Print
	// lines that a graph produced. It still says "[C++] ", because the tag names
	// the PROJECT's language, not the node that spoke — and native game logic
	// reaches the very same sink (EngineApi's `log` registry line goes to
	// ScriptApi::log), so "[HC] " would mislabel every one of those. Which of
	// the two spoke is already in the log CATEGORY: HorizonCode vs Script.
	case ProjectScriptLanguage::Cpp:    return "[C++] ";
	case ProjectScriptLanguage::HorizonCode:
	default:                            return "[HC] ";
	}
}

static void registerProjectFileTypeAtStartup(GlobalState& gs);   // below, after Init

// The project this start was asked to open, if any (ProjectLaunchOpen.h).
// Windows and Linux hand it over as an argument; every argument that is not one
// is said in the log and otherwise left alone. macOS sends an open event
// instead, and at launch that event is usually already waiting in SDL's queue
// by now (the splash pumps it) — so it is PEEKED here, not taken: it still
// reaches OnEvent on the first frame, finds its project open and does nothing.
// That way the first project load is the right one, instead of the last
// session's project followed by a switch. `askedForProject` says a .heproj was
// named but cannot be opened (moved, deleted): that is still a request, so the
// caller shows the Hub with the reason rather than the last project.
static std::string pickLaunchProject(const std::vector<std::string>& args,
                                     bool& askedForProject)
{
	std::error_code ec;
	const std::filesystem::path cwd = std::filesystem::current_path(ec);
	ProjectLaunchOpen::LaunchPick pick = ProjectLaunchOpen::pickFromArguments(args, cwd);
	askedForProject = !pick.project.empty();
	for (const auto& [arg, why] : pick.rejected)
	{
		HE_LOG_WARN(Editor, "EditorApplication: launch argument '%s' %s — not opened",
		            arg.c_str(), ProjectLaunchOpen::describe(why));
		if (why == ProjectLaunchOpen::PathError::NotFound ||
		    why == ProjectLaunchOpen::PathError::NotAFile)
			askedForProject = true;
	}
	for (const std::string& p : pick.ignored)
		HE_LOG_WARN(Editor, "EditorApplication: launch argument '%s' not opened — the editor "
		                    "opens one project at a time", p.c_str());
	if (!pick.project.empty()) return pick.project;

	SDL_PumpEvents();
	SDL_Event evs[16];
	const int n = SDL_PeepEvents(evs, 16, SDL_PEEKEVENT, SDL_EVENT_DROP_FILE, SDL_EVENT_DROP_FILE);
	for (int i = 0; i < n; ++i)
	{
		if (evs[i].drop.windowID != 0 || !evs[i].drop.data) continue;
		// Unopenable ones are not said here: OnEvent says it when it gets there.
		const ProjectLaunchOpen::ParsedPath p = ProjectLaunchOpen::parse(evs[i].drop.data, cwd);
		if (p.ok()) return p.path;
	}
	return {};
}

void EditorApplication::OnInit()
{
	// An audio-bus pin's dropdown (Settings.Audio.setVolume): the open project's buses.
	HcEditorUtil::setAudioBusSource([this]
	{
		std::vector<std::string> out{ HE::impl::settings::kMaster };
		for (const HE::AudioBusDef& d : m_projectManager.currentProject().audioBuses.buses) out.push_back(d.name);
		return out;
	});
	// A received collaboration snapshot replaces the whole world. Selection and
	// undo history still hold entity handles from the world that just went away,
	// so acting on them afterwards would touch freed storage.
	// Everything the session learns that the user did not ask for — a peer that
	// could not apply a delete, a denied request, an asset nobody answered about
	// before the session ended — goes to the one editor-wide channel rather than
	// into a log line nobody has open. Set before any callback below can fire.
	m_collab.setNotifications(&m_notifications);
	m_team.setNotifications(&m_notifications);
	m_teamSync.setNotifications(&m_notifications);
	// A conflict notification's Resolve opens the conflict window (in Source Control).
	m_teamSync.setOnResolve([](const HE::Sc::TeamSyncService::Lost& l) { TeamSyncView::openConflict(l); });
	m_taskTeam.setLink(&m_taskTeamLink);
	m_taskTeam.setNotifications(&m_notifications);
	TaskBoardPanel::setTeam(&m_taskTeam);
	// A planner or task board edit writes its file at once: that is a save, and with the team
	// server keeping the project it goes to the team like a scene save (debounced there).
	TaskBoardPanel::setSavedHook([this](const std::filesystem::path& f) { plannerFileSaved(f); });
	HE::Planner::Workspace::setSavedHook([this](const std::filesystem::path& f) { plannerFileSaved(f); });
	m_teamSync.setOpenFolder([](const std::filesystem::path& dir) {
		const std::string url = "file://" + dir.generic_string();
		SDL_OpenURL(url.c_str());
	});
	// A file the editor holds unsaved edits for is not overwritten from the
	// team server: written, its base would move to the teammate's version and
	// the next save would replace that version silently. Left alone, the save
	// is merged on the server against what it was edited from.
	m_teamSync.setKeepLocal([this](const std::string& projectRelPath) {
		const std::string root = projectRoot();
		if (root.empty()) return false;
		const std::filesystem::path full = (std::filesystem::path(root) / projectRelPath).lexically_normal();
		if (!m_currentScenePath.empty() && sceneHasUnsavedChanges() &&
		    std::filesystem::path(m_currentScenePath).lexically_normal() == full)
			return true;
		return EditorUI::tabHasUnsavedEdits(full.generic_string());
	});

	// The same channel, reachable from everywhere else: worker threads, download
	// callbacks and static panel helpers post through HE::Ed::notify() because
	// they have no AppContext to reach m_notifications through. Cleared in
	// OnShutdown before this object dies.
	HE::Ed::setGlobalNotifications(&m_notifications);

	// Rumble reaches the pads through Input, which the script API cannot see.
	// Installed once; whether a request gets through is the per-frame gate's
	// call (OnRender), which keeps it shut outside play. Removed in OnShutdown.
	HE::impl::input::setRumbleSink({
		[this](float low, float high, uint32_t ms) { return input().rumble(low, high, ms); },
		[this](float l, float r, uint32_t ms)      { return input().rumbleTriggers(l, r, ms); },
		[this]()                                   { input().stopRumble(); } });

	// And the catch-all underneath both: every HE_LOG_ERROR in the engine becomes
	// a notification, so a failure nobody thought to report by hand still reaches
	// the user instead of scrolling past in a file they do not have open. It
	// throttles itself — see NotificationStore::attachToEngineLog.
	m_notifications.attachToEngineLog();
	// The project's files are read by an export for as long as it runs: saves,
	// imports and file operations are refused meanwhile (ProjectWriteGate.h).
	HE::ProjectWriteGate::install(&BuildProgressDialog::exportRunning, &onProjectWriteRefused);

#ifdef HE_HAVE_LIBSSH2
	// And the EngineContent sync's own failures, which the library can only report
	// to a listener — see installContentSyncFailureListener.
	installContentSyncFailureListener();
#endif

	// The other reading of the same stream, and the complement of the bell: every
	// record at every level, unthrottled, in a window (ConsolePanel.h). Attached
	// here rather than when the panel first opens, so opening it AFTER something
	// went wrong still shows what went wrong.
	ConsolePanel::attachToEngineLog();

	// ── Structural replication ───────────────────────────────────────────────
	// The editor creates and deletes entities from many places (outliner menus,
	// drag & drop, prefab drops, terrain tools). Rather than hooking every one of
	// them — and inevitably missing some — the change is detected by diffing the
	// entity set, which is complete by construction.
	m_collab.onRemoteCreate([this](std::uint32_t parentHandle,
	                               const std::vector<std::uint8_t>& blob) -> std::uint32_t {
		if (!m_editorWorld) return 0;
		const Entity parent = parentHandle
			? static_cast<Entity>(static_cast<entt::id_type>(parentHandle))
			: entt::null;
		SceneSerializer serializer;
		// preserveIds: every peer must know this subtree under the SAME entity
		// uuids, because all later edits arrive addressed by them.
		const Entity created =
			serializer.instantiatePrefab(*m_editorWorld, blob, parent, /*preserveIds=*/true);
		if (created == entt::null) return 0;
		// The fresh handle is recorded by CollabController against the sender's
		// network id — which is what makes handle-stable instantiation
		// unnecessary in the first place.
		//
		// The whole subtree, not just the root. instantiatePrefab returns one
		// entity but may have created a dozen, and every one it created that is
		// not recorded here looks brand new to syncStructuralChanges on the very
		// next frame — so this editor would publish the sender's own children
		// straight back at them as creates of its own, and the sender, which
		// instantiates with preserveIds and does not dedupe by uuid, would build
		// a second copy of them. One dropped prefab, echoing.
		HE::Ed::markSubtreeKnown(m_editorWorld->registry(), created,
		                         /*isLocalOnly=*/{}, m_structureKnown);
		return static_cast<std::uint32_t>(entt::to_integral(created));
	});

	m_collab.onRemoteComponents([this](std::uint32_t handle,
	                                   const std::vector<std::uint8_t>& blob) {
		if (!m_editorWorld) return;
		const auto e = static_cast<Entity>(static_cast<entt::id_type>(handle));
		if (!m_editorWorld->registry().valid(e)) return;
		// Replace, not update: every blob on this wire is a whole entity's state
		// (serializeEntityComponents at the sender, from every build that ever
		// sent one), so a component it lacks was removed over there. A
		// landscape's grids are the exception: they travel as patches
		// (TerrainSync), so the blob has none and ours stay.
		HE::Ed::TerrainSync::replaceKeepingGrids(*m_editorWorld, e, blob);
		// Mark the transform dirty so the renderer rebuilds its matrix; other
		// components are read fresh each frame.
		if (auto* tc = m_editorWorld->registry().try_get<TransformComponent>(e))
			tc->dirty = true;
	});

	// A peer shaped, painted or planted a landscape, or our own patch came back
	// from the host (TerrainSync.h: the echo is what orders ours against theirs).
	m_collab.onRemoteTerrainPatch([this](std::uint32_t handle,
	                                     const HE::Net::CollabSession::TerrainPatch& p,
	                                     bool own) {
		if (own) { m_terrainSync.acknowledge(p.seq); return; }
		if (!m_editorWorld || handle == 0) return;
		const auto e = static_cast<Entity>(static_cast<entt::id_type>(handle));
		if (!m_terrainSync.applyRemote(*m_editorWorld, e, p)) return;
		// Settings change the component blob of an entity we may be holding;
		// it is theirs, so it must not go back out as our edit.
		if ((p.field & ~HE::Ed::TerrainSync::kWholeGrid) == HE::Ed::TerrainSync::Settings)
			m_collab.rememberComponents(handle,
			                            HE::Ed::TerrainSync::serializeWithoutGrids(*m_editorWorld, e));
	});

	m_collab.onRemoteDestroy([this](std::uint32_t handle) {
		if (!m_editorWorld) return;
		const auto e = static_cast<Entity>(static_cast<entt::id_type>(handle));
		if (!m_editorWorld->registry().valid(e)) return;
		m_selection.remove(e);
		forgetStructureOf(e);
		m_editorWorld->destroyEntity(e);
	});

	m_collab.onRemoteReparent([this](std::uint32_t handle, std::uint32_t parentHandle,
	                                 const float* t) {
		if (!m_editorWorld) return;
		auto& reg = m_editorWorld->registry();
		const auto e = static_cast<Entity>(static_cast<entt::id_type>(handle));
		if (!reg.valid(e)) return;
		const Entity parent = parentHandle
			? static_cast<Entity>(static_cast<entt::id_type>(parentHandle))
			: m_editorWorld->rootEntity();
		m_editorWorld->reparentEntity(e, parent);
		// Echo protection, the counterpart of the m_structureKnown.erase in
		// onRemoteDestroy: the diff compares against this record, and without it
		// the next pass would publish the peer's move straight back at them.
		m_structureParent[e] = HE::Ed::structParentOf(reg, e);
		// The sender's local transform under the new parent (Group keeps the
		// world pose, so it changed); without it the entity would jump.
		if (t)
			if (auto* tc = reg.try_get<TransformComponent>(e))
			{
				tc->position = glm::vec3(t[0], t[1], t[2]);
				tc->rotation = glm::vec3(t[3], t[4], t[5]);
				tc->scale    = glm::vec3(t[6], t[7], t[8]);
				tc->dirty    = true;
			}
		m_editorWorld->markHierarchyDirty();
	});

	// ── Per-user undo/redo for the session ───────────────────────────────────
	// Undo becomes an ordinary edit that is republished, not a snapshot
	// restore — see CollabUndo.h.
	m_collabUndo.setHandlers(
		[this](std::uint64_t subject, const float v[9]) {
			if (!m_editorWorld) return;
			auto& reg = m_editorWorld->registry();
			// Subjects are uuid-derived; only the controller can map one back.
			const std::uint32_t handle = m_collab.entityForNetId(subject);
			if (handle == 0) return;
			const auto e = static_cast<entt::entity>(static_cast<entt::id_type>(handle));
			if (!reg.valid(e)) return;
			if (auto* tc = reg.try_get<TransformComponent>(e))
			{
				tc->position = glm::vec3(v[0], v[1], v[2]);
				tc->rotation = glm::vec3(v[3], v[4], v[5]);
				tc->scale    = glm::vec3(v[6], v[7], v[8]);
				tc->dirty    = true;
				// Publishing it is what makes the undo visible to everyone —
				// it travels as a normal change, not as a rewind.
				const float p[3] = { v[0], v[1], v[2] };
				const float r[3] = { v[3], v[4], v[5] };
				const float s[3] = { v[6], v[7], v[8] };
				m_collab.publishTransform(subject, p, r, s, 0);
			}
		},
		[this](const std::string& path, const std::vector<std::uint8_t>& bytes) {
			applyAssetBytes(path, bytes);
			m_collab.publishAsset(path, contentManager().resolveSavePath(path));
		},
		[this](std::uint64_t subject) { return m_collab.ownsLock(subject); });

	// The structural half (MCP commands record these through CollabUndoSink).
	// Never set before, so a session Ctrl+Z on such an entry popped it and did
	// nothing. Each one is a plain world edit: the structural diff publishes a
	// create, destroy or re-parent the same way it publishes the user's own,
	// which is what makes an undo "just another change" for the peers.
	const auto entityOf = [this](std::uint64_t subject) -> Entity {
		const std::uint32_t h = subject ? m_collab.entityForNetId(subject) : 0;
		const Entity e = h ? static_cast<Entity>(static_cast<entt::id_type>(h)) : entt::null;
		return (m_editorWorld && e != entt::null && m_editorWorld->registry().valid(e))
			? e : entt::null;
	};
	m_collabUndo.setStructuralHandlers(
		[this, entityOf](std::uint64_t subject, const std::vector<std::uint8_t>& subtree,
		                 std::uint64_t parentSubject) {
			if (!m_editorWorld || entityOf(subject) != entt::null) return;   // already back
			SceneSerializer serializer;
			// preserveIds: it returns under the identity the peers name it by.
			serializer.instantiatePrefab(*m_editorWorld, subtree, entityOf(parentSubject),
			                             /*preserveIds=*/true);
			m_editorWorld->markHierarchyDirty();
		},
		[this, entityOf](std::uint64_t subject) {
			const Entity e = entityOf(subject);
			if (e == entt::null) return;
			if (withoutPeerHeld({ e }, "removed by undo").empty()) return;
			m_selection.remove(e);
			m_editorWorld->destroyEntity(e);
		},
		[this, entityOf](std::uint64_t subject, std::uint64_t parentSubject) {
			const Entity e = entityOf(subject);
			if (e == entt::null) return;
			const Entity p = entityOf(parentSubject);
			m_editorWorld->reparentEntity(e, p != entt::null ? p : m_editorWorld->rootEntity());
			m_editorWorld->markHierarchyDirty();
		},
		[this, entityOf](std::uint64_t subject, const std::vector<std::uint8_t>& bytes) {
			const Entity e = entityOf(subject);
			if (e == entt::null) return;
			// Both sides of a Components entry are whole states (EditorCommands
			// records them so), so the undo can take a component away again.
			// A landscape's grids in it come back here too; TerrainSync sends them.
			HE::Ed::TerrainSync::replaceKeepingGrids(*m_editorWorld, e, bytes);
			if (auto* tc = m_editorWorld->registry().try_get<TransformComponent>(e))
				tc->dirty = true;
			m_collab.publishComponents(static_cast<std::uint32_t>(entt::to_integral(e)),
			                           HE::Ed::TerrainSync::serializeWithoutGrids(*m_editorWorld, e));
		});

	// ── Authored-asset sync ──────────────────────────────────────────────────
	// Every asset type funnels through ContentManager::saveAsset, so one hook
	// covers HorizonCode graphs, materials, UI widgets, particle and animator
	// graphs and scenes alike.
	// Which asset a panel state or a peer's key means is decided by its UUID, and
	// where that asset lives right now is this ContentManager's answer.
	HE::Ed::AssetIdentity::bind(&contentManager());
	contentManager().setOnAssetSaved(
		[this](const std::string& relPath, const std::string& fullPath) {
			m_collab.publishAsset(relPath, fullPath);
			// A save the user (or an MCP client) asked for is the moment the host
			// keeps the session's state (CollabSettle.h); the session's own
			// once-a-second autosave of a held tab is only traffic.
			if (!m_collabAutosaveWrite) m_collab.noteLocalSave(relPath);
			// With the team server keeping the history, a save is the moment to
			// sync (debounced, so Save All is one revision).
			if (!m_collabAutosaveWrite) m_teamSync.noteSaved();
			// An application's preview shows the saved assets, so a save is the
			// signal to rebuild it. Only for the kinds that change what the
			// preview DOES — a texture or a font swaps itself in through the
			// content manager, and restarting for one would throw away the app's
			// state for nothing.
			if (!m_projectManager.currentProject().appProject) return;
			uint16_t type = 0;
			if (!HAsset::readAssetTypeFromFile(fullPath, type)) return;
			switch (static_cast<HE::AssetType>(type))
			{
			case HE::AssetType::Widget:
			case HE::AssetType::HorizonCodeClass:
			case HE::AssetType::Script:
				m_appPreviewRestartPending = true;
				break;
			default: break;
			}
		});

	// Host: a settling document's state goes to this disk. Only the scene is not
	// there yet; every asset key was written as its file arrived (or, for the
	// GameInstance graph, on every applied delta).
	m_collab.setSettlePersist([this](const std::string& key, HE::Ed::CollabSettle::Reason) {
		return key == HE::Ed::CollabSettle::kSceneKey ? persistSessionScene() : true;
	});
	// ...and once it is there, it is what the team server commits when the
	// project hands its history to the server (sourceControl.mode =
	// "teamServer"); GitController drops it otherwise.
	m_collab.onSessionSettled([this](const std::vector<HE::Ed::CollabSettle::Settled>& settled) {
		std::vector<std::string> keys;
		keys.reserve(settled.size());
		for (const auto& s : settled) keys.push_back(s.key);
		m_git.handOverToTeamServer(keys, m_collab.lastSettledMs());
	});

	m_collab.onAssetLockDenied([this](const std::string& relPath) {
		// Someone else won the lock race by a round trip. Their state is the
		// agreed one; ours is a fork a few hundred milliseconds deep — reload
		// the tab from disk and let the read-only banner explain the rest.
		EditorUI::reloadAssetTabFromDisk(contentManager().resolveSavePath(relPath));
	});

	// A peer's item-level edit — patched into the open document, no file touched.
	// This is what makes their graph/designer edits appear live instead of a
	// second later via the file.
	m_collab.onRemoteDocDeltas(
		[this](const std::string& relPath,
		       const std::vector<HE::Net::CollabSession::DocDelta>& batch) {
			applyRemoteDocDeltas(relPath, batch);
		});

	// Arbitrating a create means asking the disk whether a name is free, and the
	// controller has no idea where the content root or the Source tree are. Same
	// resolution applyAssetBytes uses, containment check included — so a path
	// that would leave the project resolves to nothing here too, and the host
	// refuses the create instead of testing some stray name against the disk.
	m_collab.setLocalPathResolver([this](const std::string& key) {
		return collabLocalPath(key);
	});

	// An asset is addressed by the UUID in its file, not by its path: a lock, a
	// claim and a frame survive a rename, and a peer's edit finds the file wherever
	// it lives here now. Both directions answer from the same place the peers
	// share — the file's own header, via the ContentManager's registry.
	m_collab.setAssetIdentityResolvers(
		[this](const std::string& key) -> HE::UUID {
			const std::string full = collabLocalPath(key);
			return full.empty() ? HE::UUID{} : HE::Ed::AssetIdentity::uuidFor(full);
		},
		[this](std::uint64_t subject) { return keyForCollabSubject(subject); });
	m_collab.setProjectFingerprintProvider([this] { return collabProjectFingerprint(); });

	// An approved delete or rename. Fires on every peer INCLUDING the host, so
	// there is one implementation of "this happened" rather than two that have
	// to agree.
	m_collab.onRemoteAssetOp([this](HE::Net::CollabSession::AssetOp op,
	                                const std::string& relPath,
	                                const std::string& newRelPath, bool folder) {
		using Op = HE::Net::CollabSession::AssetOp;
		const std::string full = collabLocalPath(relPath);
		if (full.empty()) return;      // refused by the containment check
		std::error_code ec;
		if (op == Op::Create)
		{
			// Folders only — an asset arrives with its bytes down the other path.
			std::filesystem::create_directories(full, ec);
			m_contentRefreshPending = true;
			return;
		}
		const bool isDelete = op == Op::Delete;
		if (isDelete && folder)
		{
			// Everything under it goes, which is what the host approved. The
			// type and thumbnail caches are keyed by path and every one of them
			// is now stale, so both go wholesale rather than being walked.
			std::filesystem::remove_all(full, ec);
			EditorAssetTypeCache::invalidateAll();
			AssetThumbnailCache::clear();
			// Any tab under the folder is showing a file that no longer exists.
			// The separator matters: a bare prefix test also matches a SIBLING
			// whose name merely starts the same way, so deleting "Mat" would
			// close every tab under "Materials".
			const std::string prefix = full + "/";
			// Closing the tab is not enough: the PANEL keeps its state, dirty
			// flag included, and a closed dirty tab is still saved by Save All —
			// which would write the file back and undo the deletion. Driven off
			// the dirty panels rather than the tab list for that very reason: a
			// tab closed while dirty left the list and kept its state.
			{
				AppContext ctx = makeContext();
				EditorUI::discardPanelStateUnder(ctx, full);
				for (const AppContext::EditorTab& t : m_tabs)
				{
					if (!t.assetPath.empty() && t.assetPath.rfind(prefix, 0) == 0)
						EditorUI::discardPanelState(ctx, t.assetPath);
				}
			}
			m_tabs.erase(std::remove_if(m_tabs.begin(), m_tabs.end(),
				[&prefix](const AppContext::EditorTab& t) {
					return !t.assetPath.empty() &&
					       t.assetPath.rfind(prefix, 0) == 0;
				}), m_tabs.end());
			m_contentRefreshPending = true;
			return;
		}
		if (isDelete)
		{
			// A project override of an engine default (Content Browser "Revert to
			// Default"): the resident copy is the override's, and it stays the
			// asset until it is unloaded — the same unload the local revert does,
			// so the default is what loads next on every machine.
			const HE::UUID overrideId = contentManager().isEngineOverridePath(full)
				? contentManager().idForPath(relPath) : HE::UUID{};
			std::filesystem::remove(full, ec);
			if (!ec && overrideId != HE::UUID{}) contentManager().unloadAsset(overrideId);
			EditorAssetTypeCache::invalidate(full);
			AssetThumbnailCache::invalidate(full);
			// A C++ class is ONE item in the browser and two files on disk. The
			// request names one of them, so removing only that one would leave a
			// .cpp behind whose header is gone — which does not compile, and
			// which nobody asked for. The local delete takes both; so does this.
			if (relPath.rfind(kSourceKeyPrefix, 0) == 0)
			{
				const std::filesystem::path p(full);
				const std::string           stem = p.stem().string();
				const std::filesystem::path dir  = p.parent_path();
				for (const char* e : { ".h", ".hpp", ".hh", ".hxx",
				                       ".cpp", ".cc", ".cxx", ".c" })
				{
					const std::filesystem::path sib = dir / (stem + e);
					if (sib == p) continue;
					std::error_code e2;
					std::filesystem::remove(sib, e2);
					EditorAssetTypeCache::invalidate(sib.string());
				}
			}
			// The tab is showing a file that no longer exists. Closing it is the
			// honest outcome — leaving it open invites a save that would write
			// the asset back and undo the deletion everyone just agreed to.
			//
			// And closing it is not enough on its own: the panel holding the
			// asset keeps its cached state past the tab, dirty flag and all, and
			// Save All works off THAT — so the file came back anyway.
			{
				AppContext ctx = makeContext();
				EditorUI::discardPanelState(ctx, full);
			}
			m_tabs.erase(std::remove_if(m_tabs.begin(), m_tabs.end(),
				[&full](const AppContext::EditorTab& t){ return t.assetPath == full; }),
				m_tabs.end());
		}
		else
		{
			const std::string newFull = collabLocalPath(newRelPath);
			if (newFull.empty()) return;
			// Something is already sitting there on THIS machine. The host
			// approved the rename against its own disk, so ours differs — and
			// std::filesystem::rename would replace the file without a word.
			// Refusing leaves this peer out of step, which the next source
			// control sync reconciles; overwriting would destroy work that no
			// sync can bring back.
			if (std::error_code exEc;
			    std::filesystem::exists(newFull, exEc) &&
			    !std::filesystem::equivalent(full, newFull, exEc))
			{
				HE_LOG_ERROR(Editor, "%s",
					("Collab: not renaming '" + relPath + "' to '" + newRelPath +
					 "' — something already exists there on this machine").c_str());
				return;
			}
			std::filesystem::create_directories(
				std::filesystem::path(newFull).parent_path(), ec);
			std::filesystem::rename(full, newFull, ec);
			if (ec) return;
			EditorAssetTypeCache::invalidate(full);
			EditorAssetTypeCache::invalidate(newFull);
			AssetThumbnailCache::invalidate(full);
			AssetThumbnailCache::invalidate(newFull);
			// An open tab follows its asset rather than being closed: the file
			// still exists, it just lives somewhere else, and closing it would
			// throw away unsaved work for a move the user did not make.
			EditorTabs::retarget(m_tabs, full, newFull, folder);

			// Every peer retargets, not just the one who asked. The rules follow
			// from (oldPath, newPath) alone, so identical inputs give identical
			// rewrites and the peers converge; a peer that gets it wrong is
			// caught by the next source-control sync, which is a far cheaper
			// backstop than shipping dozens of rewritten files over the wire.
			//
			// Split by cost: the in-memory re-key runs NOW, because until it has
			// the ContentManager still believes the asset is at the old path and
			// the very next save would write it back there. The tree walk goes
			// to a worker — on a large project it is far too slow for a frame,
			// and it touches nothing but files.
			contentManager().retargetAssetReferencesInMemory(relPath, newRelPath, folder);
			// ONE AT A TIME. The walk reads each referencing file whole, rewrites
			// it in memory and writes it back truncated — two of those over the
			// same file lose one rename's rewrites entirely, and the loser's
			// references stay broken with nothing to show for it. Two renames in
			// quick succession is not exotic: approving a queue of them is one
			// click each.
			enqueueRetargetOnDisk(relPath, newRelPath, folder);
		}
		m_contentRefreshPending = true;
	});

	// The host approved deleting or renaming an entity somebody was editing
	// (CollabEntityOps.h). Fires on every peer including the host, and each one
	// applies it to its own world — no structural message follows, because the
	// session would refuse a destroy of an entity a peer still holds.
	m_collab.onRemoteEntityOp([this](HE::Net::CollabSession::AssetOp op,
	                                 std::uint64_t subject, const std::string& newName) {
		if (!m_editorWorld) return;
		const std::uint32_t h = m_collab.entityForNetId(subject);
		const Entity e = static_cast<Entity>(static_cast<entt::id_type>(h));
		auto& reg = m_editorWorld->registry();
		if (h == 0 || !reg.valid(e) || m_editorWorld->isBuiltin(e)) return;
		if (op == HE::Net::CollabSession::AssetOp::Delete)
		{
			// Exactly a peer's destroy (onRemoteDestroy): everyone does it at
			// once, so nobody's diff may publish it again. The holder deselects
			// with it, and followSelection hands its lock back on the next frame.
			if (m_isPlaying && m_physicsWorld)
				m_physicsWorld->removeEntityTree(*m_editorWorld, static_cast<uint32_t>(e));
			m_selection.remove(e);
			forgetStructureOf(e);
			m_editorWorld->destroyEntity(e);
			m_editorWorld->markHierarchyDirty();
			return;
		}
		// A rename: the holder's component blob carries the new name from here
		// on, and every other machine already set the same one.
		m_editorWorld->renameEntity(e, newName);
	});

	m_collab.onRemoteAsset([this](const std::string& relPath,
	                              const std::vector<std::uint8_t>& bytes) {
		// The GameInstance graph travels as deltas while everyone is connected;
		// its whole file only comes from the host catching a joiner up. It is a
		// project file the editor holds in memory, not a ContentManager asset, so
		// it is re-read into the graph, the app runtime and the preview here, and
		// the mirror starts over from it — left seeded from the stale graph, the
		// difference would read as our own edit and go straight back out.
		if (relPath == GameInstancePanel::kTabPath)
		{
			const std::string full = collabLocalPath(relPath);
			if (full.empty()) return;
			{
				std::ofstream out(full, std::ios::binary | std::ios::trunc);
				if (!out) return;
				out.write(reinterpret_cast<const char*>(bytes.data()),
				          static_cast<std::streamsize>(bytes.size()));
				if (!out) return;
			}
			loadGameInstanceGraph();
			m_gameInstanceMirror = {};
			if (m_projectManager.currentProject().appProject)
				m_appPreviewRestartPending = true;
			Logger::Log(Logger::LogLevel::Info, "Collab: applied the session's GameInstance graph");
			return;
		}
		// A planner file: written where it lives; the Planner reads files that changed on disk by
		// itself (Workspace::poll, TaskBoardPanel), as it does after a pull.
		if (relPath.rfind(CollabController::kConfigKeyPrefix, 0) == 0)
		{
			const std::string full = collabLocalPath(relPath);
			if (full.empty()) return;
			std::error_code ec;
			std::filesystem::create_directories(std::filesystem::path(full).parent_path(), ec);
			std::ofstream out(full, std::ios::binary | std::ios::trunc);
			if (!out) return;
			out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
			return;
		}
		applyAssetBytes(relPath, bytes);
		// An open editor tab keeps showing its in-memory state — tell whichever
		// panel holds this asset to re-read the file, so the peer's edit is
		// visible live, not only after a reopen. collabLocalPath, not
		// resolveSavePath: a C++ class is not under the content root.
		EditorUI::reloadAssetTabFromDisk(collabLocalPath(relPath));
		Logger::Log(Logger::LogLevel::Info,
		            ("Collab: applied remote change to " + relPath).c_str());
	});

	// A remote peer moved something. Applying it here (rather than inside
	// CollabController) keeps the network layer out of the ECS.
	m_collab.onRemoteTransform([this](std::uint64_t subject, const float pos[3],
	                                  const float rotEuler[3], const float scale[3]) {
		if (!m_editorWorld) return;
		auto& reg = m_editorWorld->registry();
		const auto e = static_cast<entt::entity>(static_cast<entt::id_type>(subject));
		if (!reg.valid(e)) return;   // not in our world — ignore rather than guess

		if (auto* tc = reg.try_get<TransformComponent>(e))
		{
			tc->position = glm::vec3(pos[0], pos[1], pos[2]);
			tc->rotation = glm::vec3(rotEuler[0], rotEuler[1], rotEuler[2]);
			tc->scale    = glm::vec3(scale[0], scale[1], scale[2]);
			tc->dirty    = true;   // or the renderer keeps the stale matrix
			// Deliberately NOT pushed through the undo system: this is someone
			// else's edit, and putting it on our stack would let us "undo" their
			// work — see the undo section in docs/networking-layer-design.md.
		}
	});

	// Same reason as openScene: clear() recycles entt ids, so an RVT segment would alias the snapshot's entities.
	m_collab.onWorldReplacing([this] { if (m_rvtLandscape) m_rvtLandscape->detach(); });
	m_collab.onWorldReplaced([this] {
		// Wire identity is each entity's uuid, which the snapshot carried — so
		// seeding just warms the uuid↔handle cache (deletions need it, see
		// seedNetIds) and marks the current entity set as known to the
		// structural diff, so nothing gets re-announced as freshly created.
		m_structureKnown.clear();
		// Rebuilt lazily by the next diff (recordMissingParents) from the world
		// the snapshot left, which is exactly the parentage the peers share.
		m_structureParent.clear();
		m_structureUndeletable.clear();
		m_structureUnsendable.clear();
		// The records were just rebuilt: the next frame diffs against them.
		m_structureGate.reset();
		m_structureReparentPending = false;
		// The level script came with the new scene, so the mirror describes a
		// graph that no longer exists. Left alone, the next diff would report
		// the difference between the two scenes' scripts as a local edit.
		m_levelScriptMirror = {};
		// Same for the landscapes: the next collect takes them as the snapshot
		// left them, and nothing we sent into the old world is waited for.
		m_terrainSync.reset();
		if (m_editorWorld)
		{
			m_collab.setWorld(m_editorWorld.get());
			m_editorWorld->registry().view<entt::entity>().each([&](auto e) {
				m_structureKnown.insert(e);
			});
		}
		m_collab.seedNetIds();

		m_selection.clear();
		// Every snapshot in the undo stack belongs to the replaced world, so
		// undoing into one would restore a scene the session no longer shares.
		m_undo.clearHistory();
		// The received scene has never been saved locally: leave the dirty flag
		// set by making the saved revision unreachable.
		m_savedRevision = static_cast<std::uint64_t>(-1);
	});

	// ── Headless frame-dump hook (validation / CI screenshots) ──────────────
	if (const char* p = std::getenv("HE_DUMP_PATH"); p && *p)
	{
		m_dumpPath = p;
		if (const char* q = std::getenv("HE_DUMP_QUIT"); q && *q)
			m_dumpQuit = (std::atoi(q) != 0);
		HE_LOG_INFO(Editor, "%s",
			("EditorApplication: frame dump armed → " + m_dumpPath).c_str());
	}
#ifdef HE_IMGUI_ENABLED
	splashStatus("Building the editor interface", 0.45f);
	HE_LOG_INFO(Editor, "%s", "EditorApplication::OnInit — initialising ImGui");
	m_vsync = GetConfig().windowprops.vsync;
	IMGUI_CHECKVERSION();
	ImGui::CreateContext();
	HE::Ed::applyHorizonDarkTheme();
	// Tooltips only after the pointer has rested ~5 s (imgui.cpp BeginTooltipEx). Set here, not in the theme: the
	// headless UI tests apply the theme and expect a tooltip after a short rest.
	ImGui::GetStyle().TooltipShowDelay = 5.0f;
	ImGuiIO& io = ImGui::GetIO();
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
	io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
	// Not in hidden mode: every panel an imgui.ini remembers as dragged out, and
	// every tooltip or popup that does not fit, would be an OS window of its own
	// — created hidden by the backend and then shown, on screen, in a run that
	// was supposed to show nothing. Docked into the (hidden) main window instead.
	if (!HE::hiddenWindowRequested())
		io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;
	// ImGui windows that end up in their own OS window (a dialog that does not fit
	// inside the editor, a panel dragged out of it) are top-level and unparented
	// by default, so the window manager orders them independently of the editor:
	// alt-tabbing away and back, or clicking the editor, buries them behind the
	// docked layout while they stay open — and an open modal keeps eating input.
	// Declaring the main viewport as their parent makes the OS keep them in front
	// of the editor window. EditorWidgets::raiseDetachedModals() covers macOS,
	// where the SDL3 backend skips parenting (multi-monitor quirk upstream).
	io.ConfigViewportsNoDefaultParent = false;

	// ImGui's default ini path is "imgui.ini" — relative to the WORKING directory.
	// A .app launched from Finder (or off a mounted DMG) has a working directory of
	// "/", so the layout was written nowhere and silently lost: every panel that was
	// docked at shutdown came back floating in the middle of the screen. Pin it to an
	// absolute path next to config.json, chosen exactly the same way — an ini beside a
	// portable config.json still wins, so dev checkouts keep their existing layout.
	// Must be set before the first NewFrame(), which is when ImGui reads the file.
	static const std::string s_iniPath = [] {
		fs::path p = GlobalState::configFilePath();
		p.replace_filename("imgui.ini");
		return p.string();
	}();
	io.IniFilename = s_iniPath.c_str();
	HE_LOG_INFO(Editor, "Editor layout file: %s", s_iniPath.c_str());

	// ── Load editor fonts ─────────────────────────────────────────────────────
	// Font file is deployed alongside the executable via the CMake post-build step.
	{
		const char* basePath = SDL_GetBasePath();
		std::string fontPath = std::string(basePath ? basePath : "") + "Fonts/Roboto_Condensed-Bold.ttf";

		ImFontConfig cfg;
		cfg.OversampleH = 2;
		cfg.OversampleV = 2;
		cfg.PixelSnapH  = false;

		// Font sizes are in logical points. Since ImGui 1.92 the (1.92+) renderer
		// backend rasterises glyphs at the viewport's framebuffer scale
		// automatically, so HiDPI crispness comes from the high-pixel-density
		// drawable — NOT from pre-scaling the size here (the old DisplayFramebuffer
		// Scale/FontGlobalScale trick no longer maps to the new font system).
		// 13/16/19 read as tiny on a 1440p/4K monitor even after raising the UI
		// Font Scale; 16/19/23 is the default a fresh install should start from.
		const float sizeBody       = 16.0f;
		const float sizeSubheading = 19.0f;
		const float sizeHeading    = 23.0f;

		if (std::filesystem::exists(fontPath))
		{
			m_fontBody       = io.Fonts->AddFontFromFileTTF(fontPath.c_str(), sizeBody,       &cfg);
			m_fontSubheading = io.Fonts->AddFontFromFileTTF(fontPath.c_str(), sizeSubheading, &cfg);
			m_fontHeading    = io.Fonts->AddFontFromFileTTF(fontPath.c_str(), sizeHeading,    &cfg);
			HE_LOG_INFO(Editor, "%s", ("EditorApplication: fonts loaded from " + fontPath).c_str());
		}
		else
		{
			HE_LOG_WARN(Editor, "%s", ("EditorApplication: font not found at " + fontPath + " — using ImGui default").c_str());
			m_fontBody       = io.Fonts->AddFontDefault();
			m_fontSubheading = io.Fonts->AddFontDefault();
			m_fontHeading    = io.Fonts->AddFontDefault();
		}

		// Monospace font for the script code editor — ImGui's built-in ProggyClean is
		// monospace, so the columns/line-numbers align without shipping a new TTF.
		// Sized to match the body font; the bitmap default is only crisp at 13 px.
		{
			ImFontConfig monoCfg;
			monoCfg.SizePixels = sizeBody;
			m_fontMono = io.Fonts->AddFontDefaultVector(&monoCfg);
			// ProggyForever has no "…", "—" or arrows, which logs and export steps
			// print: merged in from the body font so they stop showing as '?'.
			// Monospace columns only use ASCII, which stays Proggy's.
			if (std::filesystem::exists(fontPath))
			{
				ImFontConfig mergeCfg = cfg;
				mergeCfg.MergeMode = true;
				io.Fonts->AddFontFromFileTTF(fontPath.c_str(), sizeBody, &mergeCfg);
			}
		}

		// No io.Fonts->Build() here — since ImGui 1.92 the renderer backends
		// own the font atlas (ImGuiBackendFlags_RendererHasTextures) and build
		// it lazily; calling Build() before backend init raises errors.

		// Body font is the ImGui default — push it as the global default
		io.FontDefault = m_fontBody;
	}

	// ── Engine-wide default content (EditorDeps/EngineContent) ────────────────
	// Deployed next to the editor executable exactly like Fonts/Images (see the
	// copy_directory of EditorDeps in HE_Editor's CMakeLists.txt) — NOT part of
	// any project's Content/ folder, so it's resolved once here, independent of
	// which project gets loaded afterwards. Content Browser shows it as the
	// "Engine" root, sibling to "Content" (see EditorUI.cpp).
	{
		const char* basePath = SDL_GetBasePath();
		std::string engineContentPath = std::string(basePath ? basePath : "") + "EngineContent";
		contentManager().setEngineContentRoot(engineContentPath);
		m_globalState->refreshEngineFolder(engineContentPath);
	}

	// ── Texture arrays go to the GPU block-compressed (GpuArrayCook.h) ──────────
	// Shared EngineContent holds the landscape's texture arrays as platform-neutral RGBA8 (291 MB each).
	// Like an export does for its target, cook them for the GPU this editor runs on when they are read:
	// BC7 on D3D/Vulkan/GL, ASTC on Metal, BC3 on macOS GL, cached beside the EngineContent download
	// cache so the encoder runs once per download. HE_EDITOR_ARRAY_COMPRESS=none turns it off.
	{
		HE::GpuArrayCookSettings cook;
		cook.format   = HE::gpuArrayCookFormatFor(static_cast<int>(m_backend));
		cook.quality  = cook.format == 2 ? 1 : 0;   // BC7 balanced; ASTC and BC3 fast
		cook.cacheDir = (GlobalState::userDataDir() / "EngineContentCookCache").string();
		HE::setGpuArrayCook(cook);
		HE_LOG_INFO(Editor, "Texture arrays for the GPU: %s",
		            cook.format == 2 ? "BC7" : cook.format == 1 ? "ASTC 4x4" : cook.format == 3 ? "BC3" : "RGBA8 (not compressed)");
	}

	switch (m_backend)
	{
	// ── OpenGL ────────────────────────────────────────────────────────────────
	case HE::RendererBackend::OpenGL:
		ImGui_ImplSDL3_InitForOpenGL(
			window()->GetNativeWindow(),
			window()->GetGLContext());
#ifdef __APPLE__
		// macOS is capped at OpenGL 4.1 / GLSL 410
		ImGui_ImplOpenGL3_Init("#version 410");
#else
		{
			// Window descends 4.6 -> 4.1 until the driver accepts a context (Mesa/WSLg
			// stops at 4.5), so ask for the GLSL that context really speaks.
			int major = 4, minor = 6;
			SDL_GL_GetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, &major);
			SDL_GL_GetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, &minor);
			char glsl[24];
			std::snprintf(glsl, sizeof glsl, "#version %d", major * 100 + minor * 10);
			ImGui_ImplOpenGL3_Init(glsl);
		}
#endif
		m_imguiReady = true;
		HE_LOG_INFO(Editor, "%s", "Initialized ImGui OpenGL backend");
		break;

#ifdef HE_IMGUI_METAL_ENABLED
	// ── Metal ─────────────────────────────────────────────────────────────────
	case HE::RendererBackend::Metal:
	{
		auto* mtl = static_cast<MetalRenderer*>(renderer());
		if (mtl && mtl->GetDevice())
		{
			ImGui_ImplSDL3_InitForMetal(window()->GetNativeWindow());
			if (ImGuiMetalBridge::Init(mtl->GetDevice()))
			{
				m_imguiReady = true;
				HE_LOG_INFO(Editor, "%s", "Initialized ImGui Metal backend");
			}
		}
		break;
	}
#endif

#ifdef _WIN32
	// ── D3D11 ─────────────────────────────────────────────────────────────────
	case HE::RendererBackend::D3D11:
	{
		HWND hwnd = static_cast<HWND>(SDL_GetPointerProperty(
			SDL_GetWindowProperties(window()->GetNativeWindow()),
			SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
		auto* dx11 = static_cast<D3D11Renderer*>(renderer());
		if (hwnd && dx11)
		{
			ImGui_ImplSDL3_InitForOther(window()->GetNativeWindow());
			ImGui_ImplDX11_Init(
				static_cast<ID3D11Device*>(dx11->GetDevice()),
				static_cast<ID3D11DeviceContext*>(dx11->GetContext()));
			m_imguiReady = true;
			HE_LOG_INFO(Editor, "%s", "Initialized ImGui D3D11 backend");
		}
		break;
	}

	// ── D3D12 ─────────────────────────────────────────────────────────────────
	case HE::RendererBackend::D3D12:
	{
		HWND hwnd = static_cast<HWND>(SDL_GetPointerProperty(
			SDL_GetWindowProperties(window()->GetNativeWindow()),
			SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
		auto* dx12 = static_cast<D3D12Renderer*>(renderer());
		if (hwnd && dx12)
		{
			auto* device   = static_cast<ID3D12Device*>(dx12->GetDevice());
			auto* cmdQueue = static_cast<ID3D12CommandQueue*>(dx12->GetCommandQueue());

			// 64-slot shader-visible SRV heap — enough for font atlas + textures
			// used by extra viewport windows (multi-viewport).
			D3D12_DESCRIPTOR_HEAP_DESC srvDesc{};
			srvDesc.NumDescriptors = 64;
			srvDesc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
			srvDesc.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
			ID3D12DescriptorHeap* srvHeap = nullptr;
			if (FAILED(device->CreateDescriptorHeap(&srvDesc, IID_PPV_ARGS(&srvHeap))))
				break;

			m_d3d12SrvHeap = srvHeap;

			// Build the free-list allocator so ImGui can allocate/free individual SRV slots.
			auto* alloc = new D3D12DescriptorHeapAllocator();
			alloc->Create(device, srvHeap, cmdQueue);
			m_d3d12SrvAllocator = alloc;

			ImGui_ImplSDL3_InitForOther(window()->GetNativeWindow());

			ImGui_ImplDX12_InitInfo dx12Info{};
			dx12Info.Device            = device;
			dx12Info.CommandQueue      = cmdQueue;
			// Must equal the renderer's frames in flight. ImGui writes its
			// vertex/index data into upload-heap buffer FrameIndex % N with no
			// fence of its own for the main viewport; the renderer only waits
			// for the frame kFramesInFlight back. With a hardcoded 2 against the
			// renderer's 3, frame N overwrote (or, on growth, released) the
			// buffers frame N-2 was still drawing from → UI flicker whenever the
			// geometry changes every frame (hover, tooltips). Thema 97.
			dx12Info.NumFramesInFlight = static_cast<int>(D3D12Renderer::kFramesInFlight);
			dx12Info.RTVFormat         = DXGI_FORMAT_R8G8B8A8_UNORM;
			dx12Info.DSVFormat         = DXGI_FORMAT_UNKNOWN;
			dx12Info.SrvDescriptorHeap = srvHeap;
			dx12Info.SrvDescriptorAllocFn = [](ImGui_ImplDX12_InitInfo* info,
				D3D12_CPU_DESCRIPTOR_HANDLE* out_cpu, D3D12_GPU_DESCRIPTOR_HANDLE* out_gpu)
			{
				static_cast<D3D12DescriptorHeapAllocator*>(info->UserData)->Alloc(out_cpu, out_gpu);
			};
			dx12Info.SrvDescriptorFreeFn = [](ImGui_ImplDX12_InitInfo* info,
				D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE gpu)
			{
				static_cast<D3D12DescriptorHeapAllocator*>(info->UserData)->Free(cpu, gpu);
			};
			dx12Info.UserData = alloc;

			ImGui_ImplDX12_Init(&dx12Info);
			m_imguiReady = true;
			HE_LOG_INFO(Editor, "%s", "Initialized ImGui D3D12 backend");
		}
		break;
	}
#endif // _WIN32

#ifdef HE_IMGUI_VULKAN_ENABLED
	// ── Vulkan ────────────────────────────────────────────────────────────────
	case HE::RendererBackend::Vulkan:
	{
		auto* vk = static_cast<VulkanRenderer*>(renderer());
		if (vk)
		{
			ImGui_ImplVulkan_InitInfo vkInfo{};
			vkInfo.ApiVersion        = VK_API_VERSION_1_2;
			vkInfo.Instance          = static_cast<VkInstance>(vk->GetInstance());
			vkInfo.PhysicalDevice    = static_cast<VkPhysicalDevice>(vk->GetPhysicalDevice());
			vkInfo.Device            = static_cast<VkDevice>(vk->GetDevice());
			vkInfo.QueueFamily       = vk->GetQueueFamily();
			vkInfo.Queue             = static_cast<VkQueue>(vk->GetQueue());
			// ImGui creates one fixed-size internal pool of this many SAMPLED_IMAGE
			// descriptors; each ImGui_ImplVulkan_AddTexture() consumes one and they
			// are not freed (DestroyImGuiTexture is a no-op). Sized to cover the
			// font atlas + viewport + logo + content-browser icons with headroom
			// (mirrors the 64-slot D3D12 ImGui SRV heap). Was 8 — too small once the
			// editor registers ~15 icon/logo textures, which silently exhausted the
			// pool and left those textures blank.
			vkInfo.DescriptorPoolSize = 64;
			vkInfo.MinImageCount     = 2;
			vkInfo.ImageCount        = vk->GetImageCount();
			const uint64_t rpRaw = vk->GetRenderPass();
			VkRenderPass rp{};
			static_assert(sizeof(rp) == sizeof(rpRaw), "VkRenderPass size mismatch");
			std::memcpy(&rp, &rpRaw, sizeof(rp));
			vkInfo.PipelineInfoMain.RenderPass = rp;
			// The renderer's pipeline cache (REN-808): ImGui builds one pipeline per
			// viewport/platform window, those land in the persisted cache too.
			const uint64_t pcRaw = vk->GetPipelineCache();
			static_assert(sizeof(vkInfo.PipelineCache) == sizeof(pcRaw), "VkPipelineCache size mismatch");
			std::memcpy(&vkInfo.PipelineCache, &pcRaw, sizeof(pcRaw));
			ImGui_ImplSDL3_InitForVulkan(window()->GetNativeWindow());
			ImGui_ImplVulkan_Init(&vkInfo);
			m_imguiReady = true;
			HE_LOG_INFO(Editor, "%s", "Initialized ImGui Vulkan backend");
		}
		break;
	}
#endif

	default:
		break;
	}

	// Initialize default tabs (Viewport is always present and not closable)
	if (m_tabs.empty())
		m_tabs.push_back({ "Viewport", "", false, true });

	// Register the per-frame overlay injection callback with the active renderer
	if (m_imguiReady)
	{
		HE_LOG_INFO(Editor, "%s", "EditorApplication::OnInit — ImGui backend ready");
		renderer()->SetOverlayCallback([this](void* nativeContext)
		{
			ImDrawData* drawData = ImGui::GetDrawData();
			if (!drawData) return;

			switch (m_backend)
			{
			case HE::RendererBackend::OpenGL:
				if (drawData->TotalVtxCount > 0)
					ImGui_ImplOpenGL3_RenderDrawData(drawData);
				break;
#ifdef _WIN32
			case HE::RendererBackend::D3D11:
				if (drawData->TotalVtxCount > 0)
					ImGui_ImplDX11_RenderDrawData(drawData);
				break;
			case HE::RendererBackend::D3D12:
			{
				if (!nativeContext) break;
				auto* cmdList = static_cast<ID3D12GraphicsCommandList*>(nativeContext);
				auto* srvHeap = static_cast<ID3D12DescriptorHeap*>(m_d3d12SrvHeap);
				if (!srvHeap) break;

				// D3D12 requires the SRV heap to be explicitly bound before ImGui draw calls.
				ID3D12DescriptorHeap* heaps[] = { srvHeap };
				cmdList->SetDescriptorHeaps(1, heaps);

				// ImGui needs a viewport and scissor — set them to the full display size.
				D3D12_VIEWPORT vp{};
				vp.Width    = drawData->DisplaySize.x;
				vp.Height   = drawData->DisplaySize.y;
				vp.MaxDepth = 1.0f;
				cmdList->RSSetViewports(1, &vp);

				D3D12_RECT scissor{};
				scissor.right  = static_cast<LONG>(drawData->DisplaySize.x);
				scissor.bottom = static_cast<LONG>(drawData->DisplaySize.y);
				cmdList->RSSetScissorRects(1, &scissor);

				ImGui_ImplDX12_RenderDrawData(drawData, cmdList);
				break;
			}
#endif
#ifdef HE_IMGUI_VULKAN_ENABLED
			case HE::RendererBackend::Vulkan:
				if (nativeContext && drawData->TotalVtxCount > 0)
					ImGui_ImplVulkan_RenderDrawData(drawData,
						static_cast<VkCommandBuffer>(nativeContext));
				break;
#endif
#ifdef HE_IMGUI_METAL_ENABLED
			case HE::RendererBackend::Metal:
			{
				if (!nativeContext || drawData->TotalVtxCount <= 0) break;
				auto* mtlCtx = static_cast<MetalOverlayContext*>(nativeContext);
				ImGuiMetalBridge::RenderDrawData(drawData,
					mtlCtx->commandBuffer, mtlCtx->renderEncoder);
				break;
			}
#endif
			default:
				break;
			}
		});

		// ── ImGui texture registrar (D3D12 / Vulkan) ────────────────────────────
		// The renderer DLL does not link ImGui, so for these backends the editor
		// must turn an uploaded GPU texture into an ImGui ImTextureID. Installed
		// here (inside the m_imguiReady block, before the logo/icons are loaded
		// below) so the renderer's CreateImGuiTexture can call back into ImGui's
		// descriptor heap.
#ifdef _WIN32
		if (m_backend == HE::RendererBackend::D3D12)
		{
			renderer()->SetImGuiTextureRegistrar(
				[this](void* res, void* reuse) -> void*
			{
				auto* dx12   = static_cast<D3D12Renderer*>(renderer());
				auto* device = dx12 ? static_cast<ID3D12Device*>(dx12->GetDevice()) : nullptr;
				auto* alloc  = static_cast<D3D12DescriptorHeapAllocator*>(m_d3d12SrvAllocator);
				if (!device || !alloc || !res) return nullptr;

				// Allocate an ImGui-heap SRV slot and create the texture's SRV —
				// or, with `reuse` (a handle this registrar returned before), write
				// the new resource's SRV into THAT slot: a resized world-preview
				// target keeps its slot instead of draining the fixed-size heap.
				D3D12_CPU_DESCRIPTOR_HANDLE cpu{};
				D3D12_GPU_DESCRIPTOR_HANDLE gpu{};
				if (reuse)
				{
					gpu.ptr = static_cast<UINT64>(reinterpret_cast<uintptr_t>(reuse));
					cpu.ptr = alloc->HeapStartCpu.ptr + static_cast<SIZE_T>(gpu.ptr - alloc->HeapStartGpu.ptr);
				}
				else
					alloc->Alloc(&cpu, &gpu);

				D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
				srvDesc.Format                  = DXGI_FORMAT_R8G8B8A8_UNORM;
				srvDesc.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
				srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
				srvDesc.Texture2D.MipLevels     = 1;
				device->CreateShaderResourceView(
					static_cast<ID3D12Resource*>(res), &srvDesc, cpu);

				// The GPU descriptor handle is the ImGui texture ID.
				return reinterpret_cast<void*>(static_cast<uintptr_t>(gpu.ptr));
			});
		}
#endif
#ifdef HE_IMGUI_VULKAN_ENABLED
		if (m_backend == HE::RendererBackend::Vulkan)
		{
			renderer()->SetImGuiTextureRegistrar(
				[](void* view, void* sampler) -> void*
			{
				return reinterpret_cast<void*>(ImGui_ImplVulkan_AddTexture(
					reinterpret_cast<VkSampler>(sampler),
					reinterpret_cast<VkImageView>(view),
					VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));
			});
		}
#endif
	}
#endif // HE_IMGUI_ENABLED
	// m_backend is NOT read from the config again here: CreateRenderer set it to
	// the backend the renderer was actually created with, which HE_DUMP_RHI may
	// have moved away from the config's RHI. EditorUI picks its per-frame ImGui
	// branch from it — the config's value drove ImGui_ImplOpenGL3_NewFrame on a
	// Metal renderer and crashed the first UI frame (Thema 124, A6).
	m_backend_name = getRHIName(m_backend);

	GlobalState& globalstate = GlobalState::getInstance();
	m_editorConfig.ContentBrowserRefreshRate   = globalstate.getCustomConfigInt("ContentBrowserRefreshRate",   m_editorConfig.ContentBrowserRefreshRate);
	m_editorConfig.KeepCPUAssets               = globalstate.getCustomConfigBool("KeepCPUAssets",               m_editorConfig.KeepCPUAssets);
	m_editorConfig.AutoLodOnImport             = globalstate.getCustomConfigBool("AutoLodOnImport",             m_editorConfig.AutoLodOnImport);
	m_editorConfig.LandscapeFarBake            = std::clamp(globalstate.getCustomConfigInt("LandscapeFarBake", m_editorConfig.LandscapeFarBake), 0, 2);
	// The persisted key was misspelled "KeepCPUAssetsInfoAcknoleged" until the
	// 2026-07 rework. Read the old spelling FIRST and hand it in as the default for
	// the corrected key, so a user who already dismissed the info box keeps that
	// state instead of silently getting it back. The save side only ever writes the
	// corrected key, so the stale entry stops mattering after one clean shutdown.
	// Do not delete this fallback — every config.json written before that rework
	// still carries only the old spelling.
	const bool legacyKeepCPUAssetsAck =
		globalstate.getCustomConfigBool("KeepCPUAssetsInfoAcknoleged", m_editorConfig.KeepCPUAssetsInfoAcknowledged);
	m_editorConfig.KeepCPUAssetsInfoAcknowledged =
		globalstate.getCustomConfigBool("KeepCPUAssetsInfoAcknowledged", legacyKeepCPUAssetsAck);
	m_editorConfig.CbTreeWidth                 = globalstate.getCustomConfigFloat("CbTreeWidth", m_editorConfig.CbTreeWidth);
	m_editorConfig.CollabLanDiscovery           = globalstate.getCustomConfigBool("CollabLanDiscovery", m_editorConfig.CollabLanDiscovery);
	m_editorConfig.CollabSyncLargeAssets        = globalstate.getCustomConfigBool("CollabSyncLargeAssets", m_editorConfig.CollabSyncLargeAssets);
	m_editorConfig.CollabMaxAssetMB             = globalstate.getCustomConfigInt("CollabMaxAssetMB", m_editorConfig.CollabMaxAssetMB);
	m_editorConfig.CollabRelayAddress           = globalstate.getCustomConfigString("CollabRelayAddress", m_editorConfig.CollabRelayAddress);
	m_editorConfig.TeamName                     = globalstate.getCustomConfigString("TeamName", m_editorConfig.TeamName);
	m_editorConfig.TeamMember                   = globalstate.getCustomConfigString("TeamMember", m_editorConfig.TeamMember);
	// The team sign-in survives a restart as a session token beside config.json
	// (owner-only, never the password; topic 201). With one stored for exactly
	// this server, team and member the editor signs in again on its own; a
	// scratch HE_CONFIG_DIR of an automated run has none, so it stays offline.
	m_team.setTokenFile(GlobalState::configFilePath().parent_path() / "team-session.txt");
	m_team.resume(m_editorConfig.CollabRelayAddress, m_editorConfig.TeamName, m_editorConfig.TeamMember);
	m_editorConfig.McpServerEnabled           = globalstate.getCustomConfigBool("McpServerEnabled", m_editorConfig.McpServerEnabled);
	m_editorConfig.McpPort                      = globalstate.getCustomConfigInt("McpPort", m_editorConfig.McpPort);
	m_editorConfig.AutosaveEnabled              = globalstate.getCustomConfigBool("AutosaveEnabled", m_editorConfig.AutosaveEnabled);
	m_editorConfig.AutosaveIntervalSec          = globalstate.getCustomConfigInt("AutosaveIntervalSec", m_editorConfig.AutosaveIntervalSec);
	m_editorConfig.RewardsEnabled               = globalstate.getCustomConfigBool("RewardsEnabled", m_editorConfig.RewardsEnabled);
	m_editorConfig.RewardsVisual                = globalstate.getCustomConfigBool("RewardsVisual", m_editorConfig.RewardsVisual);
	m_editorConfig.RewardsCheckMark             = globalstate.getCustomConfigBool("RewardsCheckMark", m_editorConfig.RewardsCheckMark);
	m_editorConfig.RewardsLightEdge             = globalstate.getCustomConfigBool("RewardsLightEdge", m_editorConfig.RewardsLightEdge);
	m_editorConfig.RewardsMomentCompile         = globalstate.getCustomConfigBool("RewardsMomentCompile", m_editorConfig.RewardsMomentCompile);
	m_editorConfig.RewardsMomentCommit          = globalstate.getCustomConfigBool("RewardsMomentCommit", m_editorConfig.RewardsMomentCommit);
	m_editorConfig.RewardsMomentTutorial        = globalstate.getCustomConfigBool("RewardsMomentTutorial", m_editorConfig.RewardsMomentTutorial);
	m_editorConfig.RewardsTabCheck              = globalstate.getCustomConfigBool("RewardsTabCheck", m_editorConfig.RewardsTabCheck);
	m_editorConfig.RewardsImportHighlight       = globalstate.getCustomConfigBool("RewardsImportHighlight", m_editorConfig.RewardsImportHighlight);
	m_editorConfig.RewardsReducedMotion         = std::clamp(globalstate.getCustomConfigInt("RewardsReducedMotion", m_editorConfig.RewardsReducedMotion), 0, 1);
	m_editorConfig.RewardsSound                 = globalstate.getCustomConfigBool("RewardsSound", m_editorConfig.RewardsSound);
	m_editorConfig.RewardsVolume                = globalstate.getCustomConfigFloat("RewardsVolume", m_editorConfig.RewardsVolume);
	m_editorConfig.RewardsSoundSave             = globalstate.getCustomConfigBool("RewardsSoundSave", m_editorConfig.RewardsSoundSave);
	m_editorConfig.RewardsSoundBuild            = globalstate.getCustomConfigBool("RewardsSoundBuild", m_editorConfig.RewardsSoundBuild);
	m_editorConfig.RewardsSoundBuildFailed      = globalstate.getCustomConfigBool("RewardsSoundBuildFailed", m_editorConfig.RewardsSoundBuildFailed);
	m_editorConfig.RewardsSoundImport           = globalstate.getCustomConfigBool("RewardsSoundImport", m_editorConfig.RewardsSoundImport);
	m_editorConfig.RewardsSoundCompile          = globalstate.getCustomConfigBool("RewardsSoundCompile", m_editorConfig.RewardsSoundCompile);
	m_editorConfig.RewardsSoundCompileFailed    = globalstate.getCustomConfigBool("RewardsSoundCompileFailed", m_editorConfig.RewardsSoundCompileFailed);
	m_editorConfig.RewardsSoundCommit           = globalstate.getCustomConfigBool("RewardsSoundCommit", m_editorConfig.RewardsSoundCommit);
	m_editorConfig.RewardsSoundTutorial         = globalstate.getCustomConfigBool("RewardsSoundTutorial", m_editorConfig.RewardsSoundTutorial);
	m_editorConfig.RewardsSoundProblem          = globalstate.getCustomConfigBool("RewardsSoundProblem", m_editorConfig.RewardsSoundProblem);
	m_editorConfig.RewardsSoundDragDrop         = globalstate.getCustomConfigBool("RewardsSoundDragDrop", m_editorConfig.RewardsSoundDragDrop);
	m_editorConfig.RewardsProblemPulse          = globalstate.getCustomConfigBool("RewardsProblemPulse", m_editorConfig.RewardsProblemPulse);
	m_editorConfig.NotificationPopups           = globalstate.getCustomConfigBool("NotificationPopups", m_editorConfig.NotificationPopups);
	m_editorConfig.RewardsShowProgress          = globalstate.getCustomConfigBool("RewardsShowProgress", m_editorConfig.RewardsShowProgress);
	m_editorConfig.RewardsCounterTick           = globalstate.getCustomConfigBool("RewardsCounterTick", m_editorConfig.RewardsCounterTick);
	m_editorConfig.RewardsStreakTooltip         = globalstate.getCustomConfigBool("RewardsStreakTooltip", m_editorConfig.RewardsStreakTooltip);
	m_editorConfig.EditorSoundsMuted            = globalstate.getCustomConfigBool("EditorSoundsMuted", m_editorConfig.EditorSoundsMuted);
	// Reduced Motion's "Follow System" asks the system through this; before
	// the first frame, so the first footer already follows it.
	HE::Ed::Rewards::setSystemMotionQuery(&HE::Ed::systemReducesMotionQuery);
	// The environment overrides the stored config in one direction only: it can
	// turn the bridge ON for a single run (a headless test, a scripted session),
	// never off. Same shape as HE_COLLAB_OFFLINE and the HE_DUMP_* family.
	//
	// Held in its own members rather than folded into m_editorConfig, because
	// the config is written back on exit: a run started with HE_MCP=1 would
	// otherwise leave the listener enabled for the next one the human starts by
	// hand, which is exactly the surprise the default-off setting exists to
	// prevent.
	if (const char* envMcp = std::getenv("HE_MCP"))
		m_mcpEnvEnabled = (envMcp[0] == '1');
	if (const char* envMcpPort = std::getenv("HE_MCP_PORT"))
	{
		const int p = std::atoi(envMcpPort);
		if (p > 0 && p < 65536) m_mcpEnvPort = p;
	}
	m_editorConfig.UiFontScale                 = globalstate.getCustomConfigFloat("UiFontScale",       m_editorConfig.UiFontScale);
	m_editorConfig.EditorCameraSpeed           = globalstate.getCustomConfigFloat("EditorCameraSpeed", m_editorConfig.EditorCameraSpeed);
	// The viewport's show flags (ground grid, colliders, icons…). They live in
	// ViewportPanel next to the code that reads them, so the config talks to
	// that state directly rather than keeping a second copy in EditorConfig for
	// the two of them to disagree over; the table keeps this a loop.
	{
		int n = 0;
		const ViewportPanel::ShowFlagField* fields = ViewportPanel::showFlagFields(n);
		ViewportPanel::ShowFlags& flags = ViewportPanel::showFlags();
		for (int i = 0; i < n; ++i)
			flags.*(fields[i].member) =
				globalstate.getCustomConfigBool(fields[i].configKey, flags.*(fields[i].member));
	}
	m_editorConfig.MaxFps                      = globalstate.getCustomConfigFloat("MaxFps",            m_editorConfig.MaxFps);
	m_editorConfig.PointerInput                = globalstate.getCustomConfigInt("PointerInput",        m_editorConfig.PointerInput);
	m_editorConfig.GamepadStickDeadzone        = globalstate.getCustomConfigFloat("GamepadStickDeadzone",   m_editorConfig.GamepadStickDeadzone);
	m_editorConfig.GamepadTriggerDeadzone      = globalstate.getCustomConfigFloat("GamepadTriggerDeadzone", m_editorConfig.GamepadTriggerDeadzone);
	// Input owns the live deadzones; the config is only their overnight home.
	input().stickDeadzone   = m_editorConfig.GamepadStickDeadzone;
	input().triggerDeadzone = m_editorConfig.GamepadTriggerDeadzone;
	m_editorConfig.BloomEnabled                = globalstate.getCustomConfigBool("BloomEnabled",        m_editorConfig.BloomEnabled);
	m_editorConfig.BloomThreshold              = globalstate.getCustomConfigFloat("BloomThreshold",     m_editorConfig.BloomThreshold);
	m_editorConfig.BloomIntensity              = globalstate.getCustomConfigFloat("BloomIntensity",     m_editorConfig.BloomIntensity);
	m_editorConfig.SSAOEnabled                 = globalstate.getCustomConfigBool("SSAOEnabled",         m_editorConfig.SSAOEnabled);
	m_editorConfig.SSAORadius                  = globalstate.getCustomConfigFloat("SSAORadius",         m_editorConfig.SSAORadius);
	m_editorConfig.SSAOIntensity               = globalstate.getCustomConfigFloat("SSAOIntensity",      m_editorConfig.SSAOIntensity);
	m_editorConfig.SSAOMethod                  = globalstate.getCustomConfigInt("SSAOMethod",           m_editorConfig.SSAOMethod);
	m_editorConfig.DoFEnabled                  = globalstate.getCustomConfigBool("DoFEnabled",          m_editorConfig.DoFEnabled);
	m_editorConfig.DoFFocusDistance            = globalstate.getCustomConfigFloat("DoFFocusDistance",   m_editorConfig.DoFFocusDistance);
	m_editorConfig.DoFFocusRange               = globalstate.getCustomConfigFloat("DoFFocusRange",      m_editorConfig.DoFFocusRange);
	m_editorConfig.DoFAperture                 = globalstate.getCustomConfigFloat("DoFAperture",        m_editorConfig.DoFAperture);
	m_editorConfig.MotionBlurEnabled           = globalstate.getCustomConfigBool("MotionBlurEnabled",   m_editorConfig.MotionBlurEnabled);
	m_editorConfig.MotionBlurIntensity         = globalstate.getCustomConfigFloat("MotionBlurIntensity", m_editorConfig.MotionBlurIntensity);
	m_editorConfig.MotionBlurMax               = globalstate.getCustomConfigFloat("MotionBlurMax",      m_editorConfig.MotionBlurMax);
	m_editorConfig.AntiAliasing                = globalstate.getCustomConfigInt("AntiAliasing",         m_editorConfig.AntiAliasing);
	m_editorConfig.AASharpness                 = globalstate.getCustomConfigFloat("AASharpness",        m_editorConfig.AASharpness);
	m_editorConfig.RenderScale                 = globalstate.getCustomConfigFloat("RenderScale",        m_editorConfig.RenderScale);
	m_editorConfig.FrameGeneration             = std::clamp(globalstate.getCustomConfigInt("FrameGeneration", m_editorConfig.FrameGeneration), 1, 6);
	m_editorConfig.FrameGenerationDynamic      = globalstate.getCustomConfigBool("FrameGenerationDynamic", m_editorConfig.FrameGenerationDynamic);
	m_editorConfig.SpecularAA                  = globalstate.getCustomConfigBool("SpecularAA",          m_editorConfig.SpecularAA);
	m_editorConfig.SpecularAAStrength          = globalstate.getCustomConfigFloat("SpecularAAStrength", m_editorConfig.SpecularAAStrength);
	m_editorConfig.GpuParticles                = globalstate.getCustomConfigBool("GpuParticles",        m_editorConfig.GpuParticles);
	m_editorConfig.ParticleDensity             = globalstate.getCustomConfigFloat("ParticleDensity",    m_editorConfig.ParticleDensity);
	m_editorConfig.WeatherSoundInEditor        = globalstate.getCustomConfigBool("WeatherSoundInEditor", m_editorConfig.WeatherSoundInEditor);
	m_editorConfig.GlobalIlluminationEnabled   = globalstate.getCustomConfigBool("GlobalIlluminationEnabled", m_editorConfig.GlobalIlluminationEnabled);
	m_editorConfig.GIIndirectIntensity         = globalstate.getCustomConfigFloat("GIIndirectIntensity",      m_editorConfig.GIIndirectIntensity);
	m_editorConfig.GILightRadius               = globalstate.getCustomConfigFloat("GILightRadius",            m_editorConfig.GILightRadius);
	m_editorConfig.GIShadowQuality             = globalstate.getCustomConfigInt("GIShadowQuality",            m_editorConfig.GIShadowQuality);
	m_editorConfig.GIReflectionsEnabled        = globalstate.getCustomConfigBool("GIReflectionsEnabled",      m_editorConfig.GIReflectionsEnabled);
	m_editorConfig.GIReflIntensity             = globalstate.getCustomConfigFloat("GIReflIntensity",          m_editorConfig.GIReflIntensity);
	m_editorConfig.GIReflMaxRoughness          = globalstate.getCustomConfigFloat("GIReflMaxRoughness",       m_editorConfig.GIReflMaxRoughness);
	m_editorConfig.GIReflBlur                  = globalstate.getCustomConfigBool("GIReflBlur",                m_editorConfig.GIReflBlur);
	m_editorConfig.GIReflQuality               = globalstate.getCustomConfigInt("GIReflQuality",              m_editorConfig.GIReflQuality);
	m_editorConfig.GIReflBounces               = globalstate.getCustomConfigInt("GIReflBounces",              m_editorConfig.GIReflBounces);
	m_editorConfig.TextureQuality              = globalstate.getCustomConfigInt("TextureQuality",             m_editorConfig.TextureQuality);
	m_editorConfig.MaterialQuality             = globalstate.getCustomConfigInt("MaterialQuality",            m_editorConfig.MaterialQuality);
	m_editorConfig.RenderPath                  = globalstate.getCustomConfigInt("RenderPath",           m_editorConfig.RenderPath);
	m_editorConfig.OcclusionCulling            = globalstate.getCustomConfigBool("OcclusionCulling",    m_editorConfig.OcclusionCulling);
	m_editorConfig.RuntimeVirtualTextures      = globalstate.getCustomConfigBool("RuntimeVirtualTextures", m_editorConfig.RuntimeVirtualTextures);
	// Before any material is generated: the capability of the backend corrects it on the first tick (the renderer is not up yet).
	HE::matSetRvtEnabled(HE::landscape::RvtLandscape::wanted(m_editorConfig.RuntimeVirtualTextures, true));
	m_editorConfig.SSREnabled                  = globalstate.getCustomConfigBool("SSREnabled",          m_editorConfig.SSREnabled);
	m_editorConfig.SSRIntensity                = globalstate.getCustomConfigFloat("SSRIntensity",       m_editorConfig.SSRIntensity);
	m_editorConfig.SSRQuality                  = globalstate.getCustomConfigInt("SSRQuality",           m_editorConfig.SSRQuality);
	m_editorConfig.SSRMaxRoughness             = globalstate.getCustomConfigFloat("SSRMaxRoughness",    m_editorConfig.SSRMaxRoughness);
	m_editorConfig.QuickSettingsFavorites      = globalstate.getCustomConfigString("QuickSettingsFavorites", m_editorConfig.QuickSettingsFavorites);
	m_editorCamera.setFlySpeed(m_editorConfig.EditorCameraSpeed);
	// Restore the last editor camera view (saved on exit). Skipped on first run (no
	// saved view yet) so the default 3/4 framing of the world origin is used instead.
	if (globalstate.getCustomConfigBool("EditorCamValid", false))
	{
		const glm::vec3 camPos(
			globalstate.getCustomConfigFloat("EditorCamPosX", m_editorCamera.position().x),
			globalstate.getCustomConfigFloat("EditorCamPosY", m_editorCamera.position().y),
			globalstate.getCustomConfigFloat("EditorCamPosZ", m_editorCamera.position().z));
		m_editorCamera.restoreView(
			camPos,
			globalstate.getCustomConfigFloat("EditorCamYaw",   m_editorCamera.yaw()),
			globalstate.getCustomConfigFloat("EditorCamPitch", m_editorCamera.pitch()),
			globalstate.getCustomConfigFloat("EditorCamPivot", m_editorCamera.pivotDistance()));
		m_editorCamera.setOrthographic(globalstate.getCustomConfigBool("EditorCamOrtho", false));
	}
	// The camera bookmarks (digit keys) ride next to the view, one string.
	CameraBookmarks::editorSet() = CameraBookmarks::Set::decode(
		globalstate.getCustomConfigString("EditorCamBookmarks", ""));
#ifdef HE_IMGUI_ENABLED
	// The user's rebound shortcuts, one string (only what differs from the
	// defaults — see EditorShortcuts::encode).
	EditorShortcuts::decode(globalstate.getCustomConfigString(ShortcutsPage::kConfigKey, ""));
#endif
	setMaxFps(m_editorConfig.MaxFps);   // VSync-off frame cap (0 = unlimited)

#ifdef HE_IMGUI_ENABLED
	splashStatus("Loading icons", 0.6f);
	// ── Load HC_Logo ──────────────────────────────────────────────────────────
	{
		const char* basePath = SDL_GetBasePath();
		std::string logoPath = std::string(basePath ? basePath : "") + "Images/HC_Logo.png";

		int w = 0, h = 0, ch = 0;
		unsigned char* pixels = stbi_load(logoPath.c_str(), &w, &h, &ch, 4);
		if (pixels)
		{
#ifndef __APPLE__
			// ── Window icon via SDL ───────────────────────────────────────────
			// On macOS the Dock/app icon comes from the .app bundle's icns
			// (CFBundleIconFile, set by scripts/package_macos.sh). Overriding it
			// at runtime would replace the polished squircle with the bare logo,
			// so we skip it here and let the bundle icon stand.
			SDL_Surface* iconSurface = SDL_CreateSurfaceFrom(
				w, h, SDL_PIXELFORMAT_RGBA32, pixels, w * 4);
			if (iconSurface && window() && window()->GetNativeWindow())
			{
				SDL_SetWindowIcon(window()->GetNativeWindow(), iconSurface);
				SDL_DestroySurface(iconSurface);
			}
#endif

			// ── ImGui texture (via abstract renderer API) ────────────────────
			if (void* handle = renderer()->CreateImGuiTexture(pixels, w, h))
			{
				m_logoTexture = static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(handle));
				m_logoW = w;
				m_logoH = h;
			}
			stbi_image_free(pixels);
			HE_LOG_INFO(Editor, "%s", ("EditorApplication: logo loaded from " + logoPath).c_str());
		}
		else
		{
			HE_LOG_WARN(Editor, "%s", ("EditorApplication: logo not found at " + logoPath).c_str());
		}
	}

	// ── Load Content Browser Icons ────────────────────────────────────────────
	{
		const char* basePath = SDL_GetBasePath();
		std::string imgDir   = std::string(basePath ? basePath : "") + "Images/";

		struct IconEntry { const char* file; ImTextureID* target; };
		IconEntry icons[] = {
			{ "Folder.png",   &m_iconFolder   },
			{ "Material.png", &m_iconMaterial },
			{ "Model2D.png",  &m_iconModel2d  },
			{ "Model3D.png",  &m_iconModel3d  },
			{ "Script.png",   &m_iconScript   },
			{ "Sound.png",    &m_iconSound    },
			{ "Texture.png",  &m_iconTexture  },
			{ "Scene.png",    &m_iconScene    },
			{ "Play.tga",     &m_iconPlay     },
			{ "Stop.tga",     &m_iconStop     },
			{ "undo.png",     &m_iconUndo     },
			{ "redo.png",     &m_iconRedo     },
			// Per-asset-type glyphs (scripts/make_asset_icons.py). File names are
			// the HE::AssetType spelling so the mapping stays obvious.
			{ "MaterialFunction.png",     &m_iconMaterialFunction     },
			{ "Shader.png",               &m_iconShader               },
			{ "Prefab.png",               &m_iconPrefab               },
			{ "AnimationClip.png",        &m_iconAnimationClip        },
			{ "PropertyAnimClip.png",     &m_iconPropertyAnimClip     },
			{ "Widget.png",               &m_iconWidget               },
			{ "HorizonCodeClass.png",     &m_iconHorizonCodeClass     },
			{ "InputAction.png",          &m_iconInputAction          },
			{ "InputMappingContext.png",  &m_iconInputMappingContext  },
			{ "ParticleSystem.png",       &m_iconParticleSystem       },
			{ "AnimatorStateMachine.png", &m_iconAnimatorStateMachine },
			{ "Font.png",                 &m_iconFont                 },
		};
		for (auto& entry : icons)
		{
			std::string path = imgDir + entry.file;
			int w = 0, h = 0, ch = 0;
			unsigned char* pixels = stbi_load(path.c_str(), &w, &h, &ch, 4);
			if (pixels)
			{
				if (void* handle = renderer()->CreateImGuiTexture(pixels, w, h))
					*entry.target = static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(handle));
				stbi_image_free(pixels);
				HE_LOG_INFO(Editor, "%s", ("EditorApplication: icon loaded — " + path).c_str());
			}
			else
			{
				HE_LOG_WARN(Editor, "%s", ("EditorApplication: icon not found — " + path).c_str());
			}
		}
	}
#endif // HE_IMGUI_ENABLED

	// ── Load the night-sky moon texture ───────────────────────────────────────
	// Pushed to the renderer (not ImGui), so it loads in headless builds too —
	// before the validation dump below renders.
	if (renderer())
	{
		const char* basePath = SDL_GetBasePath();
		std::string moonPath = std::string(basePath ? basePath : "") + "Images/moon.png";

		int w = 0, h = 0, ch = 0;
		unsigned char* pixels = stbi_load(moonPath.c_str(), &w, &h, &ch, 4);
		if (pixels)
		{
			renderer()->SetMoonTexture(pixels, w, h);
			stbi_image_free(pixels);
			HE_LOG_INFO(Editor, "%s", ("EditorApplication: moon texture loaded from " + moonPath).c_str());
		}
		else
		{
			HE_LOG_WARN(Editor, "%s", ("EditorApplication: moon texture not found at " + moonPath).c_str());
		}
	}

	splashStatus("Creating the world", 0.7f);
	// Create the editor world and register it with the base Application
	m_editorWorld = std::make_unique<HorizonWorld>();
	// Route the world's HorizonCode through the app-wide runtime so widgets, the
	// level script and the GameInstance share one interpreter (and the
	// GameInstance survives scene switches).
	m_editorWorld->setScriptRuntime(&m_gameInstance.runtime());
	// Lua and Python hear the widgets' events too (UI.md), the Play session's
	// script instances, resolved at call time.
	m_editorWorld->widgets().setScriptEventSink(
		[this](int widget, uint32_t element, const char* event, const HorizonCode::Value& arg)
		{ WidgetScriptEvents::deliver(m_scriptContext.get(), m_scriptInstances,
		                              m_editorWorld->widgets().scriptOwner(widget), widget, element, event, arg); });
	m_editorWorld->widgets().setSoundSink([this](const std::string& path)
	{
		// An element's Hover / Click / Focus Sound: flat (no position), on the
		// asset's own bus. Silent while audio is not running.
		if (!m_audioEngine.isInitialized() || path.empty()) return;
		const AudioAsset* a = contentManager().getAudio(contentManager().loadAsset(path));
		if (a && !a->audioData.empty()) m_audioEngine.play(*a);
	});
	// What an InputGlyph writes on its keycap: player one's binding on the device
	// in hand. Outside play there are no players and the glyph shows the action's name.
	m_editorWorld->widgets().setInputGlyphSource(
		[this](const std::string& action) { return m_playerHost.glyphName(action); });
	// …and that one runtime reports every node it executes to the editor, which
	// is what lights nodes up on the canvas while a level plays or a widget is
	// previewed (HcExecTrace.h). Installed once, here, for the same reason the
	// console sink is: whatever runs, runs through this runtime.
	HcExecTrace::attach(m_gameInstance.runtime());
	// Widget + object nodes route to the editor world's WidgetManager and the
	// app runtime (+ ContentManager to load assets).
	{
		HorizonCode::Runtime::Services svc;
		svc.createWidget  = [this](const std::string& p, const HorizonCode::SpawnValues& spawn)
		{ return m_editorWorld ? m_editorWorld->widgets().createWidget(contentManager(), p, &spawn) : 0; };
		svc.showWidget    = [this](int id){ if (m_editorWorld) m_editorWorld->widgets().showWidget(id); };
		svc.hideWidget    = [this](int id){ if (m_editorWorld) m_editorWorld->widgets().hideWidget(id); };
		svc.destroyWidget = [this](int id){ if (m_editorWorld) m_editorWorld->widgets().destroyWidget(id); };
		// The app-level half of every Ctx, published once, here — the same wiring
		// the packaged game does in GameApplication::OnInit, because a preview
		// that spawns differently from the build is not a preview. The three
		// pointers outlive a play session (they are members of this object); what
		// they point AT knows whether a session is running.
		g_host.audio    = &m_audioEngine;
		g_host.runtime  = &m_gameInstance.runtime();
		g_host.entities = &m_entityHost;
		g_host.antiCheat = &m_antiCheat;
		g_host.net       = &m_netSession;
		// ONE anti-cheat host, as in the packaged game: the session attaches its
		// service to the (preview) host the rows read and the frame pumps.
		m_netSession.setAntiCheatHost(&m_antiCheat);
		// Script and native subscriptions to HorizonCode variables, routed by the
		// same HcWatchEvents the packaged game uses (GameApplication::OnInit).
		// Looked up at call time: outside play there is no script context and no
		// module, and the dispatcher drops what it cannot deliver.
		m_gameInstance.runtime().onVariableChanged =
			[this](HorizonCode::InstanceId owner, const std::string& var,
			       const HorizonCode::Value& old, const HorizonCode::Value& now,
			       const std::vector<uint64_t>& tokens)
			{
				HcWatchEvents::dispatch(m_gameInstance.runtime(), owner, var, old, now, tokens,
				                        m_scriptContext.get(), &m_scriptInstances);
			};
		// The session's hooks into this host, the same two the packaged game
		// binds (GameApplication) — a preview that spawned differently from the
		// shipped build would be a preview of something else.
		m_netSession.setSpawnFunction(
			[this](const std::string& classPath, const glm::vec3& pos, const glm::vec3& rot,
			       HE::Net::Game::PlayerId owner) -> Entity {
				if (!m_entityHost.running()) return entt::null;
				const float p[3] { pos.x, pos.y, pos.z };
				const float r[3] { rot.x, rot.y, rot.z };
				const HorizonCode::ResolvedClass rc =
					HorizonCode::resolveClassAsset(contentManager(), classPath);
				if (!HorizonCode::engineClassIsA(rc.engineBase, "Entity")) return entt::null;
				const EntityHost::Spawned made =
					m_entityHost.spawn(classPath, entt::null, p, r);
				// OURS only — another player's character must not be driven by
				// this window's keyboard (plan §5.4 point 4).
				if (made.entity != entt::null &&
				    owner == m_netSession.localPlayer() &&
				    HorizonCode::engineClassIsA(rc.engineBase, "PlayerCharacter"))
					m_playerHost.addCharacter(made.instance);
				return made.entity;
			});
		m_netSession.setDespawnFunction([this](Entity e) {
			if (const HorizonCode::InstanceId inst = m_entityHost.instanceOf(e))
				g_host.destroyObject(inst);
		});
		m_netSession.setControlFunction([this](Entity character, std::uint32_t) {
			const HorizonCode::InstanceId inst = m_entityHost.instanceOf(character);
			if (inst == 0) return;
			const auto& controllers = m_playerHost.controllers();
			if (controllers.empty()) { m_playerHost.addCharacter(inst); return; }
			HE::impl::player::possess(controllers.front(), inst);
		});
		// The same variable source the packaged game binds: EntityHost is what
		// knows which HorizonCode instance sits on which entity, and the
		// replicator reads the class's replicated variables through it.
		m_netSession.setVariableSource(
			&m_gameInstance.runtime(),
			[this](Entity e) { return m_entityHost.instanceOf(e); });
		// Preview from the first frame: a report in the editor is something to
		// read, never something that drops a player (plan §6.2.6). The sink is
		// the one dispatcher the packaged game uses (AntiCheatEvents), so a
		// handler that works here works there.
		m_antiCheat.setPreview(true);
		m_antiCheat.setEventSink([this](int reportId, const HE::AntiCheat::Report& r) {
			AntiCheatEvents::dispatch(reportId, r, &m_gameInstance.runtime(), m_editorWorld.get(),
			                          &m_entityHost, m_antiCheat.replication(),
			                          m_scriptContext.get(), &m_scriptInstances);
		});
		// In the editor "quit" is not closing the editor: a game played in a
		// viewport is a preview, so its Exit button ends the preview. Parked
		// rather than run — see m_playStopRequested.
		g_host.quit     = [this]{ m_playStopRequested = true; };
		// The window a previewed graph is actually looking at is the editor's,
		// which it may ASK about and may not change. See HostCtxParts for why
		// the other two rows stay unbound.
		g_host.windowSize = [this] {
			const HE::Window* w = window();
			return w ? glm::vec2(static_cast<float>(w->GetWidth()),
			                     static_cast<float>(w->GetHeight()))
			         : glm::vec2(0.0f);
		};
		g_host.requestRedraw = [this] { requestRedraw(); };
		g_host.createObject = [this](const std::string& p, const float* pos,
		                          const float* rot) -> uint32_t {
			const HE::UUID id = contentManager().loadAsset(p);
			const HorizonCodeClassAsset* a = contentManager().getHorizonCodeClass(id);
			if (!a) return 0u;
			// Copied before the resolve, which loads this class's whole ancestor
			// chain and moves every asset pointer with it. `a` is dead below; the
			// path is not, because it is a copy.
			const std::string assetPath = a->path;
			// Resolve the inheritance chain once: it decides BOTH whether this is
			// an Entity class (the resolved engine base, not the raw string) and
			// what graph actually runs (this class's own plus everything it
			// inherits, overrides applied).
			HorizonCode::ResolvedClass rc =
				HorizonCode::resolveClassAsset(contentManager(), assetPath);
			// An Entity class has a BODY, so it goes through the host that gives
			// it one. Creating it here instead would produce a half-object: it
			// would answer a Cast to Entity, own no entity, and never tick.
			if (HorizonCode::engineClassIsA(rc.engineBase, "Entity") && m_entityHost.running())
			{
				// ONLY THE AUTHORITY MAKES REPLICATED OBJECTS (plan §5.4 point
				// 2), the same rule the packaged game follows — and through the
				// same function, so a preview that joined a session behaves like
				// a shipped client rather than like a second host.
				if (m_netSession.refuseClientSpawn(assetPath)) return 0u;
				// Placement travels with the spawn (null = authored), so
				// Construct/BeginPlay already run at the destination.
				// The spawn is given its PHYSICS inside the host, before
				// Construct and BeginPlay run — see EntityHost::spawn. Not here:
				// this service only ever sees the instance id, and by the time it
				// does, the graph's first frame (which routinely asks whether it
				// is grounded, or pushes itself) has already happened. What this
				// file owes that is the setPhysicsWorld() handover at play start.
				const HorizonCode::InstanceId inst =
					m_entityHost.spawn(assetPath, entt::null, pos, rot).instance;
				// The PlayerHost no longer creates characters, so this is the only
				// place it can learn that one exists — and it has to, or a project
				// without a controller loses its input in PIE.
				if (HorizonCode::engineClassIsA(rc.engineBase, "PlayerCharacter"))
					m_playerHost.addCharacter(inst);
				return inst;
			}
			// Below here the object has no body at all, so a placement has nothing
			// to be written to: pos/rot are deliberately dropped, not defaulted.
			//
			// The asset's OWN path is the class key, not the string the node
			// happened to spell: it is the same value the compiled class table
			// is keyed by, so an interpreted and a compiled instance of one
			// class are never two different classes to a Cast.
			const HorizonCode::InstanceId inst = m_gameInstance.runtime().addLevels(
				std::move(rc.levels), {}, { assetPath, rc.engineBase, rc.chain });
			m_gameInstance.runtime().fireConstruct(inst); // let the object init
			return inst;
		};
		g_host.destroyObject = [this](uint32_t ref){
			auto& rt = m_gameInstance.runtime();
			if (ref == 0 || ref == rt.gameInstance()) return;
			// An Entity class owns a body, and destroying the object has to take
			// it too — otherwise a mesh without any logic stays standing in the
			// scene. Read the entity BEFORE the instance goes (afterwards there
			// is nothing left to ask) and destroy it AFTER, so Destruct can still
			// reach its own entity.
			const uint32_t owned = rt.ownedEntity(ref);
			rt.destroy(ref); // fires "Destruct"
			if (owned != 0 && m_editorWorld &&
			    m_editorWorld->registry().valid(static_cast<Entity>(owned)))
			{
				// The physics representation goes with it, and it has to go BEFORE
				// the entity does: afterwards the HierarchyComponent is gone and the
				// subtree cannot be walked, so every child's body would stay behind
				// as an invisible wall. step()'s reap would collect them a frame
				// later; naming them here leaves no frame in which a destroyed
				// object still blocks a shot. After Destruct, so that handler still
				// sees a world it can push against.
				if (m_physicsWorld)
					m_physicsWorld->removeEntityTree(*m_editorWorld, owned);
				m_editorWorld->destroyEntity(static_cast<Entity>(owned));
			}
		};
		// HorizonCode reaches the two through its services; the registry rows Lua
		// and Python call reach the SAME lambdas through the Ctx apiCtx() builds.
		// Copies of one std::function, not a second implementation.
		svc.createObject  = g_host.createObject;
		svc.destroyObject = g_host.destroyObject;
		// EngineCall nodes dispatch through the HE::impl registry against the editor
		// world, physics and content — resolved at CALL time, so PIE entering and
		// leaving play (which creates and destroys the physics world) needs no
		// rebinding. Outside play mode physics is null and those nodes no-op,
		// which is the honest answer: nothing is simulating.
		//
		// The Ctx a call runs against, for the dispatcher below and for compiled
		// code calling HE::impl directly — one builder, so the two cannot drift.
		auto callCtx = [this](HorizonCode::InstanceId self) -> HE::impl::Ctx {
			// fs/save sandbox: the project's Saved/ directory (follows the loaded
			// project; setSandboxRoot is a cheap string assign).
			const std::string& projPath = m_projectManager.currentProject().path;
			if (!projPath.empty())
				HE::impl::fs::setSandboxRoot(
					(std::filesystem::path(projPath).parent_path() / "Saved").string());
			// …and what this project permits, refreshed here for the same reason
			// and at the same cost. The editor is gated by the SAME block as the
			// shipped app on purpose: a preview that may delete a stranger's
			// directory while the export may not is the worse of the two, because
			// the damage lands on the author's own machine before anything could
			// have been shipped.
			{
				const ProjectData& p = m_projectManager.currentProject();
				HE::impl::perm::Grants g;
				g.files     = p.allowFiles;
				g.processes = p.allowProcesses;
				g.network   = p.allowNetwork;
				HE::impl::perm::set(g);
			}
			// The caller travels along: a few rows answer "who am I" — which
			// entity this object sits on, above all — and world state cannot.
			// So does the rest of the app-level half (audio, runtime, entity
			// host, the object services and what "quit" means in this host):
			// apiCtx() is the one place that fills it.
			return apiCtx(m_editorWorld.get(), m_physicsWorld.get(), &contentManager(), self);
		};
		svc.callApi = [callCtx](HorizonCode::InstanceId self, const std::string& id,
		                     const std::vector<HorizonCode::Value>& args)
			-> std::vector<HorizonCode::Value> {
			const HE::impl::ApiFn* fn = HE::impl::find(id);
			// An id the registry does not know is almost always an OLD graph whose
			// EngineCall node names a row that has since been removed or renamed
			// (widget.create and its three lifecycle siblings, most recently).
			// Returning {} silently made that look like a call that simply did
			// nothing. The codegen path already throws on it; only the interpreter
			// was quiet. Deliberately NOT inside HE::impl::find(): nullptr is
			// ordinary control flow for its other callers, which run per frame
			// while drawing.
			if (!fn) {
				{
					const std::string hint = HE::impl::replacementHint(id);
					HE_LOG_WARN(Script, "callApi: unknown engine api '%s' (%s) - call skipped", id.c_str(),
					            hint.empty() ? "removed or renamed?" : hint.c_str());
				}
				return {};
			}
			HE::impl::Ctx c = callCtx(self);
			return fn->invoke(c, args);
		};
		// Compiled HorizonCode calling HE::impl directly (Engine::Scripting::HorizonCode::Scope) gets
		// the Ctx the dispatcher above builds, sandbox and grants included.
		svc.apiCtx = [callCtx](HorizonCode::InstanceId self, HE::impl::Ctx& out) {
			out = callCtx(self);
		};
		m_gameInstance.runtime().setServices(std::move(svc));
	}
	setWorld(m_editorWorld.get());
	m_propScriptEngine = std::make_unique<ScriptEngine>();
	m_undo.setWorld(m_editorWorld.get());
	// Same reason as openScene/m_collab.onWorldReplacing: restore()'s clear()
	// recycles entt ids, so an RVT segment would alias the loaded snapshot's entities.
	m_undo.onWorldReplacing([this] { if (m_rvtLandscape) m_rvtLandscape->detach(); });

	if (!m_audioEngine.init())
		HE_LOG_WARN(Editor, "%s", "EditorApplication: audio engine init failed (no audio playback)");

	HE_LOG_INFO(Editor, "%s", "EditorApplication: HorizonWorld created and registered");

	// Register the project-loaded callback BEFORE the first loadProject call so
	// the startup scene is already loaded when OnInit returns.
	m_projectManager.setOnProjectLoaded([this](const std::string& sceneAbsPath)
	{
		// A no-op after endProjectSession; the one teardown for the loads that do
		// not pass through it (a project created over an open one).
		endProjectRuntime();
		setWorld(m_editorWorld.get());

		// The recovery snapshot changes hands with the project. The previous
		// project's LIVE copy goes if its scene was clean — nothing was lost, so
		// there is nothing to offer — and STAYS if it was dirty: switching
		// projects asks about unsaved asset tabs but not about the scene
		// (EditorUI::endProjectSession), so the snapshot is the only copy of
		// those edits and the next opening of that project may offer it. Then
		// the new project's leftover from an earlier run is set aside before
		// this run's first timer can overwrite it.
		if (!m_autosave.dir().empty() && m_undo.revision() == m_savedRevision)
			m_autosave.clear();
		m_autosave.configure(HE::Ed::SceneAutosave::recoveryDirForProject(
			m_projectManager.currentProject().path));
		// So do the HorizonCode breakpoints: the previous project's go (they
		// are already in ITS Saved/Breakpoints.json, written through on every
		// change), this project's come back from its own file.
		HcExecTrace::setBreakpointStore(
			HcExecTrace::breakpointStoreForProject(m_projectManager.currentProject().path));
		// Assigned, not merged: an offer the previous project never answered
		// belongs to that project's folder and must not be shown over this one.
		m_recoveryOffer = m_autosave.promoteStale();
		if (m_recoveryOffer)
			HE_LOG_WARN(Editor, "%s",
				("EditorApplication: a recovery snapshot from an earlier session is waiting at " +
				 m_recoveryOffer->snapshotPath + " (scene: " +
				 (m_recoveryOffer->scenePath.empty() ? std::string("<unsaved>")
				                                     : m_recoveryOffer->scenePath) + ")").c_str());
		// The headless dump quits after one frame: nobody is there to answer,
		// and a modal across the screenshot is not what the caller asked for.
		// The file stays where it is for the next interactive start.
		if (!m_dumpPath.empty()) m_recoveryOffer.reset();

		// The asset tabs' copies change hands too. Unlike the scene's, the
		// previous project's go unconditionally: endProjectSession has already
		// asked about every unsaved asset and dropped the panel state, so what
		// the copies held was saved or knowingly let go.
		if (!m_assetAutosave.dir().empty()) m_assetAutosave.clear();
		{
			const std::string& proj = m_projectManager.currentProject().path;
			m_assetAutosave.configure(HE::Ed::AssetAutosave::recoveryDirForProject(proj),
			                          HE::Ed::AssetAutosave::projectRootFor(proj));
		}
		m_assetRecoveryOffers.clear();
		m_reloadTabsAfterPoll.clear();
		if (m_assetAutosave.promoteStale() > 0)
		{
			m_assetRecoveryOffers = m_assetAutosave.pending();
			HE_LOG_WARN(Editor, "%s",
				("EditorApplication: " + std::to_string(m_assetRecoveryOffers.size()) +
				 " asset recovery cop" + (m_assetRecoveryOffers.size() == 1 ? "y" : "ies") +
				 " from an earlier session waiting in " + m_assetAutosave.pendingDir()).c_str());
		}
		if (!m_dumpPath.empty()) m_assetRecoveryOffers.clear();

		// Which scripts this project's text needs, as early as the project is
		// known: the font atlas is baked ONCE and every backend uploads it once,
		// so a mask that arrives after the first label was drawn cannot be
		// applied. uiSetFontScripts says so rather than half-applying it, and
		// Project Settings ▸ Game ▸ Fonts turns that "no" into a sentence about
		// restarting. Opening a second project with a different answer in one
		// session is exactly that case.
		HE::uiSetFontScripts(m_projectManager.currentProject().fontScripts);
		HE::uiSetFontWeightBold(m_projectManager.currentProject().fontWeightBold);

		// The project's mixer buses into the editor's own audio device, so an
		// auditioned clip and the Audio Mixer window see them before play. The
		// buses of a previously opened project are torn down first — a bus
		// list is per project, and the engine outlives the project.
		if (m_audioEngine.isInitialized())
		{
			for (const std::string& bus : m_audioEngine.busNames())
				m_audioEngine.removeBus(bus);
			m_audioEngine.applyBusConfig(m_projectManager.currentProject().audioBuses);
		}

		// Point the ContentManager at this project's content folder so the
		// renderer and the content browser can resolve asset references.
		{
			std::filesystem::path projectPath = m_projectManager.currentProject().path;
			if (std::filesystem::is_regular_file(projectPath))
				projectPath = projectPath.parent_path();
			contentManager().setContentRoot((projectPath / "Content").string());
			// Source control follows the project. Repository discovery runs on the
			// worker, so this returns immediately and the panel shows "checking"
			// until the first answer lands.
			m_git.setCollab(&m_collab);
			m_git.openProject(projectPath);
			// Re-merge the Engine tree against THIS project's overrides (a
			// different project may have different Content/Engine/... files).
			if (m_globalState)
			{
				m_globalState->refreshEngineFolder(contentManager().engineContentRoot(),
				                                    contentManager().contentRoot());
				m_globalState->refreshSourceFolder(); // C++ Source/ tree (empty for non-C++)
			}
			// Index every .hasset's (UUID → path) so scene component references
			// (mesh/material UUIDs) resolve after a reload without a bulk preload.
			// (splashStatus is a no-op once the editor is up — this callback also
			// runs every time a project is opened later.)
			splashStatus("Indexing project content", 0.8f);
			const size_t indexed = contentManager().scanContentDirectory();
			HE_LOG_INFO(Editor, "%s",
				("EditorApplication: indexed " + std::to_string(indexed) + " content assets").c_str());

			// Struct/Enum definitions feed type dropdowns, script constants and
			// savegame templates — refresh the process-global registry eagerly so
			// they are complete before anything runs. Cleared first: a previously
			// opened project's types must not bleed into this one.
			HE::TypeRegistry::instance().clear();
			const size_t types = HE::TypeRegistry::refreshFromContent(contentManager());
			if (types)
				HE_LOG_INFO(Editor, "%s",
					("EditorApplication: registered " + std::to_string(types) +
					 " user type definitions").c_str());
			// C++ projects get the definitions as real C++ types in
			// Source/Generated/GameTypes.h (regenerated again on every panel save).
			if (m_projectManager.currentProject().scriptLanguage == ProjectScriptLanguage::Cpp)
				HE::writeCppTypesHeader(projectPath);
		}

		// The project's theme, in the editor's own widget runtime. A project names
		// one and the packaged application boots with it; without this the editor
		// kept the built-in default, so the live preview and the widget designer
		// both showed a theme the finished application never uses.
		{
			AppContext ctx = makeContext();
			ThemeAssetPanel::applyProjectTheme(ctx);
		}

		// Script log lines say which language wrote them. Same rule as the type
		// registry above — process-global state that follows the CURRENT project,
		// so it is re-set on every open rather than once at startup, and the
		// previous project's language cannot bleed into this one.
		HE::setScriptLogTag(scriptLogTagFor(m_projectManager.currentProject().scriptLanguage));

		// Load this project's app-wide GameInstance script (referenceable from
		// any scene via Get Game Instance; OnInit fires when play mode starts).
		loadGameInstanceGraph();

		// Restore the editor tabs that were open the last time this project was used.
		restoreOpenTabs();

		// An empty world for the project's scene. serializer.load ADDS to a world,
		// and File ▸ New Project over an open project gets here without
		// endProjectSession (which clears it through newScene): the old project's
		// entities stayed, a 100 km landscape among them, so the new project had
		// no Landscape create grid and its own landscape drew underneath. After
		// endProjectSession this clears an already empty world. Not newScene
		// itself: the recovery snapshots above have already changed hands.
		if (m_isPlaying) setPlayMode(false);
		if (m_rvtLandscape) m_rvtLandscape->detach();   // see newScene: clear() recycles entt ids
		m_editorWorld->clear();
		m_selection.clear();
		m_editorWorld->markHierarchyDirty();
		m_undo.clearHistory();
		m_savedRevision = m_undo.revision();

		m_currentScenePath.clear();
		if (!sceneAbsPath.empty())
		{
			splashStatus("Loading scene " +
			             std::filesystem::path(sceneAbsPath).stem().string(), 0.9f);
			SceneSerializer serializer;
			// Phase timings for the world-streaming baseline (Thema 153): the
			// whole startup load is one blocking call chain, and its parts
			// scale differently with entity count and asset count.
			using Clock = std::chrono::steady_clock;
			const auto ms = [](Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); };
			const Clock::time_point tLoad = Clock::now();
			bool ok = serializer.load(*m_editorWorld, sceneAbsPath, SerializeFormat::JSON);
			if (ok)
			{
				const Clock::time_point tSync = Clock::now();
				m_currentScenePath = sceneAbsPath;
				syncPrefabInstances("startup"); // same order as openScene: before the preload
				const Clock::time_point tPreload = Clock::now();
				SceneSystems::preloadAssetRefs(*m_editorWorld, contentManager());
				const Clock::time_point tWarmup = Clock::now();
				splashStatus("Compiling shaders", 0.90f);
				warmupWorldMaterials(/*waitForBuilds=*/true); // pipelines compile in the background; wait for them behind the splash
				const Clock::time_point tEnd = Clock::now();
				// The entity count is on the SceneLoadTiming line just before.
				HE_LOG_INFO(Editor, "SceneOpenTiming: loadMs=%.2f prefabSyncMs=%.2f "
				                    "preloadMs=%.2f warmupMs=%.2f totalMs=%.2f",
				            ms(tSync - tLoad), ms(tPreload - tSync), ms(tWarmup - tPreload),
				            ms(tEnd - tWarmup), ms(tEnd - tLoad));
				HE_LOG_INFO(Editor, "%s",
					("EditorApplication: startup scene loaded from " + sceneAbsPath).c_str());
			}
			else
				HE_LOG_WARN(Editor, "%s",
					("EditorApplication: failed to load startup scene from " + sceneAbsPath).c_str());
		}
		else
		{
			HE_LOG_INFO(Editor, "%s", "EditorApplication: no startup scene defined for this project");
		}
		// After the scene, so a project without a view of its own can be framed
		// on its landscape rather than started inside its hills.
		loadProjectCameraView(m_projectManager.currentProject().path);

		m_editorWorld->markHierarchyDirty();
		m_undo.clearHistory();
		m_savedRevision = m_undo.revision();
	});

	// A project double-clicked in the file manager wins over the last one. Loaded
	// the way the Project Hub loads a chosen file (ProjectHubPanel), because at
	// this point the Hub is what is open. A failure does NOT fall back to the
	// last project: the user asked for this one, and the Hub says why it did not
	// open instead of quietly showing something else.
	bool askedForProject = false;
	const std::string launchProject = pickLaunchProject(launchArguments(), askedForProject);
	if (askedForProject && launchProject.empty())
		m_hubOpenError = "The project file passed at launch could not be found.";
	else if (!launchProject.empty())
	{
		HE_LOG_INFO(Editor, "EditorApplication: opening %s (handed over at launch)",
		            launchProject.c_str());
		splashStatus("Opening " + std::filesystem::path(launchProject).stem().string(), 0.75f);
		if (m_dumpPath.empty())
		{
			// The engine-content check (sign in, download, ask about what is missing) runs
			// on the start screen before the project loads: the first frame hands it over.
			ProjectPreflight::requestAtStartup(launchProject);
		}
		else if (m_projectManager.loadProject(launchProject))
		{
			m_globalState->addKnownProject(launchProject);
			m_globalState->writeConfig();
			m_projectLoaded         = true;
			m_contentRefreshPending = true;
		}
		else
			m_hubOpenError = "Failed to load project file.";
	}
	// If a project was previously opened, load it now (triggers the callback above)
	else if (!m_globalState->getLastProjectPath().empty())
	{
		splashStatus("Opening " +
		             std::filesystem::path(m_globalState->getLastProjectPath())
		                 .stem().string(), 0.75f);
		if (m_dumpPath.empty())
			ProjectPreflight::requestAtStartup(m_globalState->getLastProjectPath());
		else if (m_projectManager.loadProject(m_globalState->getLastProjectPath()))
		{
			m_projectLoaded         = true;
			m_contentRefreshPending = true;
		}
	}

	// Headless validation screenshot: render + capture now, before the paced
	// main loop (which throttles when the window is occluded), then quit.
	if (!m_dumpPath.empty())
		dumpFrameHeadless();

	// Startup capability checks: the C++ toolchain (cmake + compiler, needed for
	// HorizonCode C++ export codegen and C++-language projects), source control,
	// and the router (whether hosting a collaboration session could work here).
	// All three are skipped for the headless dump path, which never reaches the
	// UI that shows them — and which quits immediately, so a network probe there
	// would only be something to wait for on the way out.
	if (m_dumpPath.empty())
	{
		startToolchainProbe();
		startGitProbe();
		startRouterProbe();
#ifdef HE_HAVE_LIBSSH2
		startSftpProbe();
#endif
		// The previous install an update left beside this one is kept; older
		// ones go now (a no-op in a build without the self-update).
		SelfUpdateDialog::startHousekeeping();
	}

	// The editor makes .heproj open with itself (Windows registry, Linux XDG files;
	// macOS has the Info.plist). Not in the headless runs: those are tests and
	// screenshots, and must not repoint the file type of whoever runs them.
	if (m_dumpPath.empty() && !HE::hiddenWindowRequested())
		registerProjectFileTypeAtStartup(*m_globalState);
}

// HeprojRegistration.h: looks now (a few registry values or small files), writes on
// a worker only when the registration is missing or points somewhere else. When
// another application handles .heproj nothing is written, and the person hears
// about it ONCE per application: the remembered name is read and written here, on
// the main thread, because GlobalState is not for the worker.
static void registerProjectFileTypeAtStartup(GlobalState& gs)
{
	const bool enabled = gs.getCustomConfigBool(HeprojRegistration::kSettingKey, true);
	const HeprojRegistration::StartupReport report = HeprojRegistration::startAtStartup(enabled);
	if (report.result.outcome != HeprojRegistration::Outcome::LeftAlone) return;

	const std::string& owner = report.result.detail;
	if (gs.getCustomConfigString(HeprojRegistration::kNoticeKey, "") == owner) return;
	gs.setCustomConfigEntry(HeprojRegistration::kNoticeKey, owner);
	HE::Ed::notify(HE::Ed::NoteLevel::Info,
	               ".heproj project files open with " + owner + ", so the editor left the file type alone",
	               "To open them with the Horizon Editor instead, use \"Open with\" in your file manager, "
	               "or run the script in the editor's FileTypes folder. The check can be switched off under "
	               "Edit > Preferences > Editor > Tool Status.");
}

void EditorApplication::startToolchainProbe()
{
	// Prefer a cmake bundled next to the editor (<app>/cmake) over a system cmake, so a
	// user only needs a C++ compiler. Set before probing (and any later export build).
	if (const char* base = SDL_GetBasePath())
		HE::hccg::setBundledCmakeDir(std::filesystem::path(base) / "cmake");

	if (m_toolchainThread.joinable()) m_toolchainThread.join();
	m_toolchainChecked.store(false, std::memory_order_release);
	m_toolchainThread = std::thread([this]
	{
		HE::hccg::ToolchainProbe probe = HE::hccg::probeToolchain();
		// HE_SIMULATE_MISSING_TOOLCHAIN=compiler|cmake|both: the probe reports
		// that part missing, so the export's toolchain gate and Tool Setup can be
		// checked on a machine that has everything (topic 222 step 3).
		if (const char* sim = std::getenv("HE_SIMULATE_MISSING_TOOLCHAIN"); sim && *sim)
		{
			const std::string s = sim;
			if (s == "cmake" || s == "both")    { probe.cmakeFound = false; probe.cmakeVersion.clear(); }
			if (s == "compiler" || s == "both") { probe.compilerFound = false; probe.compilerId.clear();
			                                      probe.detail = "simulated (HE_SIMULATE_MISSING_TOOLCHAIN)"; }
		}
		m_toolchainProbe = std::move(probe);
		m_toolchainChecked.store(true, std::memory_order_release);
	});
}

// Ask the Claude CLI whether it can reach this editor, and take the bridge-side
// baseline that makes the answer provable (plan §6.7).
//
// Started only when somebody looks at Tool Status, never at launch: the run
// starts `claude`, which starts the shim, which opens a connection to this
// process. That is the point — nothing weaker than a real handshake can tell
// "registered" from "working" — but it is also why it is not something to do
// behind the user's back on every start.
void EditorApplication::startClaudeProbe()
{
	if (m_claudeState == 1) return;               // one in flight is enough
	if (m_claudeThread.joinable()) m_claudeThread.join();

	m_claudeWorkerDone.store(false, std::memory_order_release);
	m_claudeState        = 1;
	m_claudeSettleFrames = 0;
	// Read HERE, on the frame thread, before anything can connect. The worker may
	// not touch the bridge at all.
	m_claudeAuthBaseline = m_mcp->authCount();

	const char* basePtr = SDL_GetBasePath();
	const std::filesystem::path base     = basePtr ? std::filesystem::path(basePtr)
	                                               : std::filesystem::path();
	const std::filesystem::path endpoint = m_mcp->endpointFile();

	m_claudeThread = std::thread([this, base, endpoint]
	{
		HE::Ed::McpClaudeProbe::Probe p = HE::Ed::McpClaudeProbe::probeClaude(base, endpoint);
		m_claudeResult = std::move(p);
		m_claudeWorkerDone.store(true, std::memory_order_release);
	});
}

void EditorApplication::pollClaudeProbe()
{
	if (m_claudeState != 1) return;
	if (!m_claudeWorkerDone.load(std::memory_order_acquire)) return;

	// Not finished the instant the CLI returns. The shim's connect, handshake and
	// hang-up are over on the wire by then, but the counter only moves inside the
	// pump, and this process has not necessarily looked at the socket yet. Three
	// pumps of grace — imperceptible next to the seconds the run itself took, and
	// the difference between a proven row and one that reports "did not reach
	// this editor" about a connection that did.
	if (++m_claudeSettleFrames < 3) return;

	// The counter cannot have moved for any other reason worth worrying about:
	// nothing else was invited during those seconds, and if a second client did
	// authenticate in the same window, the honest reading of that is still "a
	// client reached this editor while the check ran".
	m_claudeResult.authSeen   = m_mcp->authCount() > m_claudeAuthBaseline;
	m_claudeResult.authClient = m_mcp->lastAuthClient();
	m_claudeState = 2;
}

void EditorApplication::startGitProbe()
{
	// A git install re-probes when it ends; a second probe now would write
	// m_gitProbe at the same time.
	if (m_gitInstallRunning.load(std::memory_order_acquire)) return;
	if (m_gitThread.joinable()) m_gitThread.join();
	m_gitChecked.store(false, std::memory_order_release);
	m_gitThread = std::thread([this]
	{
		HE::Sc::GitProbe probe = HE::Sc::probeGit();
		m_gitProbe = std::move(probe);
		if (m_gitProbe.gitFound) m_gitReopenRepo.store(true, std::memory_order_release);
		m_gitChecked.store(true, std::memory_order_release);
	});
}

#ifdef HE_HAVE_LIBSSH2
// ── A write the export lock turned away ─────────────────────────────────────
// Called by whoever tried to change a file while an export runs (ProjectWriteGate),
// possibly many times in a row — an autosave-style retry loop, a batch import — and
// from any thread. One notification, re-armed at most every ten seconds, so the
// reason is on screen when the user pressed Save and not a toast per attempt.
static void onProjectWriteRefused(const char* what)
{
	static std::atomic<std::uint64_t> s_lastMs{ 0 };
	const std::uint64_t now  = HE::Ed::NotificationStore::nowMs();
	std::uint64_t       last = s_lastMs.load(std::memory_order_relaxed);
	if (last != 0 && now - last < 10'000) return;
	if (!s_lastMs.compare_exchange_strong(last, now)) return;

	HE::Ed::NoteSpec note;
	note.level  = HE::Ed::NoteLevel::Important;
	note.title  = "Export in progress";
	note.text   = "The project is locked until the export finishes — it is reading its files right now.";
	note.detail = std::string("You tried to ") + (what ? what : "change a file") +
	              ". Your edits stay open in the editor and can be saved afterwards.";
	note.key    = "export.lock";
	note.actions.push_back({ "Show Build", [] { BuildProgressDialog::requestOpen(); }, true });
	HE::Ed::notify(std::move(note));
}

// ── EngineContent sync failures → notifications ──────────────────────────────
// The library (HE_ContentSync) cannot talk to a user, and a worker thread that
// fails ends in a log warning and a callback most callers ignore. Its listener is
// installed once; it runs on whichever thread hit the failure, so everything here
// goes through the thread-safe notify().
//
// Three of the four kinds are reported elsewhere, with the context only a caller
// has, and are deliberately skipped here:
//   • Manifest — the startup probe and the post-publish refresh say what the failure
//     MEANS (offline, no cached catalogue, stale Content Browser).
//   • Download, Explicit — the Content Browser says which click it was for.
// What is left is what had no voice: files a scene pulled in by itself (Passive),
// of which a project can need dozens — so they are one notification with a count,
// not one toast per file — and the catalogue that could not be kept for offline use.
static void onContentSyncFailure(const HE::Cs::SyncFailure& f)
{
	using HE::Cs::SyncFailureKind;
	switch (f.kind)
	{
	case SyncFailureKind::Manifest:
		return;

	case SyncFailureKind::ManifestCache:
	{
		static std::atomic<bool> s_told{false};
		if (s_told.exchange(true)) return;   // once per session: it will fail the same way again
		HE::Ed::NoteSpec note;
		note.level  = HE::Ed::NoteLevel::Important;
		note.title  = "EngineContent";
		note.text   = "The EngineContent catalogue could not be saved for offline use.";
		note.detail = f.reason + " Without the cached copy, EngineContent will not appear "
		              "when the server cannot be reached.";
		note.key    = "contentsync.cache";
		HE::Ed::notify(std::move(note));
		return;
	}

	case SyncFailureKind::Download:
	{
		if (f.trigger == HE::Cs::DownloadTrigger::Explicit) return;
		// A burst is one notification: a scene that references forty missing files
		// produces forty of these within a second. The window restarts a minute
		// after it opened, so a later, unrelated failure is a fresh entry.
		static std::mutex     s_mutex;
		static int            s_count = 0;
		static std::uint64_t  s_windowStartMs = 0;
		const std::uint64_t   now = HE::Ed::NotificationStore::nowMs();

		HE::Ed::NoteSpec note;
		note.level = HE::Ed::NoteLevel::Important;
		note.title = "EngineContent download failed";
		note.key   = "contentsync.download";
		{
			std::lock_guard<std::mutex> lock(s_mutex);
			if (s_count == 0 || now - s_windowStartMs > 60'000) { s_count = 0; s_windowStartMs = now; }
			++s_count;
			if (s_count == 1)
			{
				note.text      = "\"" + std::filesystem::path(f.relativePath).filename().string() +
				                 "\" could not be downloaded.";
				note.assetPath = f.relativePath;
			}
			else
			{
				note.text = std::to_string(s_count) + " EngineContent files could not be downloaded.";
			}
		}
		note.detail = "A scene references EngineContent that the server did not hand over" +
		              (f.reason.empty() ? std::string(".") : ": " + f.reason + ".") +
		              " It stays missing until a later attempt succeeds.";
		HE::Ed::notify(std::move(note));
		return;
	}
	}
}

static void installContentSyncFailureListener()
{
	HE::Cs::EngineContentSync::instance().setFailureListener(&onContentSyncFailure);
}

// The manifest's {path, uuid} pairs, reshaped into the network-agnostic DTO
// GlobalState::refreshEngineFolder() accepts — see RemoteEngineAsset's comment
// in DiagnosticsStructs.h for why HE_Core cannot take the manifest type itself.
static std::vector<HE::RemoteEngineAsset> engineManifestAsRemoteAssets()
{
	std::vector<HE::RemoteEngineAsset> result;
	for (const auto& e : HE::Cs::EngineContentSync::instance().manifest().entries)
		result.push_back(HE::RemoteEngineAsset{ e.relativePath, e.uuid });
	return result;
}

void EditorApplication::startSftpProbe()
{
	if (m_sftpThread.joinable()) m_sftpThread.join();
	m_sftpChecked.store(false, std::memory_order_release);

	// Captured by value for the worker, same discipline as the content-refresh
	// async lambda above: never read contentManager()/m_globalState live from a
	// background thread, capture the strings/pointer it actually needs first.
	GlobalState* gs                = m_globalState;
	std::string  engineContentPath = contentManager().engineContentRoot();
	std::string  projectContentRoot = contentManager().contentRoot();

	m_sftpThread = std::thread([this, gs, engineContentPath, projectContentRoot]
	{
		HE::Cs::SftpProbeResult probe = HE::Cs::probeSftp();
		m_sftpProbe = probe;
		m_sftpChecked.store(true, std::memory_order_release);

		// Thema 194: the new HTTP content server is a second, independent way the remote
		// library can be "available" — probeSftp() only ever checks the SFTP side, so a build
		// configured ONLY with config.json's EngineContentServerUrl (no SFTP credentials) would
		// otherwise never even attempt a refresh. refreshManifestBlocking() itself already
		// prefers the content server when it is configured (EngineContentSync.cpp).
		const bool contentServerConfigured = HE::Cs::contentServerEndpoint().configured();

		// Manifest fetch + Engine-tree re-merge run on this same worker thread —
		// GlobalState's setters/refresh only touch their own mutex-guarded tree
		// and the filesystem, never ImGui, so this is safe off the main thread
		// (the existing m_contentRefreshFuture async path relies on the same fact).
		// Whether refreshManifestBlocking() itself succeeded, before the cache
		// fallback below can turn a failed refresh back into "have a manifest" —
		// the notes need this to tell "fetched fine" from "fell back to yesterday's
		// copy", which `haveManifest` alone can no longer say once it is set.
		const bool manifestRefreshed = (probe.ready() || contentServerConfigured) &&
		                    HE::Cs::EngineContentSync::instance().refreshManifestBlocking();
		bool haveManifest = manifestRefreshed;
		// No server this session — fall back to the catalogue the last successful
		// refresh wrote beside the downloads. Without it an offline editor shows
		// NO EngineContent at all: not the assets that are still on the server,
		// and not even the ones already downloaded, because a cached file only
		// ever reaches the Content Browser through this manifest merge (the tree
		// walk covers the shipped root and the project, never the cache).
		if (!haveManifest)
			haveManifest = HE::Cs::EngineContentSync::instance().loadCachedManifest();

		// ── Say so ────────────────────────────────────────────────────────────
		// Everything above degrades silently by design — that is what keeps an
		// offline editor usable. But "usable" is not "unchanged": the Engine tree
		// is a day old at best and empty at worst, and every EngineContent asset a
		// scene asks for will fail to materialise. Without a word here the user
		// meets that as a series of assets that simply do not appear, with nothing
		// naming the cause. The probe already knows the cause.
		//
		// Not configured is deliberately NOT reported: the endpoint is compiled in
		// (SftpCredentials.h), so an empty one means a build that was never meant
		// to reach the server, and nagging about it every start would train the
		// user to ignore the bell before it has ever carried anything real.
		// refreshManifestBlocking() always prefers the HTTP content server once it is
		// configured (EngineContentSync.cpp), so once contentServerConfigured is true that
		// is the transport that actually ran here, regardless of what the SFTP probe found.
		// Basing the note on `probe` in that case would either stay silent on an HTTP
		// failure next to a reachable SFTP endpoint, or blame SFTP ("accepted the login")
		// for a fault that is really on the HTTP server — lastManifestError() is the one
		// thing that reports what this refresh actually did, on whichever transport ran.
		const bool httpFailed      = contentServerConfigured && !manifestRefreshed;
		const bool sftpUnreachable = !contentServerConfigured && probe.configured && !probe.reachable;
		if (httpFailed || sftpUnreachable)
		{
			const std::string reason = httpFailed
				? HE::Cs::EngineContentSync::instance().lastManifestError() : probe.detail;
			HE::Ed::NoteSpec note;
			note.level = haveManifest ? HE::Ed::NoteLevel::Important : HE::Ed::NoteLevel::Critical;
			// HTTP failures besides an unreachable server also land here (e.g. a manifest
			// that failed to parse), so "unreachable" is only accurate for the SFTP case.
			note.title = httpFailed ? "EngineContent catalogue unavailable" : "EngineContent server unreachable";
			note.text  = httpFailed ? "The EngineContent catalogue could not be fetched."
			                        : "The EngineContent server could not be reached.";
			note.detail = (reason.empty()
					? std::string("The connection was refused or timed out.")
					: reason)
				+ (haveManifest
					? "  Working from the catalogue of the last successful connection: "
					  "assets already downloaded still work, anything else cannot be "
					  "fetched until the server is back."
					: "  No catalogue is available, so no EngineContent can be browsed "
					  "or downloaded this session.");
			note.key = "contentsync.server";
			// Runs on the main thread; the editor outlives the store that holds it.
			note.actions.push_back({ "Try again", [this] { refreshEngineContentManifest(); }, true });
			HE::Ed::notify(std::move(note));
		}
		else if (!contentServerConfigured && probe.configured && !haveManifest)
		{
			// Reached and authenticated, but the catalogue itself did not arrive —
			// a different fault (manifest missing, unreadable, or unparseable) and
			// one the user cannot fix by checking their network.
			const std::string why = HE::Cs::EngineContentSync::instance().lastManifestError();
			HE::Ed::NoteSpec note;
			note.level  = HE::Ed::NoteLevel::Critical;
			note.title  = "EngineContent catalogue unreadable";
			note.text   = "The EngineContent catalogue could not be read.";
			note.detail = std::string("The server accepted the login, but reading its manifest failed")
				+ (why.empty() ? std::string(".") : std::string(": ") + why + ".")
				+ "  There is no cached copy on this machine, so EngineContent will not "
				  "appear in the Content Browser until this works.";
			note.key = "contentsync.server";
			note.actions.push_back({ "Try again", [this] { refreshEngineContentManifest(); }, true });
			HE::Ed::notify(std::move(note));
		}

		if (haveManifest && gs && !engineContentPath.empty())
		{
			gs->setEngineRemoteAssets(engineManifestAsRemoteAssets());
			gs->refreshEngineFolder(engineContentPath, projectContentRoot);
			// ContentManager registration happens on the main thread — see
			// OnRender's consumption of this flag and registerRemoteAsset()'s
			// contract (this worker thread must never touch ContentManager).
			m_sftpManifestReady.store(true, std::memory_order_release);
		}
	});
}

// Re-reads manifest.json from the server and re-merges the Engine tree. Called
// after a Publish or "Rebuild Manifest from Server" run succeeds: both rewrite
// the server-side manifest, so without this the Editor would keep serving the
// catalogue it read at startup — showing assets the publish just removed, and
// hiding ones it just added, until the next restart.
void EditorApplication::refreshEngineContentManifest()
{
	if (m_sftpThread.joinable()) m_sftpThread.join();

	GlobalState* gs                 = m_globalState;
	std::string  engineContentPath  = contentManager().engineContentRoot();
	std::string  projectContentRoot = contentManager().contentRoot();

	m_sftpThread = std::thread([this, gs, engineContentPath, projectContentRoot]
	{
		if (!gs || engineContentPath.empty()) return;
		if (!HE::Cs::EngineContentSync::instance().refreshManifestBlocking())
		{
			// This one always follows an action the user just took (a publish, a
			// manifest rebuild), and its failure mode is the worst kind: the run
			// reported success, and the Content Browser now shows a catalogue that
			// no longer matches the server — assets the publish removed still
			// listed, ones it added still missing — with nothing on screen saying
			// so until the next restart quietly fixes it.
			HE::Ed::NoteSpec note;
			note.level  = HE::Ed::NoteLevel::Important;
			note.title  = "EngineContent catalogue out of date";
			note.text   = "The EngineContent catalogue could not be refreshed.";
			note.detail = "The change reached the server, but re-reading its manifest failed. "
			              "What the Content Browser shows under Engine is from before that "
			              "change until the connection recovers.";
			note.key = "contentsync.server";
			note.actions.push_back({ "Try again", [this] { refreshEngineContentManifest(); }, true });
			HE::Ed::notify(std::move(note));
			return;
		}

		// The "Try again" of an earlier failure worked, or the refresh simply did:
		// whatever that notification said is no longer true.
		HE::Ed::resolveNotification("contentsync.server");
		gs->setEngineRemoteAssets(engineManifestAsRemoteAssets());
		gs->refreshEngineFolder(engineContentPath, projectContentRoot);
		m_sftpManifestReady.store(true, std::memory_order_release);
	});
}
#endif

void EditorApplication::startRouterProbe()
{
	if (m_routerThread.joinable())
	{
		// Cancel first: a recheck must not wait out the previous probe's router
		// timeouts before it can even start.
		m_routerCancel.store(true, std::memory_order_release);
		m_routerThread.join();
	}
	m_routerCancel.store(false, std::memory_order_release);
	m_routerChecked.store(false, std::memory_order_release);
	m_routerThread = std::thread([this]
	{
		HE::Net::RouterProbe probe = HE::Net::probeRouter(&m_routerCancel);
		m_routerProbe = std::move(probe);
		m_routerChecked.store(true, std::memory_order_release);
	});
}

// Writes the identity to the user's global git config, then re-probes so the
// dialog closes itself on success rather than making the user press Recheck.
void EditorApplication::applyGitIdentity(std::string name, std::string email)
{
	if (m_gitIdentityApplying.load(std::memory_order_acquire)) return;
	if (m_gitIdentityThread.joinable()) m_gitIdentityThread.join();
	m_gitIdentityApplying.store(true, std::memory_order_release);

	m_gitIdentityThread = std::thread([this, name = std::move(name), email = std::move(email)]
	{
		auto config = [](const char* key, const std::string& value)
		{
			HE::Proc::Options o;
			o.exe       = HE::Sc::gitLaunchPath();
			o.args      = { "config", "--global", key, value };
			o.timeoutMs = 5000;
			// A probe must never stop to ask something it cannot display.
			o.env.emplace_back("GIT_TERMINAL_PROMPT", "0");
			return HE::Proc::run(o).ok();
		};
		const bool okName  = config("user.name",  name);
		const bool okEmail = config("user.email", email);
		if (!okName || !okEmail)
		{
			HE_LOG_WARN(SourceControl, "Could not write the git identity to the global config");
		}

		// Re-probe inline on this thread rather than calling startGitProbe(),
		// which would try to join the thread it is called from.
		HE::Sc::GitProbe probe = HE::Sc::probeGit();
		m_gitProbe = std::move(probe);
		m_gitChecked.store(true, std::memory_order_release);
		m_gitIdentityApplying.store(false, std::memory_order_release);
	});
}

// Install git through the route the last probe found (HE::Sc::runGitInstall), on a
// worker. Only ever started by the user ("Install Git"), and never quiet: every
// installer line lands in m_gitInstallLog, which the dialog shows live, and the
// start and the verdict go to the engine log. Afterwards the probe runs again —
// inline, like applyGitIdentity, since startGitProbe would join this thread — and
// when git runs, the frame thread asks GitService for a refresh, which runs the
// repository detection the project's open had to skip.
void EditorApplication::startGitInstall(bool lfs)
{
	if (m_gitInstallRunning.load(std::memory_order_acquire)) return;
	// The plan is part of the probe; without an answer there is nothing to run.
	if (!m_gitChecked.load(std::memory_order_acquire)) return;
	const HE::Sc::GitInstallPlan plan = m_gitProbe.install;

	if (m_gitInstallThread.joinable()) m_gitInstallThread.join();
	// A Recheck still in flight would write m_gitProbe at the same time as the
	// re-probe below. It is bounded by the probe's own timeouts.
	if (m_gitThread.joinable()) m_gitThread.join();
	{
		std::lock_guard<std::mutex> lk(m_gitInstallLogMutex);
		m_gitInstallLog.clear();
	}
	m_gitInstallFinished.store(false, std::memory_order_release);
	m_gitInstallOk.store(false, std::memory_order_release);
	m_gitInstallCancel.store(false, std::memory_order_release);
	m_gitInstallIsLfs.store(lfs, std::memory_order_release);
	m_gitInstallRunning.store(true, std::memory_order_release);
	m_gitInstallThread = std::thread([this, plan, lfs]
	{
		const auto onLine = [this](const std::string& line)
		{
			std::lock_guard<std::mutex> lk(m_gitInstallLogMutex);
			m_gitInstallLog += line;
			m_gitInstallLog += '\n';
		};
		const HE::Sc::GitInstallOutcome res =
			HE::Sc::runGitInstall(plan, onLine, &m_gitInstallCancel,
			                      lfs ? HE::Sc::GitInstallTarget::GitLfs
			                          : HE::Sc::GitInstallTarget::Git);

		m_gitChecked.store(false, std::memory_order_release);
		HE::Sc::GitProbe probe = HE::Sc::probeGit();
		m_gitProbe = std::move(probe);
		m_gitChecked.store(true, std::memory_order_release);

		m_gitInstallOk.store(lfs ? res.lfsRunnable : res.gitRunnable, std::memory_order_release);
		if (m_gitProbe.gitFound) m_gitReopenRepo.store(true, std::memory_order_release);
		m_gitInstallRunning.store(false, std::memory_order_release);
		m_gitInstallFinished.store(true, std::memory_order_release);
	});
}

// Kick off a best-effort auto-install of the missing toolchain pieces on a worker
// thread (see HcCodegen::installToolchain). Installer output streams into m_installLog
// (guarded by m_installLogMutex); the tool setup dialog shows it live and,
// on completion, re-runs the probe. No-op if an install is already running.
void EditorApplication::startToolchainInstall(bool needCmake, bool needCompiler)
{
	if (m_installRunning.load(std::memory_order_acquire))
		return;
	if (m_installThread.joinable()) m_installThread.join();
	{
		std::lock_guard<std::mutex> lk(m_installLogMutex);
		m_installLog.clear();
	}
	m_installCtl.reset();
	m_installFinished.store(false, std::memory_order_release);
	m_installAttempted.store(false, std::memory_order_release);
	m_installExit.store(0, std::memory_order_release);
	m_installRunning.store(true, std::memory_order_release);
	m_installThread = std::thread([this, needCmake, needCompiler]
	{
		const auto onLine = [this](const std::string& line)
		{
			std::lock_guard<std::mutex> lk(m_installLogMutex);
			m_installLog += line;
			m_installLog += '\n';
		};
		const HE::hccg::ToolchainInstall res =
			HE::hccg::installToolchain(needCmake, needCompiler, onLine, &m_installCtl);
		m_installAttempted.store(res.attempted, std::memory_order_release);
		m_installExit.store(res.exitCode, std::memory_order_release);
		m_installRunning.store(false, std::memory_order_release);
		m_installFinished.store(true, std::memory_order_release);
	});
}

// Logger sink: capture play-session warnings/errors for the post-PIE report.
// May run on ANY thread (streaming/export workers log too) — appendPlayLog locks.
static void hePlayLogSink(HE::LogLevel level, const char* message, void* user)
{
	if (level != HE::LogLevel::Warning && level != HE::LogLevel::Error &&
	    level != HE::LogLevel::Critical) return;
	static_cast<EditorApplication*>(user)->appendPlayLog(level, message);
}

void EditorApplication::appendPlayLog(HE::LogLevel level, const char* message)
{
	const std::string msg = message ? message : "";
	std::lock_guard<std::mutex> lk(m_playLogMutex);
	// Collapse a repeated error (e.g. a null-reference in a Tick that fires every
	// frame) into a single entry with a repeat count, so it doesn't drown the
	// report or hit the cap — the user still sees it happened, and how often.
	if (!m_playLog.empty() && m_playLog.back().level == level && m_playLog.back().message == msg)
	{
		++m_playLog.back().count;
		return;
	}
	if (m_playLog.size() >= 2000) return; // cap a runaway error loop of DISTINCT messages
	m_playLog.push_back({ level, msg, static_cast<float>(HE::impl::time::elapsed()), 1 });
}

#ifdef HE_IMGUI_ENABLED
// Defined (non-static) in the vendored SDL3 backend; declared here instead of in
// its header because the header doesn't know the SDL key types.
extern ImGuiKey ImGui_ImplSDL3_KeyEventToImGuiKey(SDL_Keycode keycode, SDL_Scancode scancode);

// ── Root-motion preview ──────────────────────────────────────────────────────
// Where the selected figure's current clip would take it, drawn as a line from
// where it stands.
//
// This is the editor half of the gate in SceneSystems::tickAnimation: outside a
// play session the tick gets a null RootMotionContext, so the motion is taken out
// of the pose and applied to nothing — an authored clip animates in place instead
// of walking the entity across the scene and INTO the save file. The line is what
// was missing next to that: without it, "the motion was extracted and parked" and
// "this clip carries no motion at all" look exactly the same on screen.
//
// Recomputed each frame rather than cached: it costs one clip sampling per
// segment for ONE selected entity, and a cache would have to notice the clip
// being re-authored in the tab next door — which is precisely when an artist is
// watching this line.
static void appendRootMotionPreview(HorizonWorld& world, ContentManager& cm,
                                    entt::entity e, DebugDrawBuffer& out)
{
	auto& reg = world.registry();
	const auto* rm   = reg.try_get<RootMotionComponent>(e);
	const auto* skel = reg.try_get<SkeletalMeshComponent>(e);
	const auto* tc   = reg.try_get<TransformComponent>(e);
	if (!rm || !skel || !tc) return;

	// Whichever of the three drivers poses this entity, and the clip it is on. A
	// blend shows the dominant half — the same half kNotifyDominanceAlpha lets
	// fire, so the preview and the events agree about which clip is in charge.
	HE::UUID clipId;
	if (const auto* a = reg.try_get<AnimatorComponent>(e))
		clipId = a->clipAssetId;
	else if (const auto* b = reg.try_get<AnimatorBlendComponent>(e))
		clipId = (b->blendAlpha >= HE::kNotifyDominanceAlpha) ? b->clipBId : b->clipAId;
	else if (const auto* sm = reg.try_get<AnimatorStateMachineComponent>(e))
	{
		for (const HE::AnimationState& s : sm->graph().states)
			if (s.name == sm->currentStateName) { clipId = s.clipId; break; }
	}
	if (clipId == HE::UUID{}) return;

	const SkeletalMeshAsset*  mesh = cm.getSkeletalMesh(skel->meshAssetId);
	const AnimationClipAsset* clip = cm.getAnimationClip(clipId);
	if (!mesh || !clip) return;

	std::vector<glm::vec3> path;
	AnimationPreview::rootMotionPath(*mesh, *clip, rm->options, 48, path);
	if (path.size() < 2) return;

	// The path is in the character's own frame at the start of the clip, so it is
	// rotated by where the entity faces and offset by where it stands.
	// worldPositionOf rather than tc->worldMatrix: nothing propagates transforms
	// inside tickWorld, so that matrix is a frame old for anything that moved.
	const glm::quat yaw = glm::angleAxis(glm::radians(tc->rotation.y), glm::vec3(0.0f, 1.0f, 0.0f));
	const glm::vec3 org = HE::worldPositionOf(world, e);

	// Amber, the same colour the root-motion rows carry in the Details panel, and
	// not the selection yellow it would otherwise be mistaken for.
	const glm::vec3 col(0.90f, 0.69f, 0.34f);
	glm::vec3 prev = org + yaw * path[0];
	for (size_t i = 1; i < path.size(); ++i)
	{
		const glm::vec3 p = org + yaw * path[i];
		out.line(prev, p, col);
		prev = p;
	}
	// A tick at the end, so a path that ends where it started is still visible as
	// a path that ran.
	out.line(prev - glm::vec3(0.0f, 0.15f, 0.0f), prev + glm::vec3(0.0f, 0.35f, 0.0f), col);
}

// ── Look-at target ───────────────────────────────────────────────────────────
// A cross where the selected figure is looking, and a line from its head to it.
//
// The same argument as the root-motion line above, one stage later: a target
// point is three numbers in the Details panel, and three numbers do not tell
// anybody whether the head can actually reach them. The line does — it is either
// pointing at the cross or it is stopped short by the yaw limit, and both of
// those are visible at a glance and neither is visible in the numbers.
static void appendLookAtPreview(HorizonWorld& world, ContentManager& cm,
                                entt::entity e, DebugDrawBuffer& out)
{
	auto& reg = world.registry();
	const auto* ik   = reg.try_get<IkComponent>(e);
	const auto* skel = reg.try_get<SkeletalMeshComponent>(e);
	if (!ik || !skel || !ik->lookAt.enabled || ik->lookAt.chain.empty()) return;

	glm::vec3 target = ik->lookAt.targetWorld;
	if (ik->lookAt.targetEntityId != HE::UUID{})
	{
		const Entity t = world.findByEntityId(ik->lookAt.targetEntityId);
		if (t == entt::null) return;
		// worldPositionOf, never TransformComponent::worldMatrix — the same rule
		// the solver itself follows, and for the same reason.
		target = HE::worldPositionOf(world, t);
	}

	// Teal rather than the amber the root-motion line uses: on a figure that has
	// both, two lines in one colour leaving the same body would read as one.
	const glm::vec3 col(0.35f, 0.80f, 0.78f);
	constexpr float r = 0.12f;
	out.line(target - glm::vec3(r, 0.0f, 0.0f), target + glm::vec3(r, 0.0f, 0.0f), col);
	out.line(target - glm::vec3(0.0f, r, 0.0f), target + glm::vec3(0.0f, r, 0.0f), col);
	out.line(target - glm::vec3(0.0f, 0.0f, r), target + glm::vec3(0.0f, 0.0f, r), col);

	// From the head, when there is a posed skeleton to find one in. The bone
	// matrices carry the inverse bind matrix, so the joint's own frame is
	// boneMatrix · bindMatrix — and the bind matrix is the inverse of what the
	// skeleton stores. Without a pose yet, the line starts at the entity instead
	// of not being drawn: the cross is the useful half anyway.
	glm::vec3 from = HE::worldPositionOf(world, e);
	const SkeletalMeshAsset* mesh = cm.getSkeletalMesh(skel->meshAssetId);
	if (mesh && !skel->boneMatrices.empty())
	{
		const int head = HE::findJointByName(*mesh, ik->lookAt.chain.back());
		if (head >= 0 && static_cast<size_t>(head) < skel->boneMatrices.size())
		{
			glm::mat4 ibm;
			std::memcpy(&ibm, mesh->skeleton[static_cast<size_t>(head)].inverseBindMatrix.data(),
			            sizeof(glm::mat4));
			const glm::mat4 jointModel = skel->boneMatrices[static_cast<size_t>(head)] * glm::inverse(ibm);
			from = glm::vec3(HE::worldMatrixOf(world, e) * glm::vec4(glm::vec3(jointModel[3]), 1.0f));
		}
	}
	out.line(from, target, col);
}

// HE-PATCH(stuck-keys) watchdog: once a second, compare ImGui's idea of the
// keyboard against SDL's. A key ImGui thinks is held while SDL says it is up
// means a key-up never reached ImGui (see the HE-PATCH in imgui_impl_sdl3.cpp's
// key handler — before that patch, key-ups whose windowID had no live viewport
// were silently dropped, leaving the key "held" forever; a stuck Enter then
// insta-picked the first entry of every node palette). Healing is a synthetic
// release, logged so any remaining loss route shows up in the log.
static void healStuckImGuiKeys(float dt)
{
	static float s_sinceCheck = 0.0f;
	s_sinceCheck += dt;
	if (s_sinceCheck < 1.0f) return;
	s_sinceCheck = 0.0f;
	// Unfocused, ImGui clears its own key state (AppFocusLost) and SDL's state
	// may legitimately lag behind the OS — nothing to compare.
	if (!SDL_GetKeyboardFocus()) return;

	int numKeys = 0;
	const bool* ks = SDL_GetKeyboardState(&numKeys);
	if (!ks) return;

	// Several scancodes can map onto one ImGuiKey, so collect the whole physical
	// state first. Only keys the mapping can produce are ever healed — that
	// keeps mouse/gamepad ImGuiKeys (never in this map) untouchable.
	bool coverable[ImGuiKey_NamedKey_COUNT] = {};
	bool physDown[ImGuiKey_NamedKey_COUNT]  = {};
	for (int sc = 0; sc < numKeys; ++sc)
	{
		const SDL_Keycode kc = SDL_GetKeyFromScancode((SDL_Scancode)sc, SDL_KMOD_NONE, true);
		const ImGuiKey k = ImGui_ImplSDL3_KeyEventToImGuiKey(kc, (SDL_Scancode)sc);
		if (k == ImGuiKey_None) continue;
		const int i = (int)k - (int)ImGuiKey_NamedKey_BEGIN;
		if (i < 0 || i >= ImGuiKey_NamedKey_COUNT) continue;
		coverable[i] = true;
		if (ks[sc]) physDown[i] = true;
	}
	for (int i = 0; i < ImGuiKey_NamedKey_COUNT; ++i)
	{
		const ImGuiKey k = (ImGuiKey)((int)ImGuiKey_NamedKey_BEGIN + i);
		if (!coverable[i] || physDown[i] || !ImGui::IsKeyDown(k)) continue;
		ImGui::GetIO().AddKeyEvent(k, false);
		HE_LOG_WARN(Editor, "Stuck key healed: ImGui held '%s' but SDL says it is up "
			"(a key-up event was lost)", ImGui::GetKeyName(k));
	}
}
#endif // HE_IMGUI_ENABLED

void EditorApplication::OnRender(float dt)
{
#ifdef HE_IMGUI_ENABLED
	if (m_imguiReady) healStuckImGuiKeys(dt);
#endif
	// Where the window is, for the next start (hidden runs never record one).
	if (!HE::hiddenWindowRequested())
	{
		if (SDL_Window* sw = window() ? window()->GetNativeWindow() : nullptr)
		{
			if (!m_windowPlacementSeeded)
			{
				m_windowPlacement.seed(loadSavedWindowPlacement(GlobalState::getInstance()));
				m_windowPlacementSeeded = true;
			}
			const SDL_WindowFlags f = SDL_GetWindowFlags(sw);
			HE::Ed::PlacementRect cur;
			SDL_GetWindowPosition(sw, &cur.x, &cur.y);
			SDL_GetWindowSize(sw, &cur.w, &cur.h);
			m_windowPlacement.observe((f & SDL_WINDOW_MAXIMIZED) != 0,
			                          (f & SDL_WINDOW_FULLSCREEN) != 0,
			                          (f & SDL_WINDOW_MINIMIZED) != 0, cur);
		}
	}
	// A script asked to quit. Honoured here, between frames, because the request
	// arrives from inside a running graph and stopping play destroys the runtime
	// that graph is executing in. setPlayMode already no-ops when not playing.
	if (m_playStopRequested)
	{
		m_playStopRequested = false;
		setPlayMode(false);
	}

	// ── Transport: pause and single step ─────────────────────────────────────
	// The pause gates the WORLD TICK and deliberately leaves time::setTimeScale
	// alone: the scale belongs to the game (a title with its own pause menu writes
	// it), and an editor button sharing that variable would fight it. A step lets
	// exactly one tick through; the request is consumed here, so the pause re-arms
	// without anyone having to press it again.
	// ── HorizonCode breakpoints ──────────────────────────────────────────────
	// The parked Continue / Step Node from the last frame's UI pass runs HERE,
	// where a Delay's continuation would: between frames, before the tick. A
	// step whose run reaches its end without another node to stop at is over,
	// and the world goes on until the next breakpoint — the way a text
	// debugger stepping out of the last line resumes.
	{
		auto& rt = m_gameInstance.runtime();
		if (m_hcResume == HcResume::Continue)   rt.debugContinue();
		else if (m_hcResume == HcResume::Step)  { rt.debugStep(); if (!rt.isSuspended()) m_isPaused = false; }
		m_hcResume = HcResume::None;
	}
	// A hit — during the last frame's tick, or in the resume just above —
	// freezes this frame (HcExecTrace::takeBreakHit; the listener runs from
	// inside execution, so the frame it hit in finished as it was). Only a play
	// session can be frozen; in an application project the stopped run waits
	// while the UI stays live, and Continue is the same button.
	HcExecTrace::refreshPaused();
	if (HcExecTrace::takeBreakHit() && m_isPlaying) { m_isPaused = true; m_stepFrame = false; }
	const bool stepping   = m_isPaused && m_stepFrame;
	m_stepFrame           = false;
	const bool simulating = m_isPlaying && (!m_isPaused || stepping);

	// ── Application projects have no play mode ───────────────────────────────
	// Their UI is not something you start, it is something that is running: the
	// viewport panel shows the app itself, and clicking a button in it has to do
	// what that button does (docs/he-apps-plan.md E2). So everything that makes
	// widgets LIVE — the tick, the pointer, the keyboard, the HorizonCode
	// runtime — is gated on this instead of on `simulating`.
	//
	// Deliberately not "simulating || app": for a game nothing changes at all,
	// and for an app there is no second state that could disagree with this one.
	const bool uiLive = simulating || (m_projectLoaded && m_projectManager.currentProject().appProject);
	// The live preview of an application plays no sound (the user's decision,
	// 25.11.2026): the preview runs without anyone asking for it, and every edit
	// rebuilds it, so a Play Sound in OnInit would play on every keystroke. Set
	// before the preview start and restart below, so OnInit is held too. The
	// packaged app and a game's Play session are untouched; auditions and the
	// weather beds go to the engine directly and are not script sounds.
	HE::impl::audio::setPlaybackHeld(uiLive && !m_isPlaying);

	// ── The multiplayer session, on `m_isPlaying` and NOT on `simulating` ────
	// Before everything that reads world state (plan §5.2), and deliberately
	// outside the pause: `simulating` is false while the editor is paused, and
	// a host that stops draining its socket because its author hit Pause is a
	// host whose players all time out. Pausing must freeze the SIMULATION, not
	// the connection — the peers keep their link and simply stop seeing new
	// snapshots, which is what a paused host should look like from outside.
	//
	// Inert and nearly free while no session is open, which is every ordinary
	// play session.
	if (m_isPlaying && m_editorWorld)
	{
		m_netSession.setWorld(m_editorWorld.get());
		m_netSession.update(dt);
	}

	// Start an application's UI once per project. The packaged runtime does this
	// in OnInit; here there is no "start", so the first frame that finds an app
	// project whose UI has not been started yet fires the GameInstance's OnInit —
	// which is what creates the root widget. Keyed by project path so opening a
	// different project starts that one instead of assuming one ever runs.
	// m_projectLoaded too: a switch whose load failed leaves the old project in
	// the ProjectManager after endProjectSession has stopped its preview.
	if (m_projectLoaded && m_editorWorld && m_projectManager.currentProject().appProject &&
	    m_appUiStartedFor != m_projectManager.currentProject().path)
	{
		m_appUiStartedFor = m_projectManager.currentProject().path;
		HE_LOG_INFO(Editor, "%s", "Application project: starting the live preview "
		                          "(GameInstance OnInit)");
		// The previous project's timers die here: the preview dispatches them
		// now (TimerSystem in the frame), and a timer.every started by project
		// A would otherwise fire into project B's GameInstance as a handle it
		// never issued. Same reason restartAppPreview cancels.
		HE::impl::timer::cancelAll();
		m_gameInstance.fireInit();
		m_appPreviewRestartPending = false;   // it just started; nothing to redo
		// Say what came of it. "Nothing is previewed" has three possible causes —
		// no graph, a graph that creates nothing, a widget that fails to load —
		// and this line tells them apart without a debugger.
		HE_LOG_INFO(Editor, "Application project: preview holds %zu widget(s) after OnInit "
		                    "(GameInstance graph: %zu node(s))",
		            m_editorWorld->widgets().count(), m_gameInstanceGraph.nodes.size());
	}
	// An edit landed since the last frame — rebuild the preview on it.
	if (m_appPreviewRestartPending)
	{
		m_appPreviewRestartPending = false;
		restartAppPreview(m_appPreviewKeepState);
		// Back to keeping it: everything except the toolbar button means "an
		// asset changed", and an asset change should not cost what was typed.
		m_appPreviewKeepState = true;
	}

	// Rumble gate, fed EVERY frame, edit mode included: the frame that halts at
	// a breakpoint or the pause button is the one that has to stop the pads, and
	// a graph preview in edit mode must never reach them. The game's own pause
	// (time.pause) stops them too but keeps accepting, for pause-menu clicks.
	HE::impl::input::setRumbleGate(simulating, HE::impl::time::isPaused());

	// During play-in-editor, feed the engine clock + input snapshot so time.*/input.*
	// nodes and scripts read fresh per-frame values (edit mode leaves them untouched).
	if (m_isPlaying)
	{
		// A frozen frame advances the game clock by NOTHING rather than skipping
		// the call: deltaTime() keeps its last value when nobody advances it, and
		// every consumer below reads exactly that — so a skip would tick the world
		// straight through the pause. It also freezes elapsed(), which would
		// otherwise jump the moment play resumes.
		HE::impl::time::advance(simulating ? dt : 0.0f);
		// Same ownership rule as the player host below: the Mouse Delta node
		// reads a movement (and the wheel) only while play mode holds the mouse.
		HE::impl::input::pushSdlSnapshot(
			m_playMouseCaptured ? input().mouse().dx : 0.0f,
			m_playMouseCaptured ? input().mouse().dy : 0.0f,
			m_playMouseCaptured ? glm::vec2(input().mouse().wheelX, input().mouse().wheel) : glm::vec2(0.0f));
		// A click that landed on an in-game widget belongs to the UI alone.
		// Swallowing it where the widgets are processed would not be enough —
		// scripts poll the buttons straight out of this snapshot — so they are
		// masked out of the snapshot itself, the one place every frontend reads
		// them from. Movement is deliberately left alone: only the buttons are
		// the UI's. This is LAST frame's verdict (processPointer runs further
		// down), which is what the packaged game does too, and the capture check
		// is what guarantees a player who is looking around and shooting is never
		// masked: while captured there is no pointer over any widget.
		//
		// UI-only routing is the stronger form of the same idea and takes
		// precedence: there gameplay is not being played at all, so the keys and
		// the pad go too, not just the buttons under the pointer.
		const auto inputMode = HE::impl::input::mode();
		if (inputMode == HE::impl::input::Mode::UIOnly)
		{
			HE::impl::input::setKeysDown({});
			HE::impl::input::setMouse(HE::impl::input::mousePosition(), glm::vec2(0.0f), 0u, glm::vec2(0.0f));
		}
		else if (!m_playMouseCaptured && m_editorWorld &&
		         m_editorWorld->widgets().pointerOverUI())
			HE::impl::input::setMouse(HE::impl::input::mousePosition(),
			                         HE::impl::input::mouseDelta(), 0u,
			                         HE::impl::input::scrollDelta());
		// Gamepad snapshot: unlike the mouse it is NOT gated on the capture —
		// a pad has no cursor to fight ImGui over, so while playing it always
		// belongs to the game. Pushed from Input's merged frame, filtered.
		// Under UI-only the pad is the menu's, so gameplay sees it as absent.
		if (inputMode == HE::impl::input::Mode::UIOnly)
		{
			HE::impl::input::setGamepad(false, nullptr, 0, nullptr, 0);
		}
		else
		{
			float axes[SDL_GAMEPAD_AXIS_COUNT];
			for (int a = 0; a < SDL_GAMEPAD_AXIS_COUNT; ++a)
				axes[a] = input().gamepadAxisFiltered(static_cast<SDL_GamepadAxis>(a));
			HE::impl::input::setGamepad(input().gamepad().connected,
			                           axes, SDL_GAMEPAD_AXIS_COUNT,
			                           input().gamepad().buttons, SDL_GAMEPAD_BUTTON_COUNT);
		}
		// Zone requests (additive load / unload / show / hide / move) run in PIE
		// against the editor world — leaving play mode restores the pre-play
		// snapshot, which drops zone entities again. Only the FULL level switch
		// and activate stay game-runtime-only (the play snapshot belongs to THIS
		// scene), consumed loudly so a graph author sees why nothing happened.
		using Kind = HE::impl::scene::RequestKind;
		for (const auto& r : HE::impl::scene::takeRequests())
		{
			// Physics travels in the Ctx, exactly as it does in the packaged
			// game: a zone request that reaches a row touching physics (and
			// setZonePosition is one) must find the running simulation, not a
			// null that turns it into a silent no-op. Null outside play mode is
			// the honest answer — nothing is simulating then.
			HE::impl::Ctx c = apiCtx(m_editorWorld.get(), m_physicsWorld.get(),
			                        &contentManager());
			if (r.kindOf() == Kind::Additive && m_editorWorld) // additive zone
			{
				const std::filesystem::path projRoot =
					std::filesystem::path(m_projectManager.currentProject().path).parent_path();
				const auto scenePath = projRoot / r.path;
				SceneSerializer ser;
				std::vector<entt::entity> created;
				std::error_code ec;
				if (!std::filesystem::exists(scenePath, ec) ||
				    !ser.loadAdditive(*m_editorWorld, scenePath, SerializeFormat::JSON, &created))
				{
					HE_LOG_WARN(Editor, "%s",
						("PIE: scene.loadAdditive failed — '" + r.path + "' not found in the project").c_str());
					continue;
				}
				HE::impl::scene::ZoneInfo info;
				info.path = r.path;
				info.entities.reserve(created.size());
				for (entt::entity e : created) info.entities.push_back((uint32_t)e);
				for (entt::entity e : created)
				{
					const auto* h = m_editorWorld->registry().try_get<HierarchyComponent>(e);
					if (h && h->parent == m_editorWorld->rootEntity()) { info.root = (uint32_t)e; break; }
				}
				if (info.root == 0 && !created.empty()) info.root = (uint32_t)created.front();
				HE::impl::scene::noteZoneLoaded(r.zone, std::move(info));
				if (r.pos != glm::vec3(0.0f)) HE::impl::scene::setZonePosition(c, r.zone, r.pos);
				if (r.hidden)                 HE::impl::scene::setZoneVisible(c, r.zone, false);
				// A streamed-in zone gets physics too, or the level it adds is
				// scenery: the player walks through its walls and falls through
				// its floor. Per created entity rather than a walk from the
				// zone root, because `created` already holds the whole load —
				// including entities that were never parented into it.
				//
				// AFTER setZonePosition, so the bodies are built where the zone
				// ended up rather than at the origin and then left behind.
				if (m_physicsWorld)
					for (entt::entity e : created)
						m_physicsWorld->addEntity(*m_editorWorld, (uint32_t)e);
				SceneSystems::preloadAssetRefs(*m_editorWorld, contentManager());
				HE_LOG_INFO(Editor, "%s",
					("PIE: zone " + std::to_string(r.zone) + " loaded ('" + r.path + "', "
					 + std::to_string(created.size()) + " entities"
					 + (r.hidden ? ", hidden" : "") + ")").c_str());
			}
			else if (r.kindOf() == Kind::UnloadZone && m_editorWorld) // unload zone
			{
				if (const auto* z = HE::impl::scene::zoneInfo(r.zone))
				{
					auto& reg = m_editorWorld->registry();
					// The bodies go back in a pass of their OWN, before anything
					// is destroyed — an unloaded zone whose colliders stayed
					// behind is a street of invisible walls. It has to be its own
					// pass because destroying a zone entity takes its subtree with
					// it, so by the time the loop below reaches a child's id that
					// child is already invalid and skipped. removeEntity needs no
					// valid handle and is a silent no-op on an unknown id, which
					// is what makes one unconditional sweep the simple answer.
					// Same shape as the packaged game's unload.
					if (m_physicsWorld)
						for (uint32_t id : z->entities) m_physicsWorld->removeEntity(id);
					for (uint32_t id : z->entities)
						if (reg.valid((entt::entity)id))
							ScriptApi::destroy(*m_editorWorld, id);
					HE::impl::scene::noteZoneUnloaded(r.zone);
				}
			}
			else if (r.kindOf() == Kind::ZoneVisible)  HE::impl::scene::setZoneVisible(c, r.zone, r.flag);
			else if (r.kindOf() == Kind::ZonePosition) HE::impl::scene::setZonePosition(c, r.zone, r.pos);
			else
				HE_LOG_WARN(Editor, "%s",
					("scene." + std::string(r.kindOf() == Kind::Switch ? "load" : "activate")
					 + (r.path.empty() ? "" : " ('" + r.path + "')")
					 + " runs in the packaged game — play-in-editor keeps the current scene.").c_str());
		}
	}

	// Play-mode gameplay runs on the SCALED clock (time.setTimeScale), exactly
	// as the packaged game does — that is the whole point of a preview. OUTSIDE
	// play mode this is the raw frame time: the viewport keeps previewing
	// authored animation at author speed, and the scale is play-session state
	// that setPlayMode resets anyway.
	//
	// Two things deliberately keep the raw dt even while playing: the widget
	// tick (a pause menu frozen at scale 0 could never unpause itself) and the
	// timed debug primitives (which would otherwise never expire).
	//
	// The editor's own pause arrives through the same number — advance() above
	// fed it a zero — so everything driven by gameDt (physics accumulator, the
	// camera rig, particles, weather, animation, the day-night cycle) freezes
	// without a second gate. What needs the explicit `simulating` below is only
	// what runs per frame regardless of dt: script callbacks and the hosts.
	const float gameDt = m_isPlaying ? HE::impl::time::deltaTime() : dt;

	// What last frame's edit did to a placed prefab, before anything else
	// reads the override list this frame (the Details panel lists it).
	recordPrefabEdits();

	// ── Window title ─────────────────────────────────────────────────────
	{
		const std::string& projName = m_projectManager.currentProject().name;
		const bool dirty = sceneHasUnsavedChanges();
		// Only rebuild the title (string concats + filesystem path-stem parse + the
		// SDL_SetWindowTitle syscall) when an input actually changed — this whole block
		// ran every editor frame otherwise.
		static std::string s_lastProj, s_lastScene;
		static int         s_lastDirty = -1;
		if (projName != s_lastProj || m_currentScenePath != s_lastScene ||
		    static_cast<int>(dirty) != s_lastDirty)
		{
			s_lastProj  = projName;
			s_lastScene = m_currentScenePath;
			s_lastDirty = static_cast<int>(dirty);

			std::string title = projName.empty()
				? "Horizon Engine"
				: "Horizon Engine — " + projName;
			const std::string sceneName = m_currentScenePath.empty()
				? "Untitled"
				: std::filesystem::path(m_currentScenePath).stem().string();
			title += " — " + sceneName + (dirty ? " *" : "");
			window()->SetTitle(title);
		}
	}
	// The importers read the preference through a process default (they have no
	// AppContext), so it is handed over every frame: live, no restart.
	Importer::setAutoLodOnImport(m_editorConfig.AutoLodOnImport);
	// ── Automatic asynchronous content refresh ────────────────────────────────
	if (m_projectLoaded && m_editorConfig.ContentBrowserRefreshRate > 0)
	{
		m_contentRefreshTimer += dt;
		if (m_contentRefreshTimer >= static_cast<float>(m_editorConfig.ContentBrowserRefreshRate))
		{
			m_contentRefreshTimer = 0.0f;
			// Nur starten wenn kein Refresh bereits läuft
			if (!m_contentRefreshFuture.valid() ||
				m_contentRefreshFuture.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
			{
				GlobalState* gs = m_globalState;
				std::string engineContentPath = contentManager().engineContentRoot();
				std::string projectContentRoot = contentManager().contentRoot();
				// Folder trees only. ContentManager's UUID → path registry has to be
				// re-indexed too when this poll picks up assets that arrived outside
				// the editor, but scanContentDirectory() mutates ContentManager's maps
				// and is main-thread only — calling it from here would race every
				// loadAsset on the main thread. The refreshes below bump the folder
				// version counters, and EditorUI's counter watch does the rescan on
				// the main thread next frame; see the comment there.
				m_contentRefreshFuture = std::async(std::launch::async, [gs, engineContentPath, projectContentRoot]()
				{
					gs->refreshContentFolder();
					gs->refreshSourceFolder();
					if (!engineContentPath.empty()) gs->refreshEngineFolder(engineContentPath, projectContentRoot);
				});
			}
		}
	}

	// ── Async asset streaming: drain arrivals from loadAssetAsync ────────────
	// The Editor otherwise has no per-frame drain (GameApplication::OnRender has
	// its own, kStreamRegistrationsPerFrame) — this is the Editor's equivalent, a
	// small budget since the Editor rarely streams the size of batch a packaged
	// game's level load does. Needed for EngineContent SFTP materialization
	// (registerRemoteAsset, HE_ContentSync) to actually complete once queued —
	// without this, a passively-triggered download would finish and then sit in
	// the sink forever, never registered.
	// Budgeted by time as well as count, like the game (Thema 153): four large
	// meshes cost a frame as much as four materials did before. Materials that
	// arrive are warmed here, so their first draw does not cross-compile.
	{
		constexpr size_t kEditorStreamBatch    = 16;
		constexpr double kEditorStreamBudgetMs = 2.0;
		const std::vector<HE::UUID> arrived =
			contentManager().pollAsyncResults(kEditorStreamBatch, kEditorStreamBudgetMs);
		if (!arrived.empty() && renderer()) renderer()->WarmupMaterials(arrived);
	}

#ifdef HE_HAVE_LIBSSH2
	// Apply a freshly fetched EngineContent manifest to ContentManager — see
	// startSftpProbe(), which fetches the manifest off-thread but must not touch
	// ContentManager itself (registerRemoteAsset is main-thread only, like every
	// other ContentManager mutator).
	if (m_sftpManifestReady.exchange(false, std::memory_order_acq_rel))
	{
		for (const auto& e : HE::Cs::EngineContentSync::instance().manifest().entries)
		{
			// Raw/loose manifest entries (no .hasset → no UUID, see
			// EngineContentManifestEntry) have nothing to register here: every
			// one of them would collide on the same HE::UUID{} key in
			// m_remoteAssets, silently shadowing each other. They are still
			// fully downloadable — just via the path-driven Content Browser
			// route (mergeManifestInto's remote-only File nodes), never via a
			// UUID-keyed scene reference, which is the only thing this map serves.
			if (e.uuid == HE::UUID{}) continue;

			const HE::UUID    uuid = e.uuid;
			// TWO different spellings of the same file, and mixing them up breaks
			// the load silently:
			//   • remotePath — SFTP-relative ("Materials/Foo.hasset"). What the
			//     manifest stores and what the server wants.
			//   • enginePath — content-relative ("Engine/Materials/Foo.hasset").
			//     What ContentManager keys its disk registry by, and the ONLY form
			//     resolveAbsolutePath() will resolve against the EngineContent
			//     roots (including the download cache — see the kEnginePrefix
			//     branch there). Registering the unprefixed form made the load that
			//     runs right after a SUCCESSFUL download look for the file under
			//     "<project>/Content/Materials/Foo.hasset", fail, and leave the bad
			//     key in m_diskRegistry for the rest of the session.
			const std::string remotePath = e.relativePath;
			const std::string enginePath = std::string("Engine/") + remotePath;
			contentManager().registerRemoteAsset(uuid, enginePath,
				[remotePath, enginePath, uuid](std::function<void(bool)> done)
				{
					HE::Cs::EngineContentSync::instance().enqueueDownload(
						remotePath, uuid, HE::Cs::DownloadTrigger::Passive,
						[done](bool success)
						{
							// The PASSIVE route's failure is reported by the sync's failure
							// listener (onContentSyncFailure), as one notification with a
							// count however many files a scene pulled in.
							done(success);
						});
				});
		}
	}

	// A Publish / "Rebuild Manifest from Server" run just rewrote the server's
	// manifest.json — re-read it, or the Content Browser keeps showing the
	// catalogue from startup (assets the publish removed stay listed, ones it
	// added never appear) until the Editor is restarted.
	if (EngineContentPublishDialog::takeRunSucceeded())
		refreshEngineContentManifest();
#endif

	// ── Hot-reload: poll disk assets every ~1.5 s ────────────────────────────
	if (m_projectLoaded && renderer())
	{
		m_hotReloadTimer += dt;
		if (m_hotReloadTimer >= 1.5f)
		{
			m_hotReloadTimer = 0.0f;
			auto changed = contentManager().pollHotReload();
			// A peer's file was re-read the moment it arrived (applyAssetBytes);
			// what follows is the part of a reload it still needs.
			changed.insert(changed.end(), m_reloadedByPeer.begin(), m_reloadedByPeer.end());
			m_reloadedByPeer.clear();
			// One recompile per MODULE, not per entity running it: a script on
			// twenty entities is one module, and reloading it twenty times only
			// costs twenty compiles of the same source.
			std::unordered_set<std::string> reloadedModules;
			// One prefab sync per poll, however many prefab files changed —
			// the pass walks every placement anyway. A reload that arrived
			// during play is caught up on the first poll after it.
			bool prefabChanged = m_prefabReloadSyncPending;
			for (const HE::UUID& id : changed)
			{
				switch (contentManager().assetType(id))
				{
				case HE::AssetType::Prefab:
					prefabChanged = true;
					break;
				case HE::AssetType::StaticMesh:
				case HE::AssetType::SkeletalMesh:
					renderer()->InvalidateMesh(id);
					break;
				case HE::AssetType::Material:
					renderer()->InvalidateMaterial(id);
					// An instance carries a derived copy of its parent's shader and
					// parameter block. The Material Editor re-derives them on every
					// edit it makes; a master that changed on disk (a collaborator's
					// edit, a pull) has to do the same, or its instances keep
					// rendering the old graph.
					if (const MaterialAsset* m = contentManager().getMaterial(id))
						if (m->parentMaterialPath.empty())
							contentManager().syncMaterialInstancesOf(m->path);
					break;
				case HE::AssetType::MaterialFunction:
					// The Material Editor caches function graphs for codegen and for
					// the pins of FunctionCall nodes; only its own save cleared them.
					if (const MaterialFunctionAsset* fn = contentManager().getMaterialFunction(id))
						MaterialEditorPanel::forgetFunctionGraph(fn->path);
					break;
				case HE::AssetType::Texture:
					// Texture GPU caches are keyed by material UUID, not texture UUID.
					// Flush all material caches so re-uploads pick up the new texel data.
					for (const HE::UUID& matId : contentManager().enumerateIds(HE::AssetType::Material))
						renderer()->InvalidateMaterial(matId);
					break;
				case HE::AssetType::Script:
				{
					// Only a LIVE session has anything to patch — outside play mode
					// the reload above already put the new source in the
					// ContentManager, and the next play start compiles from there.
					// Not gated on the transport pause: fixing the code that misfires
					// and then stepping into it is exactly what a pause is for.
					if (!m_isPlaying || !m_scriptContext || !m_editorWorld) break;
					const ScriptAsset* script = contentManager().getScript(id);
					if (!script || script->sourceCode.empty()) break;
					// The module is loaded under the COMPONENT's moduleName, not
					// under the asset's name: the two are separate fields and the
					// user types the first one by hand. Reloading under the asset
					// name would compile a module no instance is bound to, and
					// report success while nothing in the scene changed.
					for (auto [entity, sc] : m_editorWorld->registry().view<ScriptComponent>().each())
					{
						if (sc.scriptAssetId != id || sc.moduleName.empty()) continue;
						if (!reloadedModules.insert(sc.moduleName).second) continue;
						// A module that never loaded (script disabled, or it failed
						// to compile at play start) is not an error worth a
						// notification every 1.5 s — hotReloadScript logs one.
						if (!m_scriptContext->isScriptLoaded(sc.moduleName, script->language)) continue;
						m_scriptContext->hotReloadScript(sc.moduleName, script->sourceCode,
						                                 script->language);
					}
					break;
				}
				default:
					break;
				}
			}
			if (prefabChanged) syncPrefabInstancesAfterReload();
			// A recovery restore rewrote these files; the poll above has put the
			// new bytes into the ContentManager, so a tab re-reading now gets them.
			for (const std::string& path : m_reloadTabsAfterPoll)
				EditorUI::reloadAssetTabFromDisk(path);
			m_reloadTabsAfterPoll.clear();
		}
	}

	// Which graphics values the renderer gets this frame: the project's or the
	// user's own. Before anything below reads them.
	syncGraphicsSource();

	// Push post-process (engine prefs) + the scene's environment (World entity).
	if (renderer())
	{
		renderer()->SetBloomSettings(IRenderer::BloomSettings{
			m_editorConfig.BloomEnabled,
			m_editorConfig.BloomThreshold,
			m_editorConfig.BloomIntensity});
		renderer()->SetSSAOSettings(IRenderer::SSAOSettings{
			m_editorConfig.SSAOEnabled,
			m_editorConfig.SSAORadius,
			m_editorConfig.SSAOIntensity,
			m_editorConfig.SSAOMethod});
		renderer()->SetDepthOfFieldSettings(IRenderer::DepthOfFieldSettings{
			m_editorConfig.DoFEnabled,
			m_editorConfig.DoFFocusDistance,
			m_editorConfig.DoFFocusRange,
			m_editorConfig.DoFAperture});
		renderer()->SetMotionBlurSettings(IRenderer::MotionBlurSettings{
			m_editorConfig.MotionBlurEnabled,
			m_editorConfig.MotionBlurIntensity,
			m_editorConfig.MotionBlurMax});
		// Directional shadows come from the PROJECT (Project Settings ▸ Shadows),
		// not from the editor's preferences: the cascades a scene is lit with
		// are part of the scene's look and must not differ between machines.
		// Every frame, like the rest, so an edit on that page lands in the
		// viewport as it is made; no project = the renderer's own defaults,
		// which are the historical constants.
		renderer()->SetShadowSettings(projectShadowSettings());
		{
			// Anti-aliasing. Same env-override treatment as GI/SSR below and for the
			// same reason: this push runs every frame, so an override applied once
			// would be back to the config value on the next one.
			IRenderer::AntiAliasingSettings aa;
			aa.method            = m_editorConfig.AntiAliasing;
			aa.sharpness         = m_editorConfig.AASharpness;
			aa.renderScale       = m_editorConfig.RenderScale;
			aa.specularAA        = m_editorConfig.SpecularAA;
			aa.specularAAStrength = m_editorConfig.SpecularAAStrength;
			static const char* s_aaOv    = std::getenv("HE_DUMP_AA");
			static const char* s_aaScOv  = std::getenv("HE_DUMP_RENDERSCALE");
			static const char* s_aaSpecOv = std::getenv("HE_DUMP_SPECAA");
			if (s_aaOv     && *s_aaOv)     aa.method      = std::atoi(s_aaOv);
			if (s_aaScOv   && *s_aaScOv)   aa.renderScale = static_cast<float>(std::atof(s_aaScOv));
			if (s_aaSpecOv && *s_aaSpecOv)
			{
				const float s = static_cast<float>(std::atof(s_aaSpecOv));
				aa.specularAA         = s > 0.0f;
				if (s > 0.0f) aa.specularAAStrength = s;   // doubles as the strength
			}
			renderer()->SetAntiAliasingSettings(aa);
			// Texture / material levels of the quality presets, from the same
			// config the project's block was copied into (syncGraphicsSource).
			renderer()->SetQualitySettings(IRenderer::QualitySettings{
				m_editorConfig.TextureQuality, m_editorConfig.MaterialQuality });
		}
		{
			IRenderer::GISettings gi{
				m_editorConfig.GlobalIlluminationEnabled,
				m_editorConfig.GIIndirectIntensity,
				m_editorConfig.GILightRadius};
			gi.shadowRays = IRenderer::GISettings::shadowRaysForQuality(m_editorConfig.GIShadowQuality);
			renderer()->SetGISettings(gi);
		}
		{
			IRenderer::SSRSettings ssr;
			ssr.enabled      = m_editorConfig.SSREnabled;
			ssr.intensity    = m_editorConfig.SSRIntensity;
			ssr.maxRoughness = m_editorConfig.SSRMaxRoughness;
			ssr.quality      = m_editorConfig.SSRQuality;
			renderer()->SetSSRSettings(ssr);
		}
		renderer()->SetOcclusionCullingSettings(
			IRenderer::OcclusionCullingSettings{ m_editorConfig.OcclusionCulling });
		{
			IRenderer::GIReflectionSettings gr;
			gr.enabled      = m_editorConfig.GIReflectionsEnabled;
			gr.intensity    = m_editorConfig.GIReflIntensity;
			gr.maxRoughness = m_editorConfig.GIReflMaxRoughness;
			gr.blur         = m_editorConfig.GIReflBlur;
			gr.quality      = m_editorConfig.GIReflQuality;
			gr.bounces      = m_editorConfig.GIReflBounces;
			// The HE_DUMP_GIREFL* overrides have to be applied AFTER the config
			// read and on every frame, not once: this push runs each frame, so an
			// override written before it would be back to the config value on the
			// next one. That is what makes them usable in an interactive session —
			// the headless capture takes a different route entirely (OnInit →
			// dumpFrameHeadless → r->Render(), which OnRender never sees).
			// getenv is cached in statics; this is a per-frame path and the
			// environment does not change under us.
			static const char* s_grEnOv   = std::getenv("HE_DUMP_GIREFL");
			static const char* s_grBlurOv = std::getenv("HE_DUMP_GIREFLBLUR");
			static const char* s_grQualOv = std::getenv("HE_DUMP_GIREFLQUALITY");
			static const char* s_grBncOv  = std::getenv("HE_DUMP_GIREFLBOUNCES");
			if (s_grEnOv   && *s_grEnOv)   gr.enabled = std::atof(s_grEnOv) > 0.5;
			if (s_grBlurOv && *s_grBlurOv) gr.blur    = std::atof(s_grBlurOv) > 0.5;
			if (s_grQualOv && *s_grQualOv) gr.quality = std::atoi(s_grQualOv);
			if (s_grBncOv  && *s_grBncOv)  gr.bounces = std::atoi(s_grBncOv);
			gr.enabled = gr.enabled && renderer()->GetCapabilities().supportsGIReflections;
			renderer()->SetGIReflectionSettings(gr);
		}
		// Render path (Forward | Deferred) — gated on the backend capability so an
		// unsupported backend simply stays forward. HE_DUMP_RENDERPATH must win
		// HERE too (not only in the one-shot dump block): this push runs every
		// frame and would otherwise flip a headless capture back to the persisted
		// config value between the dump setup and the captured frame.
		{
			int rpath = m_editorConfig.RenderPath;
			static const char* s_rpOv = std::getenv("HE_DUMP_RENDERPATH");
			if (s_rpOv && *s_rpOv)
				rpath = (std::string(s_rpOv) == "1" || std::string(s_rpOv) == "deferred") ? 1 : 0;
			renderer()->SetRenderPath(
				(rpath == 1 && renderer()->GetCapabilities().supportsDeferredRendering)
					? HE::RenderPath::Deferred : HE::RenderPath::Forward);
		}
		// ── An author's edit during play reaches the body ────────────────────
		// The gizmo, the Details fields and undo all write TransformComponent
		// directly, and the next step writes Jolt's own pose straight back over
		// it — so nudging a crate in PIE snapped back a frame later and read as
		// "the editor is broken". The SHAPE had the same hole and no visible
		// symptom at all: switching Shape to Convex Hull, dragging Half Extents,
		// adding a Rigid Body to something that had none, or scaling the entity
		// changed the component and nothing else, because the Jolt shape is built
		// once at play start and never consulted again. "I switch to Convex Hull
		// in play and nothing happens" was literally true.
		//
		// Allowed rather than forbidden, and deliberately so: pause, edit, resume
		// is how a moment gets tuned, and the gizmo is drawn by the shared
		// viewport whatever the play state — this file could not switch it off if
		// it wanted to. So the honest job is to make the edit REAL. A move is a
		// TELEPORT (setPosition/setTransform); a change to what the shape is
		// BUILT from is a rebuild (addEntity, documented as an idempotent replace
		// and used exactly that way by the terrain rebuild below).
		//
		// ── Why this block sits HERE, above the world tick ───────────────────
		// It compares against the pose the gameplay half of the PREVIOUS frame
		// left behind (cached right after the animation tick — see the block at
		// the end of the frame). For that comparison to mean "a person did this",
		// only the UI phase may run between the cache and the compare.
		//
		// It used to sit below SceneSystems::tickWorld, and that was wrong:
		// tickWorld runs NavigationSystem, which writes tc.position for every
		// moving nav agent. A selected agent was therefore read as an author move
		// EVERY frame and teleported — RefreshContacts and all — onto the spot
		// its own path had just moved it to. Above the tick, every world-tick
		// write of the frame is inside the cache and none of them can be mistaken
		// for a person. The selected entity only, because it is the only one the
		// editor's own tools can reach.
		//
		// What PhysicsWorld BUILDS the representation from — nothing else. A
		// change in any of these means the existing Jolt shape no longer
		// describes the entity; a change in anything else (a material, a light, a
		// script variable) must not cost a rebuild.
		struct PlayPhysicsInputs
		{
			bool          hasBody      = false;
			bool          hasCollider  = false;
			bool          hasCharacter = false;
			// RigidBodyComponent
			RigidBodyType bodyType     = RigidBodyType::Static;
			float         mass         = 0.0f;
			float         friction     = 0.0f;
			float         restitution  = 0.0f;
			bool          is2D         = false;
			// The collision channel is baked into the body's ObjectLayer at
			// creation, so changing it is a rebuild — without it here, picking a
			// layer in the Details panel during play would do nothing until the
			// scene was reloaded.
			uint8_t       bodyLayer    = 0;
			// ColliderComponent
			ColliderShape shape        = ColliderShape::Box;
			glm::vec3     halfExtents{};
			float         radius       = 0.0f;
			float         height       = 0.0f;
			bool          isTrigger    = false;
			// CharacterControllerComponent — only the three the CharacterVirtual
			// is CONSTRUCTED with, plus its mass. gravity is deliberately absent:
			// step() reads it fresh every frame, so changing it already works and
			// rebuilding for it would throw the player's velocity away for free.
			float         slopeLimit   = 0.0f;
			float         stepHeight   = 0.0f;
			float         skinWidth    = 0.0f;
			float         charMass     = 0.0f;
			// Same reason as bodyLayer: PhysicsWorld remembers the character's
			// layer at build time, so a change only lands through a rebuild.
			uint8_t       charLayer    = 0;
			// TransformComponent: baked into the mesh/hull triangles, and into
			// the primitive shapes' extents.
			glm::vec3     scale{ 1.0f };
			// Mesh/ConvexHull only, and looked up exactly the way PhysicsWorld's
			// colliderSourceMesh does — LOD0 wins over MeshComponent. Reading
			// MeshComponent's id directly would rebuild the collider every time
			// LODSystem swapped a level, i.e. whenever the camera moved.
			HE::UUID      colliderMesh{};

			bool operator==(const PlayPhysicsInputs&) const = default;
		};
		struct PlayPoseWatch
		{
			uint32_t          entity   = 0u;
			bool              valid    = false;
			glm::vec3         position{};
			glm::vec3         rotation{};
			PlayPhysicsInputs build{};
		};
		static PlayPoseWatch s_playPose;

		// Read those inputs off an entity as they stand right now. Shared by the
		// compare here and the cache at the end of the frame, so the two can
		// never drift into asking different questions.
		const auto samplePhysicsInputs = [](entt::registry& reg, Entity e) {
			PlayPhysicsInputs in;
			if (const auto* t = reg.try_get<TransformComponent>(e))
				in.scale = t->scale;
			if (const auto* rb = reg.try_get<RigidBodyComponent>(e))
			{
				in.hasBody     = true;
				in.bodyType    = rb->type;
				in.mass        = rb->mass;
				in.friction    = rb->friction;
				in.restitution = rb->restitution;
				in.is2D        = rb->is2D;
				in.bodyLayer   = rb->collisionLayer;
			}
			if (const auto* c = reg.try_get<ColliderComponent>(e))
			{
				in.hasCollider  = true;
				in.shape        = c->shape;
				in.halfExtents  = c->halfExtents;
				in.radius       = c->radius;
				in.height       = c->height;
				in.isTrigger    = c->isTrigger;
				if (c->shape == ColliderShape::Mesh || c->shape == ColliderShape::ConvexHull)
				{
					if (const auto* mc = reg.try_get<MeshComponent>(e))
						in.colliderMesh = mc->meshAssetId;
					if (const auto* lod = reg.try_get<LODComponent>(e);
					    lod && !lod->levels.empty())
						in.colliderMesh = lod->levels.front().meshId;
				}
			}
			if (const auto* cc = reg.try_get<CharacterControllerComponent>(e))
			{
				in.hasCharacter = true;
				in.slopeLimit   = cc->slopeLimit;
				in.stepHeight   = cc->stepHeight;
				in.skinWidth    = cc->skinWidth;
				in.charMass     = cc->mass;
				in.charLayer    = cc->collisionLayer;
			}
			return in;
		};

		Entity selected = m_selection.primary();
		if (m_isPlaying && m_physicsWorld && m_editorWorld && s_playPose.valid &&
		    selected != entt::null &&
		    static_cast<uint32_t>(selected) == s_playPose.entity &&
		    m_editorWorld->registry().valid(selected))
		{
			auto&          reg = m_editorWorld->registry();
			const uint32_t id  = static_cast<uint32_t>(selected);
			const auto*    tc  = reg.try_get<TransformComponent>(selected);
			const PlayPhysicsInputs now = samplePhysicsInputs(reg, selected);
			if (!(now == s_playPose.build))
			{
				// A rebuild covers the move as well — addEntity builds from the
				// transform as it stands, which already includes anything the
				// gizmo did in the same UI phase. So this branch is exclusive
				// with the teleport below rather than sitting before it.
				//
				// It costs the body's velocity, and that is the right trade: the
				// author changed what the thing IS, and there is no meaningful
				// way to carry momentum across a new shape. Removing the last
				// physics component lands here too — addEntity tears the old
				// representation down first and then finds nothing to build,
				// which is exactly "this entity no longer has physics".
				const bool built = m_physicsWorld->addEntity(*m_editorWorld, id);
				// Throttled, not per event: dragging Radius changes the inputs on
				// every frame of the drag, and one line per frame would bury the
				// log the author is reading. The rebuild itself still happens
				// every frame, which is what makes the drag feel live — and only
				// the primitive shapes have draggable rows, so no drag can put a
				// triangle-mesh rebuild in the frame loop.
				HE_LOG_THROTTLE(Editor, Info, 2.0,
					"PIE: rebuilt entity %u's physics after a component edit — %s", id,
					built ? "the simulation now sees the new shape"
					      : "it no longer has a shape to build");
			}
			else if (tc && m_physicsWorld->hasPhysics(id))
			{
				const auto differs = [](const glm::vec3& a, const glm::vec3& b, float eps) {
					return std::fabs(a.x - b.x) > eps || std::fabs(a.y - b.y) > eps ||
					       std::fabs(a.z - b.z) > eps;
				};
				// A character's facing belongs to the TRANSFORM, not to Jolt — the
				// camera rig rewrites it every frame — so comparing rotation there
				// would report an author move on every mouse movement. Position is
				// the whole question for a character; for everything else a rotate
				// drag counts too.
				const bool isCharacter =
					reg.all_of<CharacterControllerComponent>(selected);
				// The COMPARISON above and below stays local-against-local:
				// s_playPose caches tc->position/rotation verbatim, so both
				// sides of it are in the same space and "did the author move
				// this?" is answered without any conversion at all.
				const bool moved  = differs(tc->position, s_playPose.position, 1e-4f);
				const bool turned = !isCharacter &&
				                    differs(tc->rotation, s_playPose.rotation, 1e-2f);

				// The HANDOVER is where the spaces part. Every pose PhysicsWorld
				// takes is a WORLD pose (see its header); tc holds the LOCAL one.
				// Passing tc->position straight over put a parented body at the
				// child's offset from its parent instead of where its mesh is
				// drawn — invisible on a top-level crate, wrong on a prefab's
				// children and on the contents of an additively loaded zone.
				//
				// Composed from the parent chain rather than read out of
				// tc->worldMatrix, which is only as fresh as the last
				// propagateTransforms and is the identity for anything spawned
				// this frame.
				//
				// For an entity under the world root worldMatrixOf IS
				// localMatrix, and the translation column of T*R*S is
				// tc->position bit for bit — so the unparented case, which is
				// every case that worked before, comes out unchanged.
				const glm::mat4 worldXf =
					HE::worldMatrixOf(*m_editorWorld, selected);
				const glm::vec3 worldPos = glm::vec3(worldXf[3]);
				// Velocity is kept on purpose in both branches: dragging a
				// falling crate aside should not stop it falling.
				if (turned)
				{
					// The rotation half cannot take that shortcut: quat_cast of
					// a basis and glm::quat(radians(euler)) agree to float noise,
					// not bit for bit, so running the unparented case through the
					// matrix would hand Jolt a different (if equivalent)
					// quaternion than before. Only a real parent goes that way.
					const auto* h = reg.try_get<HierarchyComponent>(selected);
					const bool  parented = h && h->parent != entt::null &&
					                       h->parent != m_editorWorld->rootEntity();
					glm::quat worldRot = glm::quat(glm::radians(tc->rotation));
					if (parented)
					{
						// Strip the chain's scale before quat_cast, which reads a
						// scaled basis as a rotation that is not there. Same three
						// steps as PhysicsWorld's own decomposeWorld, determinant
						// flip included: a MIRRORED parent still leaves three
						// positive column lengths and a left-handed basis, which
						// no length test can see. A zero scale is a real input
						// (the inspector lets one be typed), hence the clamp —
						// dividing by it would put a NaN in the body.
						glm::vec3 axis[3] = { glm::vec3(worldXf[0]),
						                      glm::vec3(worldXf[1]),
						                      glm::vec3(worldXf[2]) };
						for (int i = 0; i < 3; ++i)
							axis[i] /= std::max(glm::length(axis[i]), 1.0e-6f);
						if (glm::determinant(glm::mat3(worldXf)) < 0.0f)
							axis[0] = -axis[0];
						worldRot = glm::normalize(
							glm::quat_cast(glm::mat3(axis[0], axis[1], axis[2])));
					}
					m_physicsWorld->setTransform(id, worldPos, worldRot);
				}
				else if (moved)
					// A pure move goes through setPosition, which does not touch
					// rotation at all. setTransform would write the rotation back
					// as degrees(eulerAngles(quat)) — an EQUIVALENT triple, but
					// not the authored one, so a sideways nudge would silently
					// renumber the angles in the Details panel.
					m_physicsWorld->setPosition(id, worldPos);
			}
		}

		// Sculpting or re-parametrising a landscape during play moves its COLLIDER
		// too, or the ground would stay the shape it had when play began and the
		// player would walk on a memory of the old hill. That rebuild lives inside
		// TerrainSystem::updateTerrains' physics-aware overload, which the
		// SceneSystems::tickWorld call below now reaches (it forwards the physics
		// world it is already given for precipitation).
		//
		// There used to be a stroke-end latch here that compared this frame's dirty
		// terrains against the previous frame's and rebuilt when a terrain stopped
		// being dirty. It is gone: the overload rebuilds from inside the same
		// dirty gate, under the same `m_isPlaying && m_physicsWorld` condition, so
		// the latch only added a second full height-field build per stroke.

		// Regenerate terrain meshes for any entity whose TerrainComponent is dirty
		// (newly created, parameter-edited in the inspector, or just loaded/restored).
		if (m_editorWorld)
		{
			// Shared with the standalone game runtime (GameApplication) so weather,
			// particles, terrain, foliage, nav & LOD behave identically.
			// Pass the physics world in play mode so precipitation collides with the scene.
			// ANIMATION IS NOT HERE — it runs at the end of the frame, after the
			// gameplay block below, because a state machine reads what gameplay
			// produced. Doing it here animated last frame's world, and in the
			// opposite order from the shipped game.
			const bool gpuParticles = m_editorConfig.GpuParticles &&
			                          renderer()->GetCapabilities().supportsGpuParticles;
			// The baked far landscape: saved tiles picked up, stale ones put away,
			// the Automatic bake. Before the tick, which rebuilds what it marks dirty.
			if (m_projectLoaded && !m_isPlaying)
			{
				AppContext fbCtx = makeContext();
				LandscapeFarBake::tick(fbCtx, ImGui::GetCurrentContext() && ImGui::IsAnyMouseDown());
			}
			HE_PROFILE_SCOPE_N("SceneSystemsTick");
			// The VFX quality: the editor's graphics, which hold the project's (or the
			// Play session's player choice) while those are followed (syncGraphicsSource).
			ParticleSystem::setDensity(m_editorConfig.ParticleDensity);
			SceneSystems::tickWorld(*m_editorWorld, contentManager(), renderer(),
			                        m_editorCamera.position(), gameDt,
			                        (m_isPlaying && m_physicsWorld) ? m_physicsWorld.get() : nullptr,
			                        gpuParticles);
			// The virtual texture of the landscape, after the terrain update of the tick: the global switch (Preferences ▸
			// Rendering ▸ Runtime Virtual Texture) on a backend that can hold one, or HE_RVT=1 / 0 over it. Switched off, the
			// landscapes go back to their own material and the RVT nodes of every material are inlined (matSetRvtEnabled).
			{
				const bool rvtOn = HE::landscape::RvtLandscape::wanted(
					m_editorConfig.RuntimeVirtualTextures, renderer() && renderer()->GetCapabilities().supportsRvt);
				if (rvtOn != HE::matRvtEnabled())
				{
					HE::matSetRvtEnabled(rvtOn);
					const size_t n = contentManager().regenerateRvtMaterials();
					HE_LOG_INFO(Editor, "EditorApplication: Runtime Virtual Texture %s, %zu RVT material(s) regenerated", rvtOn ? "on" : "off", n);
				}
				if (renderer() && rvtOn)
				{
					if (!m_rvtLandscape) m_rvtLandscape = std::make_shared<HE::landscape::RvtLandscape>(contentManager(), *renderer());
					m_rvtLandscape->setSettings(HE::landscape::RvtLandscape::settingsFromProject(m_projectManager.currentProject().settings.rvt));
					// The near radius against the camera's field of view and the scene viewport's pixel height (the window's
					// until the viewport has a size: taller, so a larger radius, the safe side).
#ifdef HE_IMGUI_ENABLED
					{
						int vpW = 0, vpH = 0;
						ViewportPanel::renderSizePx(vpW, vpH);
						const float h = vpH > 0 ? float(vpH) : ImGui::GetIO().DisplaySize.y * ImGui::GetIO().DisplayFramebufferScale.y;
						m_rvtLandscape->setView(glm::radians(m_editorCamera.fovDegrees()), h);
					}
#endif
					HE_PROFILE_SCOPE_N("RvtLandscape");
					// The viewport's "Virtual Texture" view mode: the tables carry the stale marks while it is on.
					m_rvtLandscape->setDebugView(renderer()->GetViewMode() == HE::ViewMode::RvtDebug);
					m_rvtLandscape->tick(*m_editorWorld, m_editorCamera.position());
				}
				else if (m_rvtLandscape)
				{
					m_rvtLandscape->detach();
					m_rvtLandscape.reset();
				}
			}
		}

		// Step physics at a fixed rate during play mode
		if (m_isPlaying && m_physicsWorld && m_editorWorld)
		{
			HE_PROFILE_SCOPE_N("PhysicsStep");
			// Same bounded accumulator as the shipped game, from the same helper:
			// this loop used to have no cap at all, so a stall that the game
			// shrugged off turned a preview into catch-up steps forever.
			HE::advanceFixedSteps(m_physicsAccum, gameDt,
			                      m_projectManager.currentProject().settings.physics.fixedDt(),
			                      HE::impl::time::timeScale(),
			                      [&](float step){ m_physicsWorld->step(*m_editorWorld, step); });
		}

		// The PIE camera runs AFTER physics: a rig following a target it updated
		// before the step would follow where that target was last frame, and that
		// lag is visible. Same order as the packaged game, which is the point of a
		// preview.
		updatePlayCameraController(gameDt);

		// Then the cells of a split scene, against the camera where it now stands
		// (the game's order: after physics and the camera).
		if (m_isPlaying && m_editorWorld && m_playCells)
		{
			HE_PROFILE_SCOPE_N("CellStreaming");
			m_playCells->update(*m_editorWorld, gameDt);
		}

		// The tile landscape of the scene, if it has one: around the play camera, or around the editor's while editing (it is not an entity).
		if (m_editorWorld)
		{
			HE_PROFILE_SCOPE_N("Landscape");
			// Every call, not just the first bind below: RenderExtractor reads this to build the GI
			// shadow kernel's height clipmap (step 4).
			m_editorWorld->setLandscapeRuntime(&m_landscape);
			if (!m_landscapeToolsBound) { LandscapeWorldTools::setRuntime(&m_landscape); m_landscapeToolsBound = true; }   // the tile brush edits this runtime
			LandscapeWorldTools::pump(*m_editorWorld);   // before the update: a rebuilt pack is opened again this frame
			if (contentManager().contentRoot() != m_landscapeContentRoot)
			{
				m_landscapeContentRoot = contentManager().contentRoot();
				m_landscape.setProjectRoot(m_landscapeContentRoot.empty() ? std::filesystem::path{}
				                                                          : std::filesystem::path(m_landscapeContentRoot).parent_path());
			}
			if (!m_landscapeBound && renderer())
			{
				renderer()->SetLandscapeProvider([this](const glm::dmat4& vp, bool zeroToOne, HE::LandscapeRenderFrame& out) {
					if (m_editorWorld) m_landscape.buildRenderFrame(vp, m_editorWorld->origin(), zeroToOne, out);
				});
				// A backend that can swap the far data alone lets a render window move without emptying the tile atlas.
				m_landscape.setWindowKeepsAtlas(renderer()->GetCapabilities().landscapeCoarseRevision);
				m_landscapeBound = true;
			}
			if (m_landscapePhysics != m_physicsWorld.get())
			{
				m_landscape.setPhysics(m_physicsWorld.get());   // ground for the play session's bodies; none while editing
				m_landscapePhysics = m_physicsWorld.get();
			}
			if (m_isPlaying != m_landscapeNavigation)
			{
				// Only while playing: the runtime swaps the scene's NavMeshComponent over to its tiled mesh, which an editor
				// that is just looking at the scene must not do to a navmesh somebody baked.
				const HE::LandscapeNavConfig nav;
				m_landscape.setNavigation(m_isPlaying ? &nav : nullptr);
				m_landscapeNavigation = m_isPlaying;
			}
			if (m_isPlaying) m_landscape.update(*m_editorWorld, gameDt);
			else
			{
				const glm::dvec3 eye = glm::dvec3(m_editorCamera.makeOverride().position) + m_editorWorld->origin();
				m_landscape.update(*m_editorWorld, gameDt, 1.0, &eye);
			}
			m_landscapeStamps.sync(*m_editorWorld, m_landscape, contentManager());   // stamp entities that moved: their tiles are read again
			m_landscapeProxies.sync(*m_editorWorld, m_landscape, contentManager(), renderer());
		}

		// Keep spatial audio sources and listener in sync each play-mode frame
		if (m_isPlaying && m_editorWorld)
		{
			HE_PROFILE_SCOPE_N("AudioSpatial");
			AudioSystem::updateSpatial(*m_editorWorld, m_audioEngine, m_physicsWorld.get());
		}

		// The weather's sound: rain/wind/snow/storm beds that follow the live weather,
		// and thunder after each lightning strike. After the tick above, so a strike is
		// heard the frame it happens. Edit mode too (the Preferences switch is the way
		// to silence it there); in Play it goes quiet with the pause, like the weather
		// itself stands still.
		if (m_editorWorld)
		{
			HE_PROFILE_SCOPE_N("WeatherAudio");
			WeatherAudio::Frame frame;
			frame.realDt  = dt;
			frame.gameDt  = gameDt;
			frame.audible = m_isPlaying ? !m_isPaused : m_editorConfig.WeatherSoundInEditor;
			WeatherAudio::update(m_weatherAudio, *m_editorWorld, m_audioEngine, contentManager(), frame);
		}

		// Per-frame script update. `simulating`, not m_isPlaying: onUpdate runs once
		// per frame whatever dt says, so a paused session would keep executing it
		// with a zero dt — and a script that counts frames rather than seconds would
		// run right through the pause.
		if (simulating && m_scriptContext)
		{
			HE_PROFILE_SCOPE_N("ScriptUpdate");
			for (auto& [entityId, instId] : m_scriptInstances)
				m_scriptContext->callOnUpdate(instId, gameDt);
		}

		// Dispatch collision events to scripts (after physics has stepped this frame)
		if (simulating && m_physicsWorld && m_editorWorld && m_scriptContext)
		{
			HE_PROFILE_SCOPE_N("CollisionDispatch");
			// ONE call: polling drains the queues, so Lua/Python and HorizonCode
			// have to be served by the same pass or the second one gets nothing.
			//
			// The world is passed because dispatch cannot check an event's two
			// entity ids without it — a contact whose other half was destroyed
			// this frame otherwise reaches a script as an ordinary-looking id
			// that resolves to nothing. It is a reference, not an optional
			// pointer, precisely so no call site can quietly skip the check.
			CollisionSystem::dispatch(*m_physicsWorld, *m_editorWorld,
			                          m_scriptContext.get(), m_scriptInstances,
			                          &m_gameInstance.runtime(), m_entityHost.instances());
		}

		// Live widgets: per-frame logic tick (EventTick).
		//
		// Under the EDITOR's pause this stops with everything else, raw dt or not.
		// The raw dt exists so a game that scales its own clock to zero can still
		// drive the menu doing the unpausing; the editor's transport has its own
		// button for that, and a widget graph is script code — letting it free-run
		// between steps would make "one step = one frame of world" a lie.
		// uiLive, not simulating: in an application project the widgets are the
		// product and run without anyone pressing play (see uiLive above). The
		// gameplay hosts below stay on `simulating` — an app has no players and
		// no entity classes to tick.
		if (uiLive && m_editorWorld)
		{
			// Widgets hanging at entities (WorldWidgetComponent) exist before their first tick.
			HE::syncWorldWidgets(*m_editorWorld, contentManager());
			// Raw dt — see the gameDt note above: the pause menu keeps ticking.
			m_editorWorld->widgets().tick(dt);
			// …and their plates show what the tick left (WorldWidgetPlates.h).
			HE::updateWorldWidgetPlates(*m_editorWorld, contentManager(), renderer());
			// Latent HorizonCode flow (Delay nodes) — PIE only, like the tick.
			// Game seconds by default (a pause stops the wait), real seconds for
			// the Delays whose Real Time pin is set — which is how a pause menu
			// times anything while the game behind it stands still.
			m_editorWorld->scripts().update(gameDt, dt);
			// Player instances: Tick + Input.<Action>.* events.
			//
			// The mouse only reaches them while play mode HOLDS it. Outside that
			// the same movement belongs to the editor — the viewport's fly-look,
			// a gizmo drag, an ImGui slider — and feeding it to a mouse-bound
			// axis as well would turn every drag across the viewport into player
			// input. Esc toggles the capture, so this is also how the author
			// gets the cursor back without the game turning with it.
			if (simulating)
			{
				// One exception: a rebind listening while the pointer is over
				// the game view gets the BUTTONS (no movement), so "click the
				// mouse button you want" works in a menu with a free cursor.
				// The host silences every action while it listens.
				MouseFrame playerMouse = m_playMouseCaptured ? input().mouse() : MouseFrame{};
				if (!m_playMouseCaptured && m_uiPointerValid && HE::impl::input::isRebinding())
					playerMouse.buttons = input().mouse().buttons;
				// A cutscene with Lock Player Input silences it like a pause.
				m_playerHost.tick(input(), gameDt, playerMouse,
				                  SequenceSystem::locksPlayerInput(m_editorWorld->registry()));
				// Entity classes: Tick, plus reaping the ones whose entity is gone.
				m_entityHost.tick(gameDt);
				// Every object's Fixed Tick at the project's step, as in the game.
				const HE::ProjectGameSettings& game = m_projectManager.currentProject().settings.game;
				HE::runFixedTicks(m_fixedTickAccum, gameDt, HE::impl::time::timeScale(),
				                  game.fixedTimestep, game.maxFixedSteps, &m_gameInstance.runtime(),
				                  m_scriptContext.get(), m_scriptInstances);
			}
			// Script timers (Engine.Core.Timer.after / .every), the same drain the
			// packaged game runs. Raw dt: a timer is a clock, and a game that
			// scaled its own time to zero still wants its autosave. On uiLive
			// and not on simulating for the same reason the widget tick is: an
			// application's GameInstance is RUNNING here without anyone
			// pressing Play, and a timer.after in its OnInit has to come due in
			// the preview as it does in the shipped app. For a game, uiLive IS
			// simulating, so the editor's pause holds this clock with the rest.
			// PIE never polled these before, so a timer that worked in the
			// shipped build did nothing in the preview.
			TimerSystem::dispatch(dt, &m_gameInstance.runtime(),
			                      m_scriptContext.get(), &m_scriptInstances);
			// Watched files and the preferences' interval write, the packaged
			// game's StorageEvents on the same clock, so an onFileChanged that
			// works in the shipped build works in the preview.
			StorageEvents::dispatch(dt, &m_gameInstance.runtime(), m_editorWorld.get(),
			                        m_scriptContext.get(), &m_scriptInstances);
			// Anti-cheat reports, the same two calls the packaged game makes:
			// events now, responses at the frame's end (below). In preview mode
			// the responses are log and flag only — see m_antiCheat.
			m_antiCheat.pump();

			// Toggle SDL text-input to match widget text-field focus, so a focused
			// PIE text field receives SDL_EVENT_TEXT_INPUT. Only touched on a focus
			// transition, so it doesn't fight ImGui's own text-input management.
			if (SDL_Window* w = window() ? window()->GetNativeWindow() : nullptr)
			{
				const bool want = m_editorWorld->widgets().isEditingText();
				if (want != m_widgetTextInputActive)
				{
					if (want) SDL_StartTextInput(w); else SDL_StopTextInput(w);
					m_widgetTextInputActive = want;
				}
			}
		}

		// Animation, at the END of the frame — after physics, the camera, the
		// scripts and both hosts, so a state machine reads what gameplay just
		// produced rather than what it produced last frame. Same position the
		// packaged game runs it in; that is the whole point of a preview.
		//
		// NOT gated on play mode: an authored clip keeps animating in the editor
		// viewport, exactly as it did when this sat inside the tick above.
		if (m_editorWorld)
		{
			HE_PROFILE_SCOPE_N("SceneAnimationTick");
			// The host is only running during PIE, so outside play the sync
			// graphs stay silent and the parameters keep their authored defaults
			// — the behaviour state machines had before sync graphs existed.
			//
			// Root motion hangs off the same session for a sharper reason: this
			// tick is NOT gated on play mode, and a character walking across the
			// scene while somebody authors it would be SAVED there. Outside play
			// the context is null, so the motion is still taken out of the pose
			// (the pose is identical either way) and simply not applied.
			//
			// Notifies are gated on the same session, for the third form of the
			// same argument: a null queue means they are not even evaluated, so an
			// editor nobody plays in neither pays for them nor accumulates them.
			//
			// Cinematic sequences are the fourth, and the strictest: outside play
			// a Sequence Player does not advance or write at all, because its
			// actors would be SAVED wherever the cutscene left them. Scrubbing a
			// sequence in the editor is the Cinematic tab's preview session.
			const bool playing = m_animatorHost.running();
			HE::RootMotionContext rootMotion{ m_physicsWorld.get() };
			HE::SequenceContext   sequences{ &m_audioEngine, m_physicsWorld.get() };
			SceneSystems::tickAnimation(*m_editorWorld, contentManager(), gameDt, &m_animatorHost,
			                            playing ? &rootMotion : nullptr,
			                            playing ? &m_animNotifies : nullptr,
			                            playing ? &sequences : nullptr);

			// Immediately after, and not at the collision drain above: that one
			// sits in the frame BEFORE this phase and would cost every notify a
			// frame. dispatch empties the queue.
			//
			// The SAME predicate that decided to collect, spelled the same way.
			// Anything narrower here — a null check on the script context, say,
			// which dispatch does for itself anyway — would be a frame that fills
			// the queue and never empties it, and the queue would grow for as long
			// as the session lasted.
			if (playing)
			{
				HE_PROFILE_SCOPE_N("AnimationNotifyDispatch");
				AnimationNotifySystem::dispatch(m_animNotifies, *m_editorWorld,
				                                m_scriptContext.get(), m_scriptInstances,
				                                &m_gameInstance.runtime(), m_entityHost.instances(),
				                                &m_animatorHost);
			}
		}

		// Remember what the gameplay half of this frame produced — pose AND the
		// inputs the physics representation is built from — as the baseline the
		// author-edit compare at the TOP of the next frame works against. Taken
		// HERE because animation is the last thing in the frame that writes a
		// transform: everything that writes one after this point is a person with
		// a gizmo, an inspector field or an undo.
		//
		// Deliberately NOT gated on hasPhysics(): an entity with no body yet is
		// precisely the one the author is about to give a Rigid Body in the
		// Details panel, and gating here would mean that addition is the one edit
		// the compare could never see.
		//
		// Re-read: the selection may have changed between the compare above and
		// here (a click lands in between).
		selected = m_selection.primary();
		if (m_isPlaying && m_physicsWorld && m_editorWorld &&
		    selected != entt::null &&
		    m_editorWorld->registry().valid(selected))
		{
			auto&       reg = m_editorWorld->registry();
			const auto* tc  = reg.try_get<TransformComponent>(selected);
			s_playPose.valid = tc != nullptr;
			if (tc)
			{
				s_playPose.entity   = static_cast<uint32_t>(selected);
				s_playPose.position = tc->position;
				s_playPose.rotation = tc->rotation;
				s_playPose.build    = samplePhysicsInputs(reg, selected);
			}
		}
		else
		{
			// No selection or no play session: nothing to compare against next
			// frame. Selecting something mid-play therefore costs one frame
			// before its edits are followed, which is the frame the author needs
			// to reach for a handle anyway.
			s_playPose.valid = false;
		}

		// In-game UI pointer input (hover/click) + script event dispatch. The
		// viewport panel feeds the pointer (reportPlayUIPointer); while the PIE
		// mouse capture is engaged there is no cursor, so the pointer is invalid
		// for the screen and becomes a crosshair for widgets in the world.
		// Frozen with the rest of the session: this ends in callOnUIEvent, and a
		// click that runs script code while the world stands still is not a pause.
		if (uiLive && m_editorWorld && m_uiViewportW > 0.0f && m_uiViewportH > 0.0f)
		{
			// Widget pointer input first — widgets draw on top of entity UI. The
			// answer is kept, not dropped: a click that landed on a widget must
			// not go through to the world behind it as well (the packaged game
			// does the same with m_uiWantsPointer). Scripts reading the raw mouse
			// get the same verdict through ui.pointerOverUI.
			// Game-only routing joins the capture condition instead of skipping
			// the call: processPointer still has to run with an invalid pointer,
			// because that is what clears a hover the UI is already showing.
			const bool uiTakesInput =
				HE::impl::input::mode() != HE::impl::input::Mode::GameOnly;
			const bool uiPointerLive = m_uiPointerValid && !m_playMouseCaptured && uiTakesInput;
			// A rebind that is listening owns every button (input.rebindBegin):
			// the UI keeps its hover but hears no press, Back, Tab or
			// navigation, or the press being captured would also activate the
			// focused "Rebind" button again. Same rule as the packaged game.
			const bool rebinding = HE::impl::input::isRebinding();
			const bool uiDown    = m_uiPointerDown && !rebinding;
			// Through the camera the preview is drawn with, so a widget on a
			// plate in the world (WorldWidgetComponent) takes the mouse too.
			// With the play mouse captive the pointer is the middle of the
			// picture and aims at plates only, as in the packaged game.
			// The buttons are then the PHYSICAL ones: mid-capture ImGui's mouse
			// is zeroed (NoMouse), so what the viewport panel reports is up.
			const bool crosshair = m_playMouseCaptured && uiTakesInput;
			const bool uiAims    = uiPointerLive || crosshair;
			const SDL_MouseButtonFlags held = crosshair && !rebinding ? SDL_GetMouseState(nullptr, nullptr) : 0;
			const bool uiWantsPointer = HE::processWorldWidgetPointer(
				*m_editorWorld, m_physicsWorld.get(), renderer() ? &renderer()->GetEditorCamera() : nullptr,
				m_uiViewportW, m_uiViewportH,
				crosshair ? m_uiViewportW * 0.5f : m_uiPointerX, crosshair ? m_uiViewportH * 0.5f : m_uiPointerY,
				crosshair ? (held & SDL_BUTTON_LMASK) != 0 : uiDown, uiAims,
				crosshair ? (held & SDL_BUTTON_RMASK) != 0 : m_uiPointerRight && uiAims && !rebinding, crosshair);

			// A double-click means "open this": the word under it in a text
			// field, and otherwise the list row under it. The same order the
			// packaged game uses, so the preview and the build agree.
			if (m_uiPointerDouble)
			{
				m_uiPointerDouble = false;
				if (uiPointerLive && !rebinding &&
				    !m_editorWorld->widgets().selectWordAtPointer(
				        m_uiViewportW, m_uiViewportH, m_uiPointerX, m_uiPointerY))
					m_editorWorld->widgets().activateAtPointer(
						m_uiViewportW, m_uiViewportH, m_uiPointerX, m_uiPointerY);
			}

			// …and this frame's wheel, so a scroll box under the cursor gets it.
			if (uiPointerLive && m_uiWheel != 0.0f)
				m_editorWorld->widgets().processWheel(
					m_uiViewportW, m_uiViewportH, m_uiPointerX, m_uiPointerY, m_uiWheel);
			m_uiWheel = 0.0f;

			// Keyboard / gamepad menu navigation, the same grammar the packaged
			// game uses: arrows or D-Pad move the focus, Enter/Space or the
			// south button activate. Held state only, so the edges live here —
			// and a focused text field keeps the arrows for its own text.
			// ── Back, OUTSIDE the text-field gate ────────────────────────
			// isEditingText() is "something has the keyboard", and
			// showModal hands the keyboard to the dialog by construction — so
			// inside the block below this would be switched off at exactly the
			// moment a dialog is open, which is the one case it exists for. It
			// must also work while a field in the dialog is being typed into.
			if (uiTakesInput)
			{
				const bool back = input().IsKeyDown(SDL_SCANCODE_ESCAPE) ||
				                  input().isGamepadButtonDown(SDL_GAMEPAD_BUTTON_EAST);
				// Edges still TRACKED while a rebind listens, only not acted on.
				if (back && !m_uiBackPrev && !rebinding) m_editorWorld->widgets().closeTopLayer();
				m_uiBackPrev = back;

				// Tab through the form, outside the gate for the same reason:
				// leaving a text field is exactly what it is for. Shift+Tab
				// goes back.
				const bool tab = input().IsKeyDown(SDL_SCANCODE_TAB);
				if (tab && !m_uiTabPrev && !rebinding)
					m_editorWorld->widgets().focusNext(
						input().IsKeyDown(SDL_SCANCODE_LSHIFT) ||
						input().IsKeyDown(SDL_SCANCODE_RSHIFT),
						m_uiViewportW, m_uiViewportH);
				m_uiTabPrev = tab;
			}
			// The arrows reach the widgets when no text field has the keyboard —
			// or when a list hangs open, because then they belong to the list
			// whatever else has the focus.
			if (uiTakesInput && (!m_editorWorld->widgets().isEditingText() ||
			                     m_editorWorld->widgets().hasOpenDropdown()))
			{
				using Nav = WidgetManager::NavDir;
				const struct { Nav dir; SDL_Scancode key; SDL_GamepadButton pad; } kNav[] = {
					{ Nav::Up,    SDL_SCANCODE_UP,    SDL_GAMEPAD_BUTTON_DPAD_UP    },
					{ Nav::Down,  SDL_SCANCODE_DOWN,  SDL_GAMEPAD_BUTTON_DPAD_DOWN  },
					{ Nav::Left,  SDL_SCANCODE_LEFT,  SDL_GAMEPAD_BUTTON_DPAD_LEFT  },
					{ Nav::Right, SDL_SCANCODE_RIGHT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT },
				};
				uint8_t now = 0;
				for (int i = 0; i < 4; ++i)
					if (input().IsKeyDown(kNav[i].key) || input().isGamepadButtonDown(kNav[i].pad))
						now |= static_cast<uint8_t>(1u << i);
				if (input().IsKeyDown(SDL_SCANCODE_RETURN) ||
				    input().IsKeyDown(SDL_SCANCODE_SPACE) ||
				    input().isGamepadButtonDown(SDL_GAMEPAD_BUTTON_SOUTH))
					now |= 1u << 4;
				const uint8_t edges =
					rebinding ? uint8_t(0) : static_cast<uint8_t>(now & ~m_uiNavPrev);
				m_uiNavPrev = now;
				for (int i = 0; i < 4; ++i)
					if (edges & (1u << i))
					{
						m_editorWorld->widgets().navigate(kNav[i].dir, m_uiViewportW, m_uiViewportH);
						break;
					}
				if (edges & (1u << 4)) m_editorWorld->widgets().activateFocused();
				// The left stick, as in the game (GameApplication): only while
				// the UI has the input to itself.
				if (!rebinding && HE::impl::input::mode() == HE::impl::input::Mode::UIOnly)
					m_editorWorld->widgets().navigateStick(
						input().gamepadAxisFiltered(SDL_GAMEPAD_AXIS_LEFTX),
						input().gamepadAxisFiltered(SDL_GAMEPAD_AXIS_LEFTY), m_uiViewportW, m_uiViewportH);
			}

			// Reflect the hovered element's cursor in the PIE viewport. ImGui owns
			// the cursor in the editor, so route through ImGui::SetMouseCursor.
			if (m_uiPointerValid && !m_playMouseCaptured)
				EditorWidgets::setMouseCursorForUI(
					static_cast<int>(m_editorWorld->widgets().hoverCursor()));

			// Entity UI (canvas elements in the scene) runs BEHIND the widgets, so
			// it is told the pointer is not there at all while a widget has it —
			// which clears its hover and stops the release from completing a click,
			// rather than firing both.
			std::vector<UIInputSystem::PointerEvent> uiEvents;
			UIInputSystem::update(*m_editorWorld, m_uiInputState,
			                      m_uiViewportW, m_uiViewportH,
			                      m_uiPointerX, m_uiPointerY,
			                      uiDown,
			                      uiPointerLive && !uiWantsPointer,
			                      uiEvents);
			if (m_scriptContext)
				for (const auto& ev : uiEvents)
				{
					auto it = m_scriptInstances.find(ev.entity);
					if (it == m_scriptInstances.end()) continue;
					const UIScriptEvent se =
						ev.type == UIInputSystem::PointerEvent::Type::Click ? UIScriptEvent::Click :
						ev.type == UIInputSystem::PointerEvent::Type::HoverEnter ? UIScriptEvent::HoverEnter
						                                                         : UIScriptEvent::HoverExit;
					m_scriptContext->callOnUIEvent(it->second, se);
				}
		}

		{
			HE_PROFILE_SCOPE_N("EnvironmentPush");
			// Scaled while playing: the day-night cycle is world state, so slow
			// motion slows the sun and a pause holds it in place.
			pushEnvironment(gameDt); // auto-advances + pushes the World env component
		}

		// ── Debug draw overlay (selected-entity marker + colliders) ──────────
		if (m_projectLoaded && m_editorWorld)
		{
			DebugDrawBuffer& dbg = m_debugDraw;
			dbg.clear();   // keeps its capacity: see m_debugDraw
			// One switch per overlay (the toolbar's Show popup). Each block
			// below is skipped at its head rather than filtered afterwards, so
			// an overlay that is off costs nothing — the collider walk and the
			// grid are the expensive ones.
			const ViewportPanel::ShowFlags& show = ViewportPanel::showFlags();

			// Selected-entity markers and collider wireframes. Built in
			// ViewportOverlays so the headless dump's HE_DUMP_SELBOXTEST
			// witness draws them by this same code.
			if (show.selection)
			{
				HE::Ed::ViewportOverlays::appendSelectionMarkers(*m_editorWorld, m_selection, dbg);
				// A selected light's range / cone, a selected camera's view
				// volume at the aspect the viewport renders at. Part of the
				// selection's picture, so the same switch: only what is
				// selected is drawn, and a second switch would buy nothing.
				int vpW = 0, vpH = 0;
				ViewportPanel::renderSizePx(vpW, vpH);
				const float vpAspect = (vpW > 0 && vpH > 0) ? float(vpW) / float(vpH) : 0.0f;
				HE::Ed::ViewportOverlays::appendSelectedLightAndCameraShapes(
					*m_editorWorld, m_selection, m_editorCamera.position(), vpAspect, dbg);
			}
			if (show.colliders)
				HE::Ed::ViewportOverlays::appendColliderWireframes(*m_editorWorld,
				                                                   contentManager(), dbg);

			// ── Joints ───────────────────────────────────────────────────────
			// Drawn for every joint in the scene, like the colliders above and
			// unlike the rope handles below: a joint is a relationship between
			// two entities, and the thing an author most needs to see is that
			// the line goes where they think it does — which they cannot check
			// by selecting one end.
			//
			// From the COMPONENTS, never from Jolt. Jolt's own DrawConstraints
			// needs JPH_DEBUG_RENDERER and a renderer this engine does not have,
			// and it would only exist in play mode — the half of the time an
			// author is not authoring.
			if (show.joints)
			{
				auto& reg = m_editorWorld->registry();
				for (auto [entity, joint] : reg.view<JointComponent>().each())
				{
					if (joint.target == HE::UUID{})
						continue;
					const Entity other = m_editorWorld->findByEntityId(joint.target);
					if (other == entt::null || !reg.valid(other))
						continue;   // dangling reference — the Details panel says so

					// worldMatrixOf, not TransformComponent::worldMatrix: this
					// block runs right after tickWorld, which propagates
					// nothing, so the stored matrix is a frame old and plain
					// identity for anything created this frame. Same reason the
					// rope guides below walk the chain.
					const glm::mat4 mA = HE::worldMatrixOf(*m_editorWorld, entity);
					const glm::mat4 mB = HE::worldMatrixOf(*m_editorWorld, other);
					const glm::vec3 originA = glm::vec3(mA[3]);
					const glm::vec3 originB = glm::vec3(mB[3]);
					const glm::vec3 anchorA = glm::vec3(mA * glm::vec4(joint.anchorA, 1.0f));
					const glm::vec3 anchorB = glm::vec3(mB * glm::vec4(joint.anchorB, 1.0f));

					// Amber for the selected entity's joint, dim orange for the
					// rest — the same "this is the one you are editing" the
					// selection marker above uses.
					const bool      lit   = m_selection.contains(entity) || m_selection.contains(other);
					const glm::vec3 color = lit ? glm::vec3(1.0f, 0.65f, 0.15f)
					                            : glm::vec3(0.55f, 0.40f, 0.15f);
					// A direction in A's space, drawn a metre long: an axis has
					// no length of its own and the number an author types is a
					// direction, so any fixed length is as honest as the next.
					const float     kAxisLen = 1.0f;
					const glm::vec3 axisWorld =
						glm::length(joint.axis) > 1.0e-5f
							? glm::normalize(glm::mat3(mA) * glm::normalize(joint.axis))
							: glm::vec3(0.0f, 1.0f, 0.0f);

					switch (joint.type)
					{
					case JointType::Fixed:
						// No anchors to draw — the weld IS the pair, so the line
						// between the two origins is the whole statement.
						dbg.line(originA, originB, color);
						break;
					case JointType::Point:
					case JointType::Hinge:
						// ONE shared pivot, so one marker and two lines to it.
						// Drawing two anchors here would show a joint that does
						// not exist: the second one is never read.
						dbg.sphere(anchorA, 0.08f, color);
						dbg.line(originA, anchorA, color);
						dbg.line(originB, anchorA, color);
						if (joint.type == JointType::Hinge)
							dbg.line(anchorA - axisWorld * kAxisLen * 0.5f,
							         anchorA + axisWorld * kAxisLen * 0.5f, color);
						break;
					case JointType::Slider:
					{
						// The line of travel, through A's origin, with its stops
						// marked where limits were authored. Unlimited draws the
						// bare direction — there is nothing to mark.
						const bool  limited = joint.minLimit < joint.maxLimit;
						const float lo = limited ? joint.minLimit : -kAxisLen;
						const float hi = limited ? joint.maxLimit :  kAxisLen;
						const glm::vec3 a = originA + axisWorld * lo;
						const glm::vec3 b = originA + axisWorld * hi;
						dbg.line(a, b, color);
						if (limited)
						{
							dbg.sphere(a, 0.06f, color);
							dbg.sphere(b, 0.06f, color);
						}
						dbg.line(originB, originA, color);
						break;
					}
					case JointType::Distance:
						// The one type that reads both anchors, and the one
						// whose picture is genuinely a line between two points.
						dbg.sphere(anchorA, 0.06f, color);
						dbg.sphere(anchorB, 0.06f, color);
						dbg.line(anchorA, anchorB, color);
						break;
					default:
						// A type this build does not know. PhysicsWorld builds it
						// as a weld and logs once; the overlay says the same
						// thing by drawing the pair and nothing else.
						dbg.line(originA, originB, color);
						break;
					}
				}
			}

			// ── Rope & trail guides, for the SELECTED entity only ────────────
			// A rope is authored as a handful of points in a list, and until one
			// of them is on screen the list is a set of numbers nobody can aim.
			// Drawn only for the selection, because these are authoring handles
			// rather than a scene overlay — every rope in a level showing its
			// control points at once would bury the level.
			//
			// The world matrix comes from worldMatrixOf, not from
			// TransformComponent::worldMatrix: this block runs right after
			// tickWorld, which propagates nothing, so the stored matrix is a
			// frame old and plain identity for anything created this frame.
			const Entity selected = m_selection.primary();
			if (show.guides && selected != entt::null &&
			    m_editorWorld->registry().valid(selected))
			{
				// Not gated on `visible`. A hidden rope is the one that most needs
				// its handles: with nothing drawn and nothing to grab, the only way
				// back to it is the Outliner, and switching Visible off would have
				// meant losing the thing you were in the middle of shaping.
				auto& reg = m_editorWorld->registry();
				if (const auto* rope = reg.try_get<RopeComponent>(selected))
				{
					RopeTrailSystem::appendRopeGuides(
						*rope,
						RopeTrailSystem::resolveControlPoints(*m_editorWorld,
						                                      selected, *rope),
						HE::worldMatrixOf(*m_editorWorld, selected), dbg);
				}
				if (const auto* trail = reg.try_get<TrailComponent>(selected))
					RopeTrailSystem::appendTrailGuides(*trail, dbg);
			}

			// Splines: every one as a line, the selected ones with a handle on
			// each control point, and in Spline mode the point being edited and
			// the spot a click on the line would insert at. Authoring furniture,
			// so not while the game runs, and in Spline mode whatever the Guides
			// switch says: there the splines are the subject. Built in
			// ViewportOverlays, the code the HE_DUMP_SPLINETEST witness draws with.
			if ((show.guides || m_editorConfig.mode == EditorMode::Spline) && !m_isPlaying)
				HE::Ed::ViewportOverlays::appendSplineGuides(
					*m_editorWorld, m_selection,
					m_editorConfig.mode == EditorMode::Spline
						? SplineTool::guides(*m_editorWorld, m_selection)
						: SplineEdit::GuideState{},
					m_editorCamera.position(), dbg);

			// NavMesh wireframe(s): baked polygons, per-component toggle — and
			// the viewport's switch over all of them, for a scene with twenty.
			if (show.navMesh)
			{
				auto& reg = m_editorWorld->registry();
				for (auto [entity, nmc] : reg.view<NavMeshComponent>().each())
					if (nmc.showDebugMesh)
						NavigationSystem::extractNavMeshWireframe(nmc, dbg);
			}

			// New-landscape grid preview: while the Landscape creation form is
			// open (no terrain yet) draw a green wireframe of the terrain-to-be.
			// Emitting it as debug lines means it's depth-tested by the backend —
			// closer objects occlude it per-pixel, like any 3D mesh.
			if (m_editorConfig.mode == EditorMode::Landscape && !m_isPlaying &&
			    m_editorWorld->registry().view<TerrainComponent>().empty())
			{
				TerrainComponent preview;
				preview.sizeX       = m_editorConfig.newTerrain.sizeX;
				preview.sizeZ       = m_editorConfig.newTerrain.sizeZ;
				preview.resolution  = static_cast<uint32_t>(
					std::clamp(m_editorConfig.newTerrain.resolution, 2, 1024));
				preview.heightScale = m_editorConfig.newTerrain.heightScale;
				preview.seed        = m_editorConfig.newTerrain.seed;
				preview.octaves     = m_editorConfig.newTerrain.octaves;
				preview.frequency   = m_editorConfig.newTerrain.frequency;
				preview.lacunarity  = m_editorConfig.newTerrain.lacunarity;
				preview.gain        = m_editorConfig.newTerrain.gain;

				// Coarse, readable grid (not the full sculpt resolution).
				const int   gridN = std::clamp(static_cast<int>(preview.resolution), 2, 33);
				const float halfX = preview.sizeX * 0.5f;
				const float halfZ = preview.sizeZ * 0.5f;
				const float stepX = preview.sizeX / static_cast<float>(gridN - 1);
				const float stepZ = preview.sizeZ / static_cast<float>(gridN - 1);

				std::vector<float> hpre(static_cast<size_t>(gridN) * gridN);
				for (int zi = 0; zi < gridN; ++zi)
					for (int xi = 0; xi < gridN; ++xi)
						hpre[zi * gridN + xi] = terrainHeightAt(
							preview, -halfX + xi * stepX, -halfZ + zi * stepZ);

				const glm::vec3 colMid (0.30f, 0.85f, 0.45f);
				const glm::vec3 colEdge(0.50f, 1.00f, 0.65f); // boundary, brighter
				auto vert = [&](int xi, int zi) {
					return glm::vec3(-halfX + xi * stepX, hpre[zi * gridN + xi],
					                 -halfZ + zi * stepZ);
				};
				for (int zi = 0; zi < gridN; ++zi)
					for (int xi = 0; xi < gridN; ++xi)
					{
						if (xi + 1 < gridN)
							dbg.line(vert(xi, zi), vert(xi + 1, zi),
							         (zi == 0 || zi == gridN - 1) ? colEdge : colMid);
						if (zi + 1 < gridN)
							dbg.line(vert(xi, zi), vert(xi, zi + 1),
							         (xi == 0 || xi == gridN - 1) ? colEdge : colMid);
					}
			}

			// ── Collaboration presence ───────────────────────────────────────
			// Where everyone else is, and what they have selected. Overlay lines
			// only — presence never touches scene state, which is what makes it
			// the low-risk half of collaboration.
			//
			// This is the DEPTH-AWARE half of the marker: it is occluded by the
			// scene, so it says "behind that wall" the way nothing drawn on top
			// of the image can. The legible half — name, face, off-screen arrow —
			// is CollabPresenceBar::DrawViewportMarkers, over the rendered frame.
			//
			// It used to be a wire frustum: eight hairlines forming a box seen
			// edge-on half the time, which is exactly the shape that disappears
			// against a detailed scene. Rings billboarded into the LOCAL viewer's
			// view plane keep the same apparent shape from every angle, and three
			// of them nested give a line renderer something that reads as a solid
			// stroke rather than a scratch.
			if (show.collaborators && m_collab.inSession())
			{
				const glm::vec3 viewer = m_editorCamera.position();
				const auto localId = m_collab.localParticipant();
				for (const auto& p : m_collab.participants())
				{
					if (p.id == localId) continue;   // no marker for our own camera

					const HE::Net::PresenceState* pres = m_collab.presenceOf(p.id);
					if (!pres || !pres->valid) continue;

					float rgb[3];
					m_collab.colorFor(p.id, rgb);
					const glm::vec3 color(rgb[0], rgb[1], rgb[2]);

					const glm::vec3 eye(pres->cameraPos[0], pres->cameraPos[1],
					                    pres->cameraPos[2]);
					const glm::quat rot(pres->cameraRot[3], pres->cameraRot[0],
					                    pres->cameraRot[1], pres->cameraRot[2]);

					// Screen-constant size. A fixed world radius is a speck at
					// 80 m and swallows the view at 1 m, so it is scaled with the
					// distance to the local camera and clamped at both ends.
					const glm::vec3 toViewer = viewer - eye;
					const float     dist     = glm::length(toViewer);
					if (dist < 0.001f) continue;   // standing inside their camera
					const float r = std::clamp(dist * 0.030f, 0.05f, 4.0f);

					// Billboard basis. The world-up cross degenerates when someone
					// is directly above or below us, so fall back to their own
					// right vector there.
					const glm::vec3 n = toViewer / dist;
					glm::vec3 right = glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), n);
					if (glm::dot(right, right) < 1e-6f) right = rot * glm::vec3(1, 0, 0);
					right = glm::normalize(right);
					const glm::vec3 up = glm::cross(n, right);

					// Three nested rings — the line renderer has no thickness, so
					// this is how a stroke is made wide enough to survive a busy
					// background.
					constexpr int kSegments = 28;
					for (const float scale : { 1.0f, 0.90f, 0.80f })
					{
						const float rr = r * scale;
						glm::vec3 prev = eye + right * rr;
						for (int i = 1; i <= kSegments; ++i)
						{
							const float a = 6.2831853f * float(i) / float(kSegments);
							const glm::vec3 cur =
								eye + right * (std::cos(a) * rr) + up * (std::sin(a) * rr);
							dbg.line(prev, cur, color);
							prev = cur;
						}
					}

					// Where they are looking, as an arrow lying in the same
					// billboard plane — projected there rather than drawn in 3D so
					// it never points straight at the viewer and vanishes.
					const glm::vec3 fwd = rot * glm::vec3(0.0f, 0.0f, -1.0f);
					glm::vec3 flat(glm::dot(fwd, right), glm::dot(fwd, up), 0.0f);
					if (glm::dot(glm::vec2(flat), glm::vec2(flat)) > 1e-6f)
					{
						flat = glm::normalize(flat);
						const glm::vec3 dir  = right * flat.x + up * flat.y;
						const glm::vec3 side = right * -flat.y + up * flat.x;
						const glm::vec3 tip  = eye + dir * (r * 2.4f);
						const glm::vec3 base = eye + dir * (r * 1.15f);
						// Barbs plus a crossbar, so the head reads as filled at a
						// distance instead of as two stray hairs.
						dbg.line(base, tip, color);
						dbg.line(tip, base + side * (r * 0.45f), color);
						dbg.line(tip, base - side * (r * 0.45f), color);
						dbg.line(base + side * (r * 0.45f), base - side * (r * 0.45f), color);
					}

					// Their selection, in the same colour — this is what makes
					// "don't both grab that object" visible before it happens.
					auto& reg = m_editorWorld->registry();
					for (const std::uint64_t raw : pres->selection)
					{
						// Selection travels as uuid-derived subjects now.
						const std::uint32_t handle = m_collab.entityForNetId(raw);
						if (handle == 0) continue;     // not present in our world
						const auto e = static_cast<entt::entity>(
							static_cast<entt::id_type>(handle));
						if (!reg.valid(e)) continue;
						if (auto* tc = reg.try_get<TransformComponent>(e))
						{
							// Two boxes a hair apart, for the same reason the rings
							// are nested: one hairline cube is easy to lose.
							dbg.aabb(tc->position - glm::vec3(0.60f),
							         tc->position + glm::vec3(0.60f), color);
							dbg.aabb(tc->position - glm::vec3(0.64f),
							         tc->position + glm::vec3(0.64f), color);
						}
					}
				}
			}

			// ── MCP clients' cameras ─────────────────────────────────────────
			// The screenshot camera of every connected MCP client, as a frustum
			// in the client's colour (McpCameraGizmos.h says why a frustum and
			// not the peers' rings). Same switch as the collaborators, but NOT
			// their session gate: a client's camera exists without a session.
			// The tag with the client's number is ViewportPanel's, over the
			// frame, like a peer's name tag.
			//
			// The range these lines occupy is remembered so a screenshot can
			// leave them out (the renderImage hook in setupMcpTools): the
			// capture runs the ordinary frame, debug lines included, and a
			// client's own frustum would otherwise sit in its own picture as
			// four lines meeting in the corners — and the other clients' would
			// make its picture depend on who else happens to be connected.
			m_mcpGizmoLineBegin = dbg.lines().size();
			if (show.collaborators)
				HE::Ed::McpCameraGizmos::appendFrustums(m_mcpCameras, m_editorCamera.position(), dbg);
			m_mcpGizmoLineEnd = dbg.lines().size();

			// Where the selected figure's root motion would carry it. Only for the
			// selection: a scene full of characters would be a scene full of
			// lines, and the question ("does this clip go where I meant it to")
			// is asked about one figure at a time.
			if (const Entity selected = m_selection.primary();
			    show.guides && selected != entt::null && m_editorWorld->registry().valid(selected))
				{
					appendRootMotionPreview(*m_editorWorld, contentManager(), selected, dbg);
					// And where its head is aimed, for the same one-figure-at-a-time
					// reason.
					appendLookAtPreview(*m_editorWorld, contentManager(), selected, dbg);
				}

			// The ground grid, last of the editor's own lines: it is the biggest
			// contributor by far, and appending it after the gizmos keeps the
			// things the user is actually working on at the front of the buffer.
			// It draws itself only outside play mode (editor furniture), which is
			// why m_isPlaying travels along rather than being checked here.
			ViewportPanel::appendGroundGrid(m_editorCamera, m_isPlaying, dbg);
			// A split scene's streaming cells, coloured by what the game would do
			// with each from this camera. Editor furniture too: not while playing.
			if (show.streamingCells && !m_isPlaying && m_editorWorld)
				StreamingDebugView::appendCellLines(*m_editorWorld, m_editorCamera.position(),
				                                    StreamingDebugView::previewPins(), dbg);
			// The tile landscape's tiles by what the store does with them (the profiler's
			// Streaming tab has the numbers).
			if (show.landscapeTiles && !m_isPlaying && m_editorWorld)
				StreamingDebugView::appendLandscapeTileLines(*m_editorWorld, m_editorCamera.position(), dbg);

			// Timed debug primitives from HC/script debug.* calls ride along with
			// the editor's own gizmo lines (they age with real dt in play mode,
			// and stay frozen while paused/editing) — which is what makes a paused
			// frame inspectable: the line drawn by the last live tick is still there.
			//
			// Collected even while the switch is off: collect() is also what
			// AGES the timed primitives, and skipping it would freeze their
			// clocks so that switching the overlay back on shows every line
			// drawn in the meantime at once. They are simply not merged: they
			// are appended and cut off again.
			//
			// Built straight into m_lastDebugLines, which is kept so a
			// screenshot in this frame can hand the renderer the same list
			// minus the MCP gizmos and then put this one back. assign() reuses
			// last frame's storage, where a copy into a fresh vector allocated
			// the whole list anew every frame.
			m_lastDebugLines.assign(dbg.lines().begin(), dbg.lines().end());
			const std::size_t editorLines = m_lastDebugLines.size();
			HE::impl::debug::collect(simulating ? dt : 0.0f, m_lastDebugLines);
			if (!show.scriptDebug) m_lastDebugLines.resize(editorLines);
			renderer()->SetDebugLines(m_lastDebugLines);
		}
		else
		{
			m_lastDebugLines.clear();
			HE::impl::debug::collect(simulating ? dt : 0.0f, m_lastDebugLines);
			renderer()->SetDebugLines(m_lastDebugLines);
			m_mcpGizmoLineBegin = m_mcpGizmoLineEnd = 0;
		}
	}

	// ── Viewport texture registration (D3D12 / Vulkan) ──────────────────────
	// The renderer creates the offscreen RT inside Render() (previous frame).
	// When the RT is (re)created HasViewportResourceChanged() fires; we
	// allocate an SRV / descriptor set in the editor-side ImGui heap here,
	// then hand the opaque handle back to the renderer so GetViewportTexture()
	// returns it for use in ImGui::Image().
#ifdef _WIN32
	if (m_backend == HE::RendererBackend::D3D12)
	{
		auto* dx12 = static_cast<D3D12Renderer*>(renderer());
		if (dx12 && dx12->HasViewportResourceChanged())
		{
			auto* device = static_cast<ID3D12Device*>(dx12->GetDevice());
			auto* alloc  = static_cast<D3D12DescriptorHeapAllocator*>(m_d3d12SrvAllocator);
			if (device && alloc)
			{
				// Release the previous slot if we already had one. The frame
				// submitted just before (the one that created the new RT) still
				// draws ImGui::Image through it, so the free is deferred behind a
				// fence and the Alloc below gets a DIFFERENT slot; the old RT
				// itself stays alive in the renderer's retiredViewportRTs. With
				// the old LIFO list the same slot came straight back and was
				// rewritten under that frame — wrong viewport content while
				// dragging a Dock-Splitter (Thema 113).
				if (m_d3d12ViewportSrvAllocated)
				{
					D3D12_CPU_DESCRIPTOR_HANDLE cpu{}; cpu.ptr = static_cast<SIZE_T>(m_d3d12ViewportSrvCpuPtr);
					D3D12_GPU_DESCRIPTOR_HANDLE gpu{}; gpu.ptr = static_cast<UINT64>(m_d3d12ViewportSrvGpuPtr);
					alloc->Free(cpu, gpu);
					m_d3d12ViewportSrvAllocated = false;
				}
				auto* rt = static_cast<ID3D12Resource*>(dx12->GetViewportD3DResource());
				if (rt)
				{
					D3D12_CPU_DESCRIPTOR_HANDLE cpu{};
					D3D12_GPU_DESCRIPTOR_HANDLE gpu{};
					alloc->Alloc(&cpu, &gpu);
					m_d3d12ViewportSrvCpuPtr    = static_cast<uint64_t>(cpu.ptr);
					m_d3d12ViewportSrvGpuPtr    = static_cast<uint64_t>(gpu.ptr);
					m_d3d12ViewportSrvAllocated = true;

					D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
					srvDesc.Format                  = DXGI_FORMAT_R8G8B8A8_UNORM;
					srvDesc.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
					srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
					srvDesc.Texture2D.MipLevels     = 1;
					device->CreateShaderResourceView(rt, &srvDesc, cpu);

					// Pass the GPU handle as the ImGui texture ID.
					dx12->SetViewportImGuiHandle(reinterpret_cast<void*>(static_cast<uintptr_t>(gpu.ptr)));
				}
				dx12->ClearViewportResourceChanged();
			}
		}
	}
#endif
#ifdef HE_IMGUI_VULKAN_ENABLED
	if (m_backend == HE::RendererBackend::Vulkan)
	{
		auto* vk = static_cast<VulkanRenderer*>(renderer());
		// Sets retired on earlier re-registrations whose frames are done — every
		// frame, not only on a change, so a splitter drag does not pile them up.
		if (vk)
			m_vkRetiredViewportSets.reclaim(vk->GetCompletedFrameSerial(), [](void* ds)
			{
				ImGui_ImplVulkan_RemoveTexture(reinterpret_cast<VkDescriptorSet>(ds));
			});
		if (vk && vk->HasViewportResourceChanged())
		{
			// Retire the old descriptor set if present. The frame submitted just
			// before (the one that created the new image) still draws
			// ImGui::Image through it, and RemoveTexture is an immediate
			// vkFreeDescriptorSets — freeing it now is a free of a set in use
			// (Thema 124, the Vulkan side of the D3D12 SRV fix in Thema 113).
			// The old image stays alive in the renderer's m_retiredViewports.
			// No "wait when full" path as on D3D12: ImGui's pool has 64 sets,
			// the editor uses ~17, and at most one set per frame in flight is
			// ever parked here.
			if (m_vkViewportDescSet)
			{
				m_vkRetiredViewportSets.retire(m_vkViewportDescSet, vk->GetSubmittedFrameSerial());
				m_vkViewportDescSet = nullptr;
			}
			auto sampler = reinterpret_cast<VkSampler>(vk->GetViewportVkSampler());
			auto view    = reinterpret_cast<VkImageView>(vk->GetViewportVkImageView());
			if (sampler && view)
			{
				VkDescriptorSet ds = ImGui_ImplVulkan_AddTexture(
					sampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
				m_vkViewportDescSet = reinterpret_cast<void*>(ds);
				vk->SetViewportImGuiHandle(reinterpret_cast<void*>(ds));
			}
			else
			{
				// The renderer must not keep handing out the set parked above.
				vk->SetViewportImGuiHandle(nullptr);
			}
			vk->ClearViewportResourceChanged();
		}
	}
#endif

	// ── Collaboration ─────────────────────────────────────────────────────
	// CollabSession is entirely poll-driven, so without this call nothing at all
	// happens — no joins, no snapshots, no presence.
	{
		m_collab.setWorld(m_editorWorld.get());
		// Refreshed here rather than at load time so switching projects mid-run
		// cannot leave a stale identity behind — the next join would then be
		// compared against a project this editor no longer has open.
		m_collab.setProjectIdentity(m_projectManager.currentProject().id,
		                            m_projectManager.currentProject().name);
		// Drop finished retarget jobs. Not strictly required — their destructors
		// would wait at shutdown — but a session with many renames would
		// otherwise hold a future per rename for its whole length.
		m_retargetJobs.erase(
			std::remove_if(m_retargetJobs.begin(), m_retargetJobs.end(),
				[](const std::future<void>& f) {
					return f.valid() &&
					       f.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
				}),
			m_retargetJobs.end());
		const auto nowMs = static_cast<std::uint64_t>(
			std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now().time_since_epoch()).count());
		// Pushed every frame, the same way the renderer settings are: the panel
		// and Preferences then only ever write the config, and there is one
		// direction of travel rather than two places that can disagree about
		// whether discovery is on. setLanDiscoveryEnabled ignores a value that
		// has not changed, so this costs nothing.
		m_collab.setLanDiscoveryEnabled(m_editorConfig.CollabLanDiscovery);
		// Pushed the same way and for the same reason: Preferences then only ever
		// writes the config, and there is one direction of travel rather than two
		// places that can disagree about what this editor has agreed to carry.
		// The controller refuses the change while a session is running, which is
		// what keeps the peers from ending up under two different rules.
		m_collab.setSyncLargeAssets(m_editorConfig.CollabSyncLargeAssets);
		m_collab.setMaxAssetMB(m_editorConfig.CollabMaxAssetMB);
		// Same every-frame push (the call is a no-op unless the value changed): the
		// switch in Preferences is live, and turning it off takes the open popups down.
		m_notifications.setPopupsEnabled(m_editorConfig.NotificationPopups);
		// Read when a session starts, so pushing it mid-session moves nothing.
		m_collab.setRelayAddress(m_editorConfig.CollabRelayAddress);
		// Pushed before the collab pump, which is where the session's state
		// settles and is handed over: the project's choice of who keeps its
		// history (Config/ProjectSettings.json, read with the project) then
		// applies to this frame's hand-over.
		{
			const auto& sc = m_projectManager.currentProject().settings.sourceControl;
			m_git.setTeamServer(sc.teamServer(), sc.team, sc.project);
		}
		m_collab.update(nowMs);
		// After the collab pump, so a session that just ended is withdrawn from
		// the team in the same frame, and a join the team server answered starts
		// on a controller that has already settled this frame's state.
		m_team.update(nowMs);
		// After the team pump (its tickets and sc-head events land there) and
		// the collab pump (the session role is this frame's). Files from the
		// team server wait during Play.
		{
			const auto& sc = m_projectManager.currentProject().settings.sourceControl;
			TeamSyncController::Project project;
			project.root       = projectRoot();
			project.teamServer = sc.teamServer();
			project.team       = sc.team;
			project.project    = sc.project;
			// A project about to open gets the team's newest version first (ProjectPreflight):
			// the sync works on its folder, and what it writes needs no reload (nothing is open).
			const bool preflight = ProjectPreflight::teamProject(project);
			for (const std::string& rel : m_teamSync.update(nowMs, project, m_isPlaying))
				if (!preflight) applyTeamSyncFile(rel);
		}

		// ── The MCP bridge ────────────────────────────────────────────────
		// Here, and not elsewhere: after the collaboration pump, so a peer's edit
		// has already landed and an external client reads the same world the
		// humans in the session see; and before EditorUI::render, so whatever a
		// client changed is on screen in the SAME frame rather than one late.
		//
		// Not gated on a project being loaded, on purpose. The listener's
		// lifetime belongs to the editor, not to a scene — a client has to be
		// able to connect and ask what is open before anything is, and get the
		// honest answer that nothing is.
		if (!m_mcpToolsRegistered) setupMcpTools();
		// Pushed every frame rather than tracked across every project switch,
		// scene load and new-scene: the gateway holds a raw pointer, and one path
		// that forgets to update it is a handler writing into a destroyed world.
		// Set here, one line before the tools that read it can run.
		m_commands.setWorld(m_editorWorld.get());
		m_mcp->setPort(static_cast<std::uint16_t>(
			m_mcpEnvPort > 0 ? m_mcpEnvPort : m_editorConfig.McpPort));
		// Pushed every frame, exactly like setLanDiscoveryEnabled above: the
		// Preferences panel then only ever writes the config, and setEnabled
		// ignores a value that has not changed, so this costs nothing.
		m_mcp->setEnabled(m_editorConfig.McpServerEnabled || m_mcpEnvEnabled);
		m_mcp->update(nowMs);
		// After the pump, because it is the pump that notices a client has gone —
		// and a client going is what hands its locks back.
		updateMcpLocks(nowMs);
		// The live-frame witness, beside the pump it exists for: what the
		// viewport drew last frame, with the client cameras the pump admitted
		// before that (the gizmos trail the tool call by a frame, see
		// docs/mcp-scene-screenshot.md §5).
		captureLiveFrameIfAsked();
		// Also after the pump, and for the mirror-image reason: the Tool Status
		// check is finished by a handshake this pump is the one to see.
		pollClaudeProbe();

	// A probe just found git: refresh at once rather than at the next poll. If
	// the project was opened without git, that refresh is what runs the skipped
	// repository detection (GitService), so the panel picks up where it was.
	if (m_gitReopenRepo.exchange(false, std::memory_order_acq_rel) && m_git.gitMissing())
		m_git.requestRefresh();
	// Not gated on a project being loaded: a close still has to be drained.
	m_git.update(nowMs);
	// Reward moment (EditorRewards.h): COMMITTED — no AppContext here, so
	// post(): fired by the next frame's pollBuild.
	if (const int sync = m_git.takeSyncMoment())
		HE::Ed::Rewards::post(HE::Ed::Rewards::Moment::Committed, sync);

		// Out of a session the gate forgets what it saw, so the first pass of the
		// next one runs whatever the epoch says.
		if (m_collab.inSession()) syncStructuralChanges(nowMs);
		else
		{
			// Nobody left to retry for: an entry carried into the next session
			// would only keep its pass running on every frame.
			m_structureGate.reset();
			m_structureUnsendable.clear();
			m_structureUndeletable.clear();
			m_structureReparentPending = false;
		}
		if (m_collab.inSession()) updateAssetCollabSync(nowMs);

		// Landscapes, after the structural diff so a landscape created this frame
		// went out whole first. Entering or leaving a session starts the mirrors
		// over: what was edited before it is in the snapshot the peers got.
		if (m_collab.inSession() != m_terrainSyncLive)
		{
			m_terrainSync.reset();
			m_terrainSyncLive = m_collab.inSession();
			// Same for a closed-tab HC edit still waiting to go out: the next
			// session's peers get it with the snapshot, not as a claim of ours.
			m_collabUntabbedEdits.clear();
		}
		if (m_terrainSyncLive && m_editorWorld)
		{
			m_terrainSync.setExpectEcho(!m_collab.isHost());
			m_terrainSync.collect(*m_editorWorld, nowMs,
				[this](Entity e, const HE::Ed::TerrainSync::Patch& p) {
					return m_collab.publishTerrainPatch(
						static_cast<std::uint32_t>(entt::to_integral(e)), p);
				});
		}

		// Claim the selected entity, so everyone else sees it is being worked on
		// before they click it themselves. The PRIMARY only: a lock is one
		// subject, and the entity the gizmo moves is the one a peer must not
		// edit underneath us.
		if (m_collab.inSession())
		{
			const Entity        selected = m_selection.primary();
			const std::uint64_t subject =
				selected == entt::null
					? 0ull
					: m_collab.subjectFor(static_cast<std::uint32_t>(
						entt::to_integral(selected)));
			m_collab.followSelection(subject);

			// Publish its transform while we hold it. Sending unconditionally is
			// fine — publishTransform drops unchanged values and rate-limits the
			// rest, so a still object costs nothing.
			if (subject != 0 && m_editorWorld &&
			    m_editorWorld->registry().valid(selected))
			{
				if (auto* tc = m_editorWorld->registry()
				                   .try_get<TransformComponent>(selected))
				{
					const float p[3] = { tc->position.x, tc->position.y, tc->position.z };
					const float r[3] = { tc->rotation.x, tc->rotation.y, tc->rotation.z };
					const float s[3] = { tc->scale.x, tc->scale.y, tc->scale.z };

					// Record the change for OUR undo stack before publishing it.
					// The "before" is whatever we last saw for this subject; the
					// first observation only establishes a baseline.
					const float now9[9] = { p[0], p[1], p[2], r[0], r[1], r[2],
					                        s[0], s[1], s[2] };
					if (m_undoBaselineSubject == subject)
					{
						bool changed = false;
						for (int i = 0; i < 9; ++i)
						{
							if (std::fabs(now9[i] - m_undoBaseline[i]) > 0.0005f)
							{ changed = true; break; }
						}
						if (changed)
						{
							m_collabUndo.recordTransform(subject, m_undoBaseline, now9);
							std::memcpy(m_undoBaseline, now9, sizeof(now9));
						}
					}
					else
					{
						m_undoBaselineSubject = subject;
						std::memcpy(m_undoBaseline, now9, sizeof(now9));
					}

					m_collab.publishTransform(subject, p, r, s, nowMs);
				}

				// Everything the transform delta does not cover — mesh, material,
				// light, collider, script, name… Serializing one entity is cheap,
				// and publishComponents hashes the result so an entity that is
				// merely selected rather than edited sends nothing.
				// A landscape's grids stay out (megabytes of base64 per frame);
				// TerrainSync sends them as patches, whoever holds the entity.
				{
					const std::vector<std::uint8_t> comps =
						HE::Ed::TerrainSync::serializeWithoutGrids(*m_editorWorld, selected);
					if (!comps.empty())
					{
						m_collab.publishComponents(
							static_cast<std::uint32_t>(entt::to_integral(selected)),
							comps);
					}
				}
			}
		}

		// Feed the local camera + selection so remote peers can draw them.
		if (m_collab.active())
		{
			const glm::vec3 pos = m_editorCamera.position();
			// The view matrix maps world → camera; a remote peer draws the
			// frustum in world space, so send the inverse rotation.
			const glm::quat rot =
				glm::quat_cast(glm::transpose(glm::mat3(m_editorCamera.viewMatrix())));
			const float p[3] = { pos.x, pos.y, pos.z };
			const float r[4] = { rot.x, rot.y, rot.z, rot.w };

			std::vector<std::uint64_t> selection;
			selection.reserve(m_selection.size());
			for (Entity sel : m_selection.entities())
				selection.push_back(m_collab.subjectFor(static_cast<std::uint32_t>(
					entt::to_integral(sel))));

			m_collab.setLocalPresence(p, r, selection);
		}
	}

	AppContext ctx = makeContext();
	EditorUI::render(ctx, dt);
	saveOpenTabs(); // persists only when the tab set/active index actually changed
	// After the UI, so an edit committed this frame is in the world it reads.
	{
		const auto nowMs = static_cast<std::uint64_t>(
			std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now().time_since_epoch()).count());
		updateAutosave(nowMs);
		// And after the UI for the asset tabs too: a Save pressed this frame has
		// already cleared its tab, so its copy is pruned in the same frame.
		updateAssetAutosave(nowMs, ctx);
	}

	// ── HE_AUTOLOD_BAKE witness (Thema 331 S3/S4) ─────────────────────────────
	// HE_AUTOLOD_BAKE=<out.hescene>:<chain|card|impostor> runs the REAL Generate LODs / Bake
	// Impostor code (AutoLodDialog::run) over every foliage layer of the project's scene the
	// editor just opened, writes the scene to <out.hescene> and quits. The scene is the input
	// of scripts/he_perf_capture.py --scene and of an HE_CAPTURE_FRAME picture, which is how
	// the far level is seen in the editor loop rather than in a synthetic world:
	//   chain     the LOD chain only
	//   card      ...ended on the engine's cross card, drawn with the layer's material
	//   impostor  ...ended on the baked impostor card
	// The project's own files get the sidecars, so point it at a COPY of the project.
	if (const char* ab = std::getenv("HE_AUTOLOD_BAKE"); ab && *ab && m_projectLoaded && m_editorWorld && !m_isPlaying)
	{
		static int s_autoLodBakeWait = 0;
		static bool s_autoLodBakeDone = false;
		if (!s_autoLodBakeDone && ++s_autoLodBakeWait > 30)
		{
			s_autoLodBakeDone = true;
			std::string spec = ab;
			std::string mode = "impostor";
			if (const size_t colon = spec.rfind(':'); colon != std::string::npos && colon > 1)
			{
				mode = spec.substr(colon + 1);
				spec.resize(colon);
			}
			AutoLodDialog::Options o;
			o.foliage       = true;
			o.crossCard     = mode != "chain";
			o.bakeImpostor  = mode == "impostor";
			o.impostorSize  = 1;
			if (const char* sz = std::getenv("HE_AUTOLOD_IMPOSTOR_SIZE"); sz && *sz) o.impostorSize = std::clamp(std::atoi(sz), 0, 2);
			int layers = 0, ok = 0;
			auto& reg = m_editorWorld->registry();
			for (auto e : reg.view<FoliageComponent>())
			{
				const size_t count = reg.get<FoliageComponent>(e).layers.size();
				for (size_t li = 0; li < count; ++li)
				{
					AutoLodDialog::Request req;
					req.kind   = AutoLodDialog::Kind::FoliageLayer;
					req.entity = e;
					req.layer  = static_cast<int>(li);
					const AutoLodDialog::Outcome r = AutoLodDialog::run(ctx, req, o);
					++layers;
					ok += r.ok ? 1 : 0;
					HE_LOG_INFO(Editor, "EditorApplication: HE_AUTOLOD_BAKE %s layer %zu: %s%s", mode.c_str(), li,
						r.ok ? "" : "FAILED ", r.message.c_str());
				}
			}
			SceneSerializer saver;
			const bool saved = saver.save(*m_editorWorld, spec, SerializeFormat::JSON);
			HE_LOG_INFO(Editor, "EditorApplication: HE_AUTOLOD_BAKE %d of %d layer(s) ok, scene %s -> %s",
				ok, layers, saved ? "written" : "NOT written", spec.c_str());
			m_quitConfirmed = true;
			Quit();
		}
	}

	// ── FPS counter ───────────────────────────────────────────────────────
	if (dt > 0.0f)
	{
		m_fpsAccum      += 1.0f / dt;
		m_fpsAccumCount += 1;
		if (m_fpsAccumCount >= 20)
		{
			m_smoothFps     = m_fpsAccum / static_cast<float>(m_fpsAccumCount);
			m_fpsAccum      = 0.0f;
			m_fpsAccumCount = 0;
		}

		m_frametimeHistory[m_fpsHistoryOffset] = dt * 1000.0f; // ms
		m_fpsHistoryOffset = (m_fpsHistoryOffset + 1) % k_fpsHistorySize;
	}

	// ── Frame end: what the session collected ────────────────────────────────
	// Joins, leaves, connects — queued during the pump and delivered here, never
	// from inside a message handler (NetEvents.h).
	dispatchNetEvents();

	// ── Frame end: Bind To (docs/bind-to-variable-binding-plan.md §3.4) ──────
	// The packaged game's line, on uiLive like the rest of the script world:
	// under the editor's pause the bindings stand still with the widget tick,
	// and a single step compares once. Should the game view's UI be collected
	// before this line, the preview shows a bound value one frame after the
	// shipped game does (not measured; the plan §3.4 accepts it).
	if (uiLive && m_gameInstance.runtime().exchangeState() > 0) requestRedraw();

	// ── Frame end: the anti-cheat's responses ────────────────────────────────
	// The same last line the packaged game has, after every script and the UI
	// had their turn (plan §5.3). In preview mode what runs here is log and
	// flag; the kick a policy asked for is dropped, with a line saying so.
	m_antiCheat.flush();
}

void EditorApplication::dispatchNetEvents()
{
	NetGameSession::Event ev;
	while (m_netSession.takeEvent(ev))
		NetEvents::dispatch(ev, &m_gameInstance.runtime(), m_editorWorld.get(),
		                    m_scriptContext.get(), &m_scriptInstances);

	// The packaged game's HTTP drain (GameApplication::dispatchNetEvents), so a
	// request made in Play is answered in Play too.
	for (int ticket = 0; HE::impl::http::takeFinished(ticket);)
		NetEvents::dispatchHttp(ticket, &m_gameInstance.runtime(), m_editorWorld.get(),
		                        m_scriptContext.get(), &m_scriptInstances);

	// The same OnRep drain the packaged game has, in the same place — a handler
	// that works in the preview has to work in the shipped build (plan §6.4).
	if (PropertyReplicator* props = m_netSession.properties())
	{
		PropertyReplicator::Notification rep;
		while (props->takeNotification(rep))
			NetEvents::dispatchRep(rep, &m_gameInstance.runtime(),
			                       m_entityHost.instanceOf(rep.entity),
			                       m_scriptContext.get(), &m_scriptInstances);
	}

	// ── Remote calls, after OnRep and still before the script tick ──
	// The router only QUEUES what arrived (plan §7.2); this is the loop that
	// runs it. Without it every call would pass all four of the host's checks,
	// be accepted, and then sit in the queue forever — the one failure the
	// tests cannot see, because their harness drains it themselves.
	//
	// After OnRep deliberately: a handler triggered from another machine should
	// see the values that arrived in the same frame, not the previous frame's.
	if (RpcRouter* rpc = m_netSession.rpc())
	{
		RpcRouter::Call call;
		while (rpc->takeCall(call))
			NetEvents::dispatchRpc(call, &m_gameInstance.runtime(),
			                       m_entityHost.instanceOf(call.entity),
			                       m_scriptContext.get(), &m_scriptInstances);
	}
}

void EditorApplication::startPlayNetSession()
{
	// Read HERE and not once at project load: the Multiplayer and Anti-Cheat
	// pages save the moment an edit ends, and the next session started is the
	// one that should carry them. A session already running keeps what it began
	// with. Before the plain-Play return: a script's Host Session in a plain
	// Play hosts with the same numbers and the same anti-cheat as Play as Host.
	if (!m_projectManager.currentProject().path.empty())
	{
		m_netSession.setProjectDefaults(m_projectManager.currentProject().settings.multiplayer);
		m_netSession.setProjectAntiCheat(m_projectManager.currentProject().settings.antiCheat);
	}
	if (m_playNetIntent == PlayNetIntent::None) return;
	const PlayNetIntent intent = m_playNetIntent;
	m_playNetIntent = PlayNetIntent::None;   // one click, one attempt

	m_netSession.setWorld(m_editorWorld.get());

	if (intent == PlayNetIntent::Host)
	{
		// The project's Multiplayer page first (plan §8.4): port, seats, LAN
		// announce, tick rate, prediction bounds. A port typed into the menu
		// beats it; nothing else does.
		NetGameSession::HostOptions o = m_netSession.defaultHostOptions();
		if (m_playNetPort > 0) o.port = static_cast<std::uint16_t>(m_playNetPort);
		o.displayName = "Editor Host";
		o.scenePath   = m_currentScenePath;
		// PREVIEW, always, and this is the whole difference from the shipped
		// game's session: reports and events happen, nobody is kicked from a
		// session that is the author's own window, and no telemetry leaves
		// (anti-cheat plan §6.2.6). The editor never configures a telemetry URL
		// either, so there is nowhere for it to go even if it tried.
		o.preview     = true;
		if (!m_netSession.host(o))
		{
			HE_LOG_ERROR(Replication, "Play as Host failed: %s",
			             m_netSession.lastError().c_str());
			return;
		}
		// Shown in the log rather than only in a dialog: the join code is what
		// the second process needs, and a person reading it off the log is how
		// the two-process test is actually run.
		HE_LOG_INFO(Replication, "Play as Host: port %u, join code %s",
		            m_netSession.boundPort(), m_netSession.joinCode().c_str());
		return;
	}

	const std::size_t colon = m_playNetAddress.rfind(':');
	if (colon == std::string::npos || colon + 1 >= m_playNetAddress.size())
	{
		HE_LOG_ERROR(Replication, "Join needs host:port, got '%s'", m_playNetAddress.c_str());
		return;
	}
	NetGameSession::JoinOptions o = m_netSession.defaultJoinOptions();
	o.displayName = "Editor Player";
	o.joinCode    = m_playNetCode;
	if (!m_netSession.joinDirect(m_playNetAddress.substr(0, colon),
	                             static_cast<std::uint16_t>(
	                                 std::atoi(m_playNetAddress.substr(colon + 1).c_str())), o))
		HE_LOG_ERROR(Replication, "Join failed: %s", m_netSession.lastError().c_str());
}

// ─── Headless frame dump ──────────────────────────────────────────────────────
namespace
{
	// Minimal dependency-free 32-bit BGRA, top-down BMP writer. Input is
	// tightly-packed RGBA8, top row first. Used by the validation screenshot
	// path; convert to PNG with `sips` if needed.
	bool writeBMP(const std::string& path, const std::vector<uint8_t>& rgba,
	              uint32_t w, uint32_t h)
	{
		if (rgba.size() < static_cast<size_t>(w) * h * 4) return false;
		std::ofstream out(path, std::ios::binary | std::ios::trunc);
		if (!out.is_open()) return false;

		const uint32_t pixelBytes = w * h * 4;
		const uint32_t fileSize   = 54 + pixelBytes;
		auto u16 = [&](uint16_t v){ out.put(char(v & 0xFF)); out.put(char((v >> 8) & 0xFF)); };
		auto u32 = [&](uint32_t v){ for (int i = 0; i < 4; ++i) out.put(char((v >> (8 * i)) & 0xFF)); };
		auto i32 = [&](int32_t v){ u32(static_cast<uint32_t>(v)); };

		// BITMAPFILEHEADER
		out.put('B'); out.put('M');
		u32(fileSize); u16(0); u16(0); u32(54);
		// BITMAPINFOHEADER
		u32(40); i32(static_cast<int32_t>(w)); i32(-static_cast<int32_t>(h)); // negative = top-down
		u16(1); u16(32); u32(0); u32(pixelBytes); i32(2835); i32(2835); u32(0); u32(0);

		// Pixels: RGBA → BGRA
		for (uint32_t i = 0; i < w * h; ++i)
		{
			const uint8_t* px = &rgba[static_cast<size_t>(i) * 4];
			out.put(char(px[2])); out.put(char(px[1])); out.put(char(px[0])); out.put(char(px[3]));
		}
		return out.good();
	}
}

// ─── Live-frame witness ───────────────────────────────────────────────────────
// The headless dump above captures ONE frame before the main loop, when no
// MCP client can have connected yet — so it can only ever show cameras it
// seeded itself (HE_DUMP_MCPGIZMO). This one captures the RUNNING editor's
// viewport whenever the trigger file appears: an outside driver connects its
// clients over the real bridge, sets their cameras, touches the trigger and
// reads the picture (scripts/he_mcp_multiclient.py --live). The trigger is
// removed AFTER the write, so "trigger gone" means "picture complete" to the
// driver. One stat() per frame, and only when both variables are set.
void EditorApplication::captureLiveFrameIfAsked()
{
	static const char* s_out     = std::getenv("HE_DUMP_LIVE");
	static const char* s_trigger = std::getenv("HE_DUMP_LIVE_TRIGGER");
	if (!s_out || !*s_out || !s_trigger || !*s_trigger) return;
	std::error_code ec;
	if (!std::filesystem::exists(s_trigger, ec)) return;

	IRenderer* r = renderer();
	std::vector<uint8_t> rgba;
	uint32_t w = 0, h = 0;
	const bool ok = r && r->CaptureViewport(rgba, w, h) && w > 0 && h > 0 &&
	                writeBMP(s_out, rgba, w, h);
	std::filesystem::remove(s_trigger, ec);
	if (ok)
	{
		// The numbers a driver needs to tell "no gizmo drawn" from "gizmo
		// outside the picture": the table, the line range OnRender reserved for
		// it in this frame's list, and the viewer the length was scaled to.
		const glm::vec3 eye = m_editorCamera.position();
		HE_LOG_INFO(Editor, "%s",
			("EditorApplication: live frame captured (" + std::to_string(w) + "x" +
			 std::to_string(h) + ", " + std::to_string(m_mcpCameras.all().size()) +
			 " MCP camera(s), gizmo lines [" + std::to_string(m_mcpGizmoLineBegin) + "," +
			 std::to_string(m_mcpGizmoLineEnd) + ") of " +
			 std::to_string(m_lastDebugLines.size()) + ", collaborators " +
			 (ViewportPanel::showFlags().collaborators ? "on" : "off") +
			 ", editor camera " + std::to_string(eye.x) + "/" + std::to_string(eye.y) + "/" +
			 std::to_string(eye.z) + ") → " + s_out).c_str());
	}
	else
		HE_LOG_ERROR(Editor, "%s",
			("EditorApplication: live frame capture failed → " + std::string(s_out)).c_str());
}

// HE_DUMP_SKINTEST's column mesh, posed by the dump's frame loop.
static HE::UUID s_dumpSkinMesh;

// ── The witness scenes of the headless dump ─────────────────────────────────
// Every HE_DUMP_* block that builds a scene for one capture (sky, material,
// water, landscape, lights, …), in the order dumpFrameHeadless ran them inline;
// pulled out of that function unchanged (audit M9). Each is a no-op unless its
// variable is set. Two ids leave it: the material-test material, which the
// preview-path witness reuses, and the landscape layer material, which
// HE_DUMP_LAYEREDIT and the GI refit witness edit after the warmup.

void EditorApplication::buildDumpWitnessScenes(IRenderer* r, HE::UUID& s_matTestId,
                                               HE::UUID& s_layerMatId)
{
	// ── Sky-test capture (HE_DUMP_SKYTEST): aim the camera up at the sky and override
	// the scene environment so a headless dump exercises the sky features (stars /
	// nebula / 3D clouds / contrails) that the default down-looking editor camera and
	// daytime env never show. Env knobs are read from optional vars so several scenes
	// can be captured without rebuilding. No-op unless HE_DUMP_SKYTEST is set.
	if (const char* st = std::getenv("HE_DUMP_SKYTEST"); st && *st && m_editorWorld)
	{
		auto envF = [](const char* k, float d){ const char* v = std::getenv(k); return v && *v ? std::atof(v) : d; };
		// HE_DUMP_NOSKY: exercise the "no Sky entity" path (flat background, no sky pass).
		if (envF("HE_DUMP_NOSKY", 0.0f) > 0.5f)
			m_editorWorld->removeSky();
		// Otherwise make sure there IS a Sky entity to configure — the world/scene may
		// have started empty (only the Game/Simulation templates seed a sky).
		else if (m_editorWorld->environmentEntity() == entt::null)
		{
			m_editorWorld->addSky();
			// addSky() starts new skies on the volumetric fog (step 7); a witness dump keeps
			// the analytic default so HE_DUMP_FOGDENSITY alone stays the pre-existing A/B
			// baseline — HE_DUMP_FOGMODE=1 below opts into the volume.
			if (auto* fresh = m_editorWorld->registry().try_get<EnvironmentComponent>(
			        m_editorWorld->environmentEntity()))
				fresh->fogMode = 0;
		}
		Entity dumpSky = m_editorWorld->environmentEntity();
		if (auto* e = dumpSky == entt::null ? nullptr
		            : m_editorWorld->registry().try_get<EnvironmentComponent>(dumpSky))
		{
			// HE_DUMP_DAYNIGHT=0 switches the cycle off (the sun keeps its fixed default
			// direction, TOD does nothing): the day-night-off side of a shadow A/B.
			e->dayNightCycle  = envF("HE_DUMP_DAYNIGHT", 1.0f) > 0.5f;
			e->timeOfDay      = static_cast<float>(envF("HE_DUMP_TOD", 0.0f));        // 0 = midnight
			e->cloudMode      = static_cast<int>(envF("HE_DUMP_CLOUDMODE", 1.0f));
			e->cloudCoverage  = static_cast<float>(envF("HE_DUMP_COVERAGE", 0.5f));
			e->lowResClouds   = envF("HE_DUMP_LOWRESCLOUDS", 0.0f) > 0.5f;  // diag: exercise the quarter-res cloud reprojection path
			e->contrailAmount = static_cast<float>(envF("HE_DUMP_CONTRAILS", 0.0f));
			e->cirrusAmount   = static_cast<float>(envF("HE_DUMP_CIRRUS", 0.0f));
			e->cirrusSeed     = static_cast<float>(envF("HE_DUMP_CIRRUSSEED", 0.0f));
			e->cloudHeight    = static_cast<float>(envF("HE_DUMP_CLOUDHEIGHT", 200.0f));
			e->cloudDomeHeight = static_cast<float>(envF("HE_DUMP_CLOUDDOMEHEIGHT", 1.0f));
			e->cloudQuality    = static_cast<int>(envF("HE_DUMP_CLOUDQUALITY", static_cast<float>(e->cloudQuality)));   // 0 Low, 1 Medium, 2 High
			e->cloudShadows        = envF("HE_DUMP_CLOUDSHADOWS", e->cloudShadows ? 1.0f : 0.0f) > 0.5f;
			e->cloudShadowStrength = static_cast<float>(envF("HE_DUMP_CLOUDSHADOWSTR", e->cloudShadowStrength));
			e->cloudStyle          = static_cast<int>(envF("HE_DUMP_CLOUDSTYLE", static_cast<float>(e->cloudStyle)));
			e->cloudType           = static_cast<int>(envF("HE_DUMP_CLOUDTYPE", static_cast<float>(e->cloudType)));
			e->cloudInterShadows   = envF("HE_DUMP_INTERSHADOWS", e->cloudInterShadows ? 1.0f : 0.0f) > 0.5f;
			e->cloudEvolution      = static_cast<float>(envF("HE_DUMP_CLOUDEVOLUTION", e->cloudEvolution));
			e->windSpeed           = static_cast<float>(envF("HE_DUMP_WINDSPEED", e->windSpeed));
			e->windDirection       = static_cast<float>(envF("HE_DUMP_WINDDIR", e->windDirection));
			e->nebulaIntensity   = static_cast<float>(envF("HE_DUMP_NEBULA",   e->nebulaIntensity));
			e->nebulaSeed        = static_cast<float>(envF("HE_DUMP_NEBSEED",  e->nebulaSeed));
			e->nebulaCoverage    = static_cast<float>(envF("HE_DUMP_NEBCOVER", e->nebulaCoverage));
			e->nebulaQuality     = static_cast<int>(envF("HE_DUMP_NEBQUALITY", e->nebulaQuality));
			// Nebula colours as "r,g,b" (0..1). The loaded scene carries SERIALIZED colours,
			// so new component defaults never show up in a dump without these overrides.
			auto envV3 = [](const char* k, glm::vec3 d){
				const char* v = std::getenv(k); glm::vec3 c;
				if (v && *v && std::sscanf(v, "%f,%f,%f", &c.x, &c.y, &c.z) == 3) return c;
				return d;
			};
			e->nebulaColor  = envV3("HE_DUMP_NEBCOL1", e->nebulaColor);
			e->nebulaColor2 = envV3("HE_DUMP_NEBCOL2", e->nebulaColor2);
			e->nebulaColor3 = envV3("HE_DUMP_NEBCOL3", e->nebulaColor3);
			e->moonPhase         = static_cast<float>(envF("HE_DUMP_MOONPHASE", e->moonPhase));
			e->milkyWayIntensity = static_cast<float>(envF("HE_DUMP_MILKYWAY", e->milkyWayIntensity));
			e->starSizeVariation = static_cast<float>(envF("HE_DUMP_STARVAR",  e->starSizeVariation));
			e->starDensity       = static_cast<float>(envF("HE_DUMP_STARDENS", e->starDensity));
			e->starSize          = static_cast<float>(envF("HE_DUMP_STARSIZE", e->starSize));
			e->starGlow          = static_cast<float>(envF("HE_DUMP_STARGLOW", e->starGlow));
			e->starTwinkle       = static_cast<float>(envF("HE_DUMP_STARTWINKLE", e->starTwinkle));
			e->auroraIntensity   = static_cast<float>(envF("HE_DUMP_AURORA", e->auroraIntensity));
			e->auroraHeight        = static_cast<float>(envF("HE_DUMP_AURHEIGHT", e->auroraHeight));
			e->auroraFragmentation = static_cast<float>(envF("HE_DUMP_AURFRAG",   e->auroraFragmentation));
			e->rainAmount        = static_cast<float>(envF("HE_DUMP_RAIN",     e->rainAmount));
			// The dump does not tick the weather, so rain alone never wets the ground: the wetness the materials read, directly.
			e->wetness           = static_cast<float>(envF("HE_DUMP_WETNESS",  e->wetness));
			e->godRays           = static_cast<float>(envF("HE_DUMP_GODRAYS", e->godRays));
			e->shootingStars     = static_cast<float>(envF("HE_DUMP_METEORS", e->shootingStars));
			e->lensFlare         = static_cast<float>(envF("HE_DUMP_LENSFLARE", e->lensFlare));
			// Fog (docs/volumetric-fog-plan.md): the analytic knobs plus the volume's, so a
			// mode-0 / mode-1 pair of dumps differs only by FOGMODE. The loaded scene
			// carries serialized values, hence the explicit overrides.
			e->fogDensity        = static_cast<float>(envF("HE_DUMP_FOGDENSITY", e->fogDensity));
			e->fogHeightFalloff  = static_cast<float>(envF("HE_DUMP_FOGFALLOFF", e->fogHeightFalloff));
			e->fogMode           = static_cast<int>(envF("HE_DUMP_FOGMODE", static_cast<float>(e->fogMode)));
			e->fogQuality        = static_cast<int>(envF("HE_DUMP_FOGQUALITY", static_cast<float>(e->fogQuality)));
			e->fogVolumeDistance = static_cast<float>(envF("HE_DUMP_FOGDIST", e->fogVolumeDistance));
			e->fogAnisotropy     = static_cast<float>(envF("HE_DUMP_FOGANISO", e->fogAnisotropy));
			e->fogNoiseAmount    = static_cast<float>(envF("HE_DUMP_FOGNOISE", e->fogNoiseAmount));
			e->fogNoiseScale     = static_cast<float>(envF("HE_DUMP_FOGNOISESCALE", e->fogNoiseScale));
			e->fogBankDensity    = static_cast<float>(envF("HE_DUMP_FOGBANK", e->fogBankDensity));
			e->fogBankBaseY      = static_cast<float>(envF("HE_DUMP_FOGBANKY", e->fogBankBaseY));
			e->fogBankThickness  = static_cast<float>(envF("HE_DUMP_FOGBANKH", e->fogBankThickness));
			e->fogLocalLightScatter = static_cast<float>(envF("HE_DUMP_FOGLIGHTS", e->fogLocalLightScatter));
		}
		// Look slightly up toward the sky from a low vantage. HE_DUMP_YAW rotates the
		// heading (0 = toward -Z, 180 = toward +Z) so e.g. the aurora band can be framed.
		const float pitch = glm::radians(static_cast<float>(envF("HE_DUMP_PITCH", 22.0f)));
		const float yaw   = glm::radians(static_cast<float>(envF("HE_DUMP_YAW", 0.0f)));
		const glm::vec3 fwd(std::sin(yaw) * std::cos(pitch), std::sin(pitch),
		                    -std::cos(yaw) * std::cos(pitch));
		const glm::vec3 camPos(static_cast<float>(envF("HE_DUMP_CAMX", 0.0f)),
		                       static_cast<float>(envF("HE_DUMP_CAMY", 2.0f)),
		                       static_cast<float>(envF("HE_DUMP_CAMZ", 0.0f)));
		m_editorCamera.setOrientation(camPos, fwd);
		// HE_DUMP_ORTHO=1: the same pose without a lens (the ortho height follows
		// HE_DUMP_ORTHOPIVOT, the pivot distance the height is derived from);
		// HE_DUMP_VIEW=top|bottom|front|back|left|right: one of the axis presets
		// instead, swung around the pivot that distance ahead of camPos. Pairs
		// with DOFTEST (cubes at 3..48 m) — in ortho they must all be the same size.
		if (const char* v = std::getenv("HE_DUMP_VIEW"); v && *v)
		{
			const std::string_view name(v);
			using VP = EditorCamera::ViewPreset;
			const VP preset = name == "top"    ? VP::Top    : name == "bottom" ? VP::Bottom
			                : name == "front"  ? VP::Front  : name == "back"   ? VP::Back
			                : name == "left"   ? VP::Left   : name == "right"  ? VP::Right
			                : VP::Perspective;
			m_editorCamera.restoreView(camPos, m_editorCamera.yaw(), m_editorCamera.pitch(),
			                           envF("HE_DUMP_ORTHOPIVOT", 12.0f));
			m_editorCamera.applyPreset(preset);
		}
		else if (envF("HE_DUMP_ORTHO", 0.0f) > 0.5f)
		{
			m_editorCamera.restoreView(camPos, m_editorCamera.yaw(), m_editorCamera.pitch(),
			                           envF("HE_DUMP_ORTHOPIVOT", 12.0f));
			m_editorCamera.setOrthographic(true);
		}
		else
		{
			// Explicitly a lens: the projection is persisted with the camera view
			// (EditorCamOrtho), so an ortho dump would otherwise leak into every
			// later "perspective" shot from the same config.
			m_editorCamera.setOrthographic(false);
		}
		r->SetEditorCamera(m_editorCamera.makeOverride());
	}

	// ── Material asset→pixel proof (HE_DUMP_MATERIALTEST): put a real entity in the
	// scene whose MaterialAsset carries a custom shader, so the NORMAL render path
	// (extractor → RenderObject.materialAssetId → ResolveMaterialShader → cross-compiled
	// pipeline) draws it — witnessing the full asset→pixel path, not just an inline demo.
	if (const char* mt = std::getenv("HE_DUMP_MATERIALTEST"); mt && *mt && m_editorWorld)
	{
		MaterialAsset mat;
		mat.type = HE::AssetType::Material;
		mat.name = "MatTest";
		mat.baseColor[0] = 0.2f; mat.baseColor[1] = 0.8f; mat.baseColor[2] = 0.3f;
		// M3 witness: author the material as a NODE GRAPH (the same authoring model the
		// editor tab edits), then generate the shader from it — so the screenshot proves
		// graph → codegen → cross-compile → pixels, not a hand-written fragment.
		// Graph: lerp(orange, blue, fresnel) → lit BaseColor; sin(time) → Metallic.
		{
			HE::MaterialGraph g;
			if (std::string(mt) == "noisecube")
			{
				// Auto-UV witness: the user's exact graph — UV → FBM → (colour ×) → BaseColor
				// on a cube WITHOUT texture coords. Without generated UVs this is solid black
				// (vUV = 0 → heFbm(0) = 0); with box-projection UVs it mottles per face.
				const int out = g.addNode(HE::MatNodeType::Output);
				const int col = g.addNode(HE::MatNodeType::ConstColor);
				g.findNode(col)->p[0] = 0.85f; g.findNode(col)->p[1] = 0.30f; g.findNode(col)->p[2] = 0.20f;
				const int uv  = g.addNode(HE::MatNodeType::UV);
				const int fbm = g.addNode(HE::MatNodeType::Fbm);
				g.findNode(fbm)->p[0] = 8.0f;
				const int mul = g.addNode(HE::MatNodeType::Multiply);
				g.connect(uv,  0, fbm, 0);
				g.connect(col, 0, mul, 0);
				g.connect(fbm, 0, mul, 1);
				g.connect(mul, 0, out, 0);
			}
			else if (std::string(mt) == "translucent")
			{
				// Translucent blend witness: constant 0.45 opacity → the sphere must be
				// see-through (sorted blend pass with the material's OWN pipeline).
				const int out = g.addNode(HE::MatNodeType::Output);
				g.findNode(out)->p[1] = 2.0f; // Translucent
				const int col = g.addNode(HE::MatNodeType::ConstColor);
				g.findNode(col)->p[0] = 0.9f; g.findNode(col)->p[1] = 0.5f; g.findNode(col)->p[2] = 0.1f;
				const int op  = g.addNode(HE::MatNodeType::ConstFloat);
				g.findNode(op)->p[0] = 0.45f;
				g.connect(col, 0, out, 0);
				g.connect(op,  0, out, 4); // Opacity
			}
			else if (std::string(mt) == "masked")
			{
				// Masked blend witness: a checkerboard mask discards half the sphere's
				// fragments — hard-edged holes, still in the opaque pass.
				const int out = g.addNode(HE::MatNodeType::Output);
				g.findNode(out)->p[1] = 1.0f; // Masked
				g.findNode(out)->p[2] = 0.5f; // cutoff
				const int col = g.addNode(HE::MatNodeType::ConstColor);
				g.findNode(col)->p[0] = 0.85f; g.findNode(col)->p[1] = 0.25f; g.findNode(col)->p[2] = 0.2f;
				const int chk = g.addNode(HE::MatNodeType::Checker); // UV falls back to vUV
				g.connect(col, 0, out, 0);
				g.connect(chk, 0, out, 4); // OpacityMask
			}
			else if (std::string(mt) == "worldchecker" || std::string(mt) == "worldcheckersum")
			{
				// World-position precision witness for Checker and Sine (Thema 357): 5 cm squares and 6 cm stripes
				// laid over the world. With HE_DUMP_MATTESTPOS far out along X the squares' edges stay clean;
				// "worldcheckersum" sends the position through a Lerp first, which reads the rounded sum: the
				// same pattern the way it drew before, as the control in the same binary.
				const int out   = g.addNode(HE::MatNodeType::Output);
				const int wp    = g.addNode(HE::MatNodeType::WorldPos);
				int pos = wp;
				if (std::string(mt) == "worldcheckersum")
				{
					pos = g.addNode(HE::MatNodeType::Lerp);
					g.connect(wp, 0, pos, 0);
					g.connect(wp, 0, pos, 1);
				}
				const int split = g.addNode(HE::MatNodeType::SplitRGBA);
				const int xy    = g.addNode(HE::MatNodeType::CombineRGBA);
				const int scale = g.addNode(HE::MatNodeType::ConstFloat);
				g.findNode(scale)->p[0] = 20.0f;
				const int chk   = g.addNode(HE::MatNodeType::Checker);
				const int freq  = g.addNode(HE::MatNodeType::ConstFloat);
				g.findNode(freq)->p[0] = 100.0f;   // radians a metre: a stripe every 6.3 cm
				const int dim   = g.addNode(HE::MatNodeType::ConstFloat);
				g.findNode(dim)->p[0] = 0.3f;
				const int glow  = g.addNode(HE::MatNodeType::Multiply);
				const int phase = g.addNode(HE::MatNodeType::Multiply);
				const int sn    = g.addNode(HE::MatNodeType::Sine);
				g.connect(pos, 0, split, 0);
				g.connect(split, 0, xy, 0);
				g.connect(split, 1, xy, 1);
				g.connect(xy, 0, chk, 0);
				g.connect(scale, 0, chk, 1);
				g.connect(pos, 0, phase, 0);
				g.connect(freq, 0, phase, 1);
				g.connect(phase, 0, sn, 0);
				g.connect(chk, 0, out, 0);   // BaseColor: the squares
				g.connect(sn, 0, glow, 0);
				g.connect(dim, 0, glow, 1);
				g.connect(glow, 0, out, 4);  // Emissive: the stripes along X, dim enough to leave the squares readable
			}
			else if (std::string(mt) == "wind")
			{
				// Foliage-wind witness (Thema 80): Wind Sway on WPO with a large Amount,
				// so the upper half of the sphere (Bend Height 1 → the pos.y branch)
				// leans with the environment wind. The offset scales with the wind
				// strength the renderer writes into the lighting prefix, so two shots
				// at different HE_SKY_TIME only differ if that strength reaches the
				// VERTEX stage; the same time twice is the noise floor.
				const int out  = g.addNode(HE::MatNodeType::Output);
				const int col  = g.addNode(HE::MatNodeType::ConstColor);
				g.findNode(col)->p[0] = 0.3f; g.findNode(col)->p[1] = 0.75f; g.findNode(col)->p[2] = 0.35f;
				g.connect(col, 0, out, HE::kMatOutputBaseColorPin);
				const int sway = g.addNode(HE::MatNodeType::WindSway);
				const int amt  = g.addNode(HE::MatNodeType::ConstFloat);
				g.findNode(amt)->p[0] = 0.6f;
				g.connect(amt,  0, sway, 0);
				g.connect(sway, 0, out, HE::kMatOutputWPOPin);
			}
			else if (std::string(mt) == "wpo")
			{
				// WPO witness: sin(worldPos.y * 8) * 0.35 offsets X → a wavy sphere.
				// The offset happens in the VERTEX stage (graph-generated custom VS).
				const int out = g.addNode(HE::MatNodeType::Output);
				const int col = g.addNode(HE::MatNodeType::ConstColor);
				g.findNode(col)->p[0] = 0.3f; g.findNode(col)->p[1] = 0.75f; g.findNode(col)->p[2] = 0.35f;
				g.connect(col, 0, out, 0);
				const int wp   = g.addNode(HE::MatNodeType::WorldPos);
				const int spl  = g.addNode(HE::MatNodeType::SplitRGBA);
				const int freq = g.addNode(HE::MatNodeType::ConstFloat);
				g.findNode(freq)->p[0] = 8.0f;
				const int m1   = g.addNode(HE::MatNodeType::Multiply);
				const int sn   = g.addNode(HE::MatNodeType::Sine);
				const int amp  = g.addNode(HE::MatNodeType::ConstFloat);
				g.findNode(amp)->p[0] = 0.35f;
				const int m2   = g.addNode(HE::MatNodeType::Multiply);
				const int cmb  = g.addNode(HE::MatNodeType::Combine3);
				g.connect(wp,   0, spl, 0); // worldPos → split (G = y)
				g.connect(spl,  1, m1,  0);
				g.connect(freq, 0, m1,  1);
				g.connect(m1,   0, sn,  0);
				g.connect(sn,   0, m2,  0);
				g.connect(amp,  0, m2,  1);
				g.connect(m2,   0, cmb, 0); // offset in X
				g.connect(cmb,  0, out, 6); // WPO
			}
			else if (std::string(mt) == "switchon" || std::string(mt) == "switchoff")
			{
				// Static-switch permutation witness: same graph, two baked permutations.
				// ON → red branch only, OFF → blue branch only (the other is culled).
				const int out = g.addNode(HE::MatNodeType::Output);
				const int sw  = g.addNode(HE::MatNodeType::StaticSwitch);
				g.findNode(sw)->s = "UseRed";
				g.findNode(sw)->p[0] = std::string(mt) == "switchon" ? 1.0f : 0.0f;
				const int red = g.addNode(HE::MatNodeType::ConstColor);
				g.findNode(red)->p[0] = 0.9f; g.findNode(red)->p[1] = 0.1f; g.findNode(red)->p[2] = 0.1f;
				const int blu = g.addNode(HE::MatNodeType::ConstColor);
				g.findNode(blu)->p[0] = 0.1f; g.findNode(blu)->p[1] = 0.2f; g.findNode(blu)->p[2] = 0.9f;
				g.connect(red, 0, sw, 0);
				g.connect(blu, 0, sw, 1);
				g.connect(sw,  0, out, 0);
			}
			else if (std::string(mt) == "chrome" || std::string(mt) == "matte")
			{
				// Sky-cube / AO witness (Thema 149): no animation, no params — only
				// what heLitP takes from the environment. chrome = metallic 1,
				// roughness 0.05: a mirror ball, the sky cube (heSkyEnv) read along
				// the reflection, so a mis-oriented cube face shows as a broken or
				// rotated horizon. matte = metallic 0, roughness 0.9: the diffuse
				// sky ambient, which heAO darkens where the ball meets the floor.
				const bool chrome = std::string(mt) == "chrome";
				const int out = g.addNode(HE::MatNodeType::Output);
				const int col = g.addNode(HE::MatNodeType::ConstColor);
				g.findNode(col)->p[0] = g.findNode(col)->p[1] = g.findNode(col)->p[2] = chrome ? 0.95f : 0.8f;
				const int met = g.addNode(HE::MatNodeType::ConstFloat);
				g.findNode(met)->p[0] = chrome ? 1.0f : 0.0f;
				const int rgh = g.addNode(HE::MatNodeType::ConstFloat);
				g.findNode(rgh)->p[0] = chrome ? 0.05f : 0.9f;
				g.connect(col, 0, out, HE::kMatOutputBaseColorPin);
				g.connect(met, 0, out, HE::kMatOutputMetallicPin);
				g.connect(rgh, 0, out, HE::kMatOutputRoughnessPin);
			}
			else if (std::string(mt) == "displace")
			{
				// Displacement witness (Thema 207): a lit sphere, value noise × height on
				// the Displacement pin — tessellated where the backend can (GL 4.0+).
				// HE_DUMP_DISPHEIGHT = metres (default 0.4), HE_DUMP_DISPPIN=0 leaves the
				// pin unconnected (the A/B reference), HE_DUMP_DISPFACTOR = maxFactor
				// (1 adds no vertices, so height 0 must match the reference bit for bit).
				const char* hEnv = std::getenv("HE_DUMP_DISPHEIGHT");
				const char* pEnv = std::getenv("HE_DUMP_DISPPIN");
				const char* fEnv = std::getenv("HE_DUMP_DISPFACTOR");
				const int out = g.addNode(HE::MatNodeType::Output);
				const int col = g.addNode(HE::MatNodeType::ConstColor);
				g.findNode(col)->p[0] = 0.80f; g.findNode(col)->p[1] = 0.72f; g.findNode(col)->p[2] = 0.62f;
				const int rgh = g.addNode(HE::MatNodeType::ConstFloat);
				g.findNode(rgh)->p[0] = 0.6f;
				g.connect(col, 0, out, HE::kMatOutputBaseColorPin);
				g.connect(rgh, 0, out, HE::kMatOutputRoughnessPin);
				// Noise over WORLD xy, not uv: the sphere's uv seam duplicates its vertices,
				// and a height that differs across the seam would tear it open.
				const int wpos  = g.addNode(HE::MatNodeType::WorldPos);
				const int noise = g.addNode(HE::MatNodeType::ValueNoise);
				const int scale = g.addNode(HE::MatNodeType::ConstFloat);
				g.findNode(scale)->p[0] = 2.0f;
				g.connect(wpos, 0, noise, 0);
				const int amp = g.addNode(HE::MatNodeType::ConstFloat);
				g.findNode(amp)->p[0] = (hEnv && *hEnv) ? static_cast<float>(std::atof(hEnv)) : 0.4f;
				const int mul = g.addNode(HE::MatNodeType::Multiply);
				g.connect(scale, 0, noise, 1);
				g.connect(noise, 0, mul, 0);
				g.connect(amp, 0, mul, 1);
				// HE_DUMP_DISPCONST = metres: a constant height instead of the noise (the
				// sphere just grows), which takes the noise's own arithmetic out of a
				// cross-backend comparison.
				const char* cEnv = std::getenv("HE_DUMP_DISPCONST");
				int height = mul;
				if (cEnv && *cEnv)
				{
					height = g.addNode(HE::MatNodeType::ConstFloat);
					g.findNode(height)->p[0] = static_cast<float>(std::atof(cEnv));
				}
				if (!(pEnv && std::string(pEnv) == "0"))
					g.connect(height, 0, out, HE::kMatOutputDisplacementPin);
				HE::MatTessSettings& t = g.findNode(out)->tess;
				t.maxFactor = (fEnv && *fEnv) ? static_cast<float>(std::atof(fEnv)) : 16.0f;
				t.fadeNear = 20.0f; t.fadeFar = 60.0f; t.maxDisplacement = 1.0f;
			}
			else if (std::string(mt) == "noise")
			{
				// v6 witness: colour × Noise Texture → mottled ("fleckig") BaseColor.
				const int out = g.addNode(HE::MatNodeType::Output);
				const int col = g.addNode(HE::MatNodeType::ConstColor);
				g.findNode(col)->p[0] = 0.85f; g.findNode(col)->p[1] = 0.30f; g.findNode(col)->p[2] = 0.20f;
				const int tex = g.addNode(HE::MatNodeType::NoiseTexture);
				g.findNode(tex)->p[0] = 10.0f; // Scale — fine speckle, obvious in a capture
				const int mul = g.addNode(HE::MatNodeType::Multiply);
				g.connect(col, 0, mul, 0);
				g.connect(tex, 0, mul, 1);
				g.connect(mul, 0, out, 0); // BaseColor
			}
			else
			{
			const int out  = g.addNode(HE::MatNodeType::Output);
			// Base color as a NAMED PARAM → exercises the HeParams uniform path (the value
			// reaches the shader through the UBO upload, not as a baked constant).
			const int a    = g.addNode(HE::MatNodeType::ParamColor);
			g.findNode(a)->s = "BaseTint";
			g.findNode(a)->p[0] = 0.95f; g.findNode(a)->p[1] = 0.42f; g.findNode(a)->p[2] = 0.18f;
			const int b    = g.addNode(HE::MatNodeType::ConstColor);
			g.findNode(b)->p[0] = 0.10f; g.findNode(b)->p[1] = 0.35f; g.findNode(b)->p[2] = 0.85f;
			const int fres = g.addNode(HE::MatNodeType::Fresnel);
			g.findNode(fres)->p[0] = 1.2f; // wide rim so the effect is obvious in captures
			const int lerp = g.addNode(HE::MatNodeType::Lerp);
			const int time = g.addNode(HE::MatNodeType::Time);
			const int sine = g.addNode(HE::MatNodeType::Sine);
			g.connect(a,    0, lerp, 0);
			g.connect(b,    0, lerp, 1);
			g.connect(fres, 0, lerp, 2);
			g.connect(lerp, 0, out,  0); // BaseColor
			g.connect(time, 0, sine, 0);
			g.connect(sine, 0, out,  1); // Metallic
			}
			mat.nodeGraphJson = HE::materialGraphToJson(g);
			const HE::MatShaderGen gen = HE::generateFragment(g);
			mat.customShaderFragGlsl = gen.glsl;
			mat.customShaderGBufGlsl = gen.glslGBuffer;
			mat.customShaderVertGlsl = gen.vertexBody; // WPO vertex body (if the graph uses it)
			mat.customShaderDispGlsl = gen.displacementBody;
			mat.blendMode            = gen.blendMode;
			mat.domain               = gen.domain;
			for (const auto& slot : gen.params)
			{
				mat.shaderParamData.insert(mat.shaderParamData.end(),
				                           slot.value, slot.value + 4);
				mat.graphParamNames.push_back(slot.name); // runtime setMaterialParam by name
				mat.graphParamTypes.push_back(static_cast<uint8_t>(slot.kind));
			}

			// Witness the PRECOMPILED path (HE_DUMP_MATPRECOMPILE): bake per-backend
			// shader variants into the material NOW, exactly as the exporter would, so
			// the renderer takes the getOrBuild*(precompiled) branch instead of cross-
			// compiling at draw time. A capture matching the non-baked run proves the
			// baked path renders identically — including the clustered twin (Thema
			// 117), which the renderer picks whenever it clusters itself.
			if (const char* pc = std::getenv("HE_DUMP_MATPRECOMPILE"); pc && *pc)
			{
				HE::MaterialShaderLibrary lib;
				auto bake = [&](HE::RendererBackend rb) {
					MaterialShaderVariant var;
					std::string error;
					std::vector<std::string> warnings;
					if (HE::bakeMaterialShaderVariant(lib, rb, gen.glsl, gen.vertexBody,
					                                  var, error, warnings))
						mat.precompiledShaders.push_back(std::move(var));
					for (const std::string& w : warnings)
						HE_LOG_WARN(Editor, "%s", ("EditorApplication: HE_DUMP_MATPRECOMPILE: " + w).c_str());
				};
				bake(HE::RendererBackend::OpenGL);
				bake(HE::RendererBackend::Metal);
				HE_LOG_INFO(Editor, "%s",
					"EditorApplication: HE_DUMP_MATPRECOMPILE baked precompiled shader variants");
			}
		}
		// HE_DUMP_MATTESTASSET = content path: the sphere wears a material FILE instead
		// of the inline graph above — e.g. the shipped Engine/Materials/DisplacementDemo
		// (Thema 207), so the capture is of what a project gets, not of a look-alike.
		// HE_DUMP_DISPPIN=0 drops its displacement body, which is what an unconnected
		// pin generates (the fragment does not change with the pin).
		HE::UUID matId{};
		if (const char* ma = std::getenv("HE_DUMP_MATTESTASSET"); ma && *ma)
		{
			matId = contentManager().loadAsset(ma);
			MaterialAsset* fileMat = contentManager().getMaterialMutable(matId);
			if (fileMat)
			{
				if (const char* pEnv = std::getenv("HE_DUMP_DISPPIN"); pEnv && std::string(pEnv) == "0")
					fileMat->customShaderDispGlsl.clear();
				HE_LOG_INFO(Editor, "%s", ("EditorApplication: HE_DUMP_MATTESTASSET '" + std::string(ma) +
				                           "' on the test sphere" +
				                           (fileMat->customShaderDispGlsl.empty() ? "" : " (displaced)")).c_str());
			}
			else
				HE_LOG_WARN(Editor, "%s", ("EditorApplication: HE_DUMP_MATTESTASSET '" + std::string(ma) +
				                           "' is not a material").c_str());
		}
		if (!contentManager().getMaterial(matId))
			matId = contentManager().registerMaterial(std::move(mat));
		s_matTestId = matId;

		// Witness the runtime scripting param path (HE_DUMP_SETPARAM="Name,r,g,b"):
		// set a named graph parameter BY NAME exactly as a script's
		// Engine.Rendering.Material.setParam would, so the capture reflects the override
		// (the harness graph exposes ParamColor "BaseTint").
		if (const char* sp = std::getenv("HE_DUMP_SETPARAM"); sp && *sp)
		{
			std::string s(sp); std::string name; float rgb[3] = { 0, 0, 0 };
			const size_t c0 = s.find(',');
			if (c0 != std::string::npos)
			{
				name = s.substr(0, c0);
				std::sscanf(s.c_str() + c0 + 1, "%f,%f,%f", &rgb[0], &rgb[1], &rgb[2]);
				const float v[4] = { rgb[0], rgb[1], rgb[2], 0.0f };
				const bool ok = contentManager().setMaterialParam(matId, name, v, 4);
				HE_LOG_INFO(Editor, "%s", ok
					? ("EditorApplication: HE_DUMP_SETPARAM set '" + name + "' at runtime").c_str()
					: ("EditorApplication: HE_DUMP_SETPARAM param '" + name + "' not found").c_str());
			}
		}

		// Test mesh (SoA loose asset). Default: a procedural UV sphere (curved surface shows
		// per-normal shading). MATERIALTEST=noisecube: a UNIT CUBE with UVs all (0,0) — i.e.
		// a mesh WITHOUT real UVs — to reproduce the "Noise Texture on a cube is black" case
		// (UV noise collapses at vUV=0; world-space noise must still mottle it).
		StaticMeshAsset sphere;
		sphere.type = HE::AssetType::StaticMesh;
		const bool cubeMesh = (std::string(mt) == "noisecube");
		sphere.name = cubeMesh ? "MatTestCube" : "MatTestSphere";
		if (cubeMesh)
		{
			const float h = 2.0f;
			const glm::vec3 fn[6] = {{0,0,1},{0,0,-1},{1,0,0},{-1,0,0},{0,1,0},{0,-1,0}};
			const glm::vec3 fq[6][4] = {
				{{-h,-h, h},{ h,-h, h},{ h, h, h},{-h, h, h}}, // +Z
				{{ h,-h,-h},{-h,-h,-h},{-h, h,-h},{ h, h,-h}}, // -Z
				{{ h,-h, h},{ h,-h,-h},{ h, h,-h},{ h, h, h}}, // +X
				{{-h,-h,-h},{-h,-h, h},{-h, h, h},{-h, h,-h}}, // -X
				{{-h, h, h},{ h, h, h},{ h, h,-h},{-h, h,-h}}, // +Y
				{{-h,-h,-h},{ h,-h,-h},{ h,-h, h},{-h,-h, h}}, // -Y
			};
			for (int f = 0; f < 6; ++f)
			{
				const uint32_t base = (uint32_t)(sphere.vertices.size() / 3);
				for (int k = 0; k < 4; ++k)
				{
					sphere.vertices.insert(sphere.vertices.end(), { fq[f][k].x, fq[f][k].y, fq[f][k].z });
					sphere.normals.insert(sphere.normals.end(),   { fn[f].x, fn[f].y, fn[f].z });
					// NO uvs on purpose → exercises ContentManager's box-projection UV
					// fallback (the real default cube also ships without texture coords).
				}
				sphere.indices.insert(sphere.indices.end(),
					{ base, base + 1, base + 2, base, base + 2, base + 3 });
			}
		}
		else
		{
			const int segU = 48, segV = 24; const float radius = 2.5f;
			const float kPi = glm::pi<float>();
			for (int y = 0; y <= segV; ++y)
			{
				const float v = (float)y / segV, phi = v * kPi;
				for (int x = 0; x <= segU; ++x)
				{
					const float uu = (float)x / segU, th = uu * 2.0f * kPi;
					const glm::vec3 n(std::sin(phi) * std::cos(th), std::cos(phi), std::sin(phi) * std::sin(th));
					const glm::vec3 p = n * radius;
					sphere.vertices.insert(sphere.vertices.end(), { p.x, p.y, p.z });
					sphere.normals.insert(sphere.normals.end(),   { n.x, n.y, n.z });
					sphere.uvs.insert(sphere.uvs.end(),           { uu, v });
				}
			}
			for (int y = 0; y < segV; ++y)
				for (int x = 0; x < segU; ++x)
				{
					const uint32_t a = y * (segU + 1) + x, b = a + segU + 1;
					sphere.indices.insert(sphere.indices.end(), { a, b, a + 1, a + 1, b, b + 1 });
				}
		}
		const HE::UUID meshId = contentManager().registerStaticMesh(std::move(sphere));

		auto& reg = m_editorWorld->registry();
		auto  e   = m_editorWorld->createEntity("MatTestSphere");
		// Camera forward from public yaw/pitch (EditorCamera::forward is private) — same
		// convention: yaw=0,pitch=0 looks down -Z; +pitch up; +yaw right.
		const float cp = std::cos(m_editorCamera.pitch()), sp = std::sin(m_editorCamera.pitch());
		const float cy = std::cos(m_editorCamera.yaw()),   sy = std::sin(m_editorCamera.yaw());
		const glm::vec3 camFwd(cp * sy, sp, -cp * cy);
		TransformComponent tc;
		tc.position = m_editorCamera.position() + camFwd * 8.0f;
		// HE_DUMP_MATTESTPOS="x,y,z": a fixed world position instead — e.g. resting
		// on the HE_DUMP_SSRTEST floor (top at y = 0, sphere radius 2.5).
		if (const char* mp = std::getenv("HE_DUMP_MATTESTPOS"); mp && *mp)
		{
			glm::vec3 p(0.0f);
			if (std::sscanf(mp, "%f,%f,%f", &p.x, &p.y, &p.z) == 3) tc.position = p;
		}
		reg.emplace<TransformComponent>(e, tc);
		reg.emplace<MeshComponent>(e, MeshComponent{ meshId });
		MaterialComponent mc{ matId };
		// Witness the PER-ENTITY override path (HE_DUMP_ENTITYPARAM="Name,r,g,b"): the
		// shared material is untouched — the value rides on this entity's component and
		// is merged by the extractor into the DrawCall's HeParams block.
		if (const char* ep = std::getenv("HE_DUMP_ENTITYPARAM"); ep && *ep)
		{
			std::string s(ep); const size_t c0 = s.find(',');
			if (c0 != std::string::npos)
			{
				MaterialParamOverride ov; ov.name = s.substr(0, c0);
				std::sscanf(s.c_str() + c0 + 1, "%f,%f,%f", &ov.value[0], &ov.value[1], &ov.value[2]);
				mc.paramOverrides.push_back(ov);
				HE_LOG_INFO(Editor, "%s",
					("EditorApplication: HE_DUMP_ENTITYPARAM override '" + ov.name + "' on entity").c_str());
			}
		}
		reg.emplace<MaterialComponent>(e, mc);
		HE_LOG_INFO(Editor, "%s",
			"EditorApplication: HE_DUMP_MATERIALTEST sphere with custom-shader material added");

		// Shadow-reception witness (HE_DUMP_MATOCCLUDER=1): park a flat default-cube
		// slab directly ABOVE the test sphere. With a high sun, the sphere — shaded
		// by its GRAPH material (heLitP) — must visibly darken versus a run without
		// this flag, proving graph materials receive occlusion (GI mask when GI is
		// on, CSM fallback when it is off). Same A/B idea as the sky knobs.
		if (const char* oc = std::getenv("HE_DUMP_MATOCCLUDER"); oc && *oc)
		{
			auto occ = m_editorWorld->createEntity("MatTestOccluder");
			TransformComponent otc;
			otc.position = tc.position + glm::vec3(3.0f, 6.0f, 0.0f);
			otc.scale    = glm::vec3(12.0f, 0.25f, 12.0f);
			reg.emplace<TransformComponent>(occ, otc);
			reg.emplace<MeshComponent>(occ, MeshComponent{ HE::kDefaultCubeMeshId });
			// Control receiver: an identical sphere WITHOUT the graph material —
			// the built-in PBR path. If this one darkens under the slab and the
			// graph sphere does not, the defect is in the material preamble; if
			// neither darkens, the GI mask / CSM itself is wrong in this scene.
			auto ctl = m_editorWorld->createEntity("MatTestBuiltinSphere");
			TransformComponent btc = tc;
			btc.position = tc.position + glm::vec3(6.0f, 0.0f, 0.0f);
			reg.emplace<TransformComponent>(ctl, btc);
			reg.emplace<MeshComponent>(ctl, MeshComponent{ meshId });
			HE_LOG_INFO(Editor, "%s",
				"EditorApplication: HE_DUMP_MATOCCLUDER slab + built-in control sphere added");
		}

		// Colour-bleed witness (HE_DUMP_GIBLEED=1|2): a tall cube RIGHT next to
		// the test sphere — saturated red (1) vs neutral grey (2). With GI on,
		// the multi-bounce probe feedback must tint the sphere's cube-facing
		// side red in the "1" shot; the "2" shot is the geometry-identical
		// control, so the A/B diff isolates pure bounce colour.
		if (const char* bl = std::getenv("HE_DUMP_GIBLEED"); bl && *bl)
		{
			MaterialAsset wallMat;
			wallMat.type = HE::AssetType::Material;
			wallMat.name = "GIBleedWall";
			// "1"/"2": red/grey floor under the BUILT-IN receiver sphere.
			// "3"/"4": the same pair, but the floor sits under the GRAPH-material
			// sphere — the only way to measure whether heLitP itself consumes the
			// probe field (it does since the DDGI port; before that the graph
			// sphere was deliberately excluded from this witness).
			const std::string blMode(bl);
			const bool red      = (blMode != "2" && blMode != "4");
			const bool underMat = (blMode == "3" || blMode == "4");
			const float bleedX  = underMat ? 0.0f : 6.0f;
			wallMat.baseColor[0] = red ? 1.0f : 0.5f;
			wallMat.baseColor[1] = red ? 0.05f : 0.5f;
			wallMat.baseColor[2] = red ? 0.05f : 0.5f;
			const HE::UUID wallMatId = contentManager().registerMaterial(std::move(wallMat));
			// A FLOOR slab, not a wall: at the noon sun of the standard capture a
			// vertical wall's sphere-facing side has ndl≈0 — nothing to reflect.
			// A fully sunlit red floor bounces onto the sphere's underside.
			auto wall = m_editorWorld->createEntity("GIBleedWall");
			TransformComponent wtc;
			wtc.position = tc.position + glm::vec3(bleedX, -4.5f, 0.0f);
			wtc.scale    = glm::vec3(12.0f, 0.5f, 12.0f);
			reg.emplace<TransformComponent>(wall, wtc);
			reg.emplace<MeshComponent>(wall, MeshComponent{ HE::kDefaultCubeMeshId });
			reg.emplace<MaterialComponent>(wall, MaterialComponent{ wallMatId });
			// Built-in receiver sphere next to the wall — kept as the reference
			// surface for the "1"/"2" pair. In the "3"/"4" pair the floor is under
			// the GRAPH sphere instead and the receiver is omitted, so nothing
			// else can contribute bounce to the measured region.
			if (!underMat)
			{
				auto rcv = m_editorWorld->createEntity("GIBleedReceiver");
				TransformComponent rtc = tc;
				rtc.position = tc.position + glm::vec3(6.0f, 0.0f, 0.0f);
				reg.emplace<TransformComponent>(rcv, rtc);
				reg.emplace<MeshComponent>(rcv, MeshComponent{ meshId });
			}
			HE_LOG_INFO(Editor, "%s", red
				? "EditorApplication: HE_DUMP_GIBLEED red wall added"
				: "EditorApplication: HE_DUMP_GIBLEED grey control wall added");
		}
	}

	// ── Mesh-section witness (HE_DUMP_SECTIONTEST=1): ONE sphere mesh whose
	// index buffer is split into three material slots (MeshSection table, as
	// the glTF importer writes it), each slot pointing at its own flat-colour
	// material by baked UUID, and NO MaterialComponent on the entity. The
	// capture must show the sphere in three bands — red top, green middle,
	// blue bottom — which is only possible if the extractor resolved the slots,
	// GeometryPass expanded them and the backend drew each slot's index range
	// with that slot's material. HE_DUMP_SECTIONTEST=override adds a yellow
	// MaterialComponent on top: the whole sphere must then be yellow (an entity
	// override replaces every slot). HE_DUMP_SECTIONTEST=slot overrides only the
	// middle slot with yellow (MaterialComponent::slotOverrides): red top,
	// YELLOW middle, blue bottom. HE_DUMP_SECTIONTEST=skinned registers the
	// very same sphere as a SkeletalMeshAsset under a SkeletalMeshComponent
	// (bind pose, one joint) — the three bands must then come out of the
	// skinned draw path; =skinnedslot is that plus the middle-slot override.
	// Sections carry the material by UUID here because registered runtime
	// assets have no path — the loose-path form is covered by the extractor's
	// unit test.
	if (const char* st = std::getenv("HE_DUMP_SECTIONTEST"); st && *st && m_editorWorld)
	{
		const std::string mode(st);
		const bool skinned  = mode.rfind("skinned", 0) == 0;
		const bool slotOnly = mode == "slot" || mode == "skinnedslot";
		auto& reg = m_editorWorld->registry();
		auto makeFlat = [&](const char* name, float r, float g, float b) {
			MaterialAsset m;
			m.type = HE::AssetType::Material;
			m.name = name;
			m.baseColor[0] = r; m.baseColor[1] = g; m.baseColor[2] = b;
			m.roughness = 0.8f;
			return contentManager().registerMaterial(std::move(m));
		};
		const HE::UUID matTop = makeFlat("SectionTop",    0.9f, 0.1f, 0.1f);
		const HE::UUID matMid = makeFlat("SectionMiddle", 0.1f, 0.8f, 0.15f);
		const HE::UUID matBot = makeFlat("SectionBottom", 0.1f, 0.25f, 0.9f);

		// UV sphere, ring by ring from the pole down, so the index buffer is
		// naturally ordered top → bottom and the three slots are contiguous
		// latitude bands.
		StaticMeshAsset sphere;
		sphere.type = HE::AssetType::StaticMesh;
		sphere.name = "SectionTestSphere";
		const int segU = 48, segV = 24; const float radius = 2.5f;
		const float kPi = glm::pi<float>();
		for (int y = 0; y <= segV; ++y)
		{
			const float v = (float)y / segV, phi = v * kPi;
			for (int x = 0; x <= segU; ++x)
			{
				const float uu = (float)x / segU, th = uu * 2.0f * kPi;
				const glm::vec3 n(std::sin(phi) * std::cos(th), std::cos(phi), std::sin(phi) * std::sin(th));
				const glm::vec3 p = n * radius;
				sphere.vertices.insert(sphere.vertices.end(), { p.x, p.y, p.z });
				sphere.normals.insert(sphere.normals.end(),   { n.x, n.y, n.z });
				sphere.uvs.insert(sphere.uvs.end(),           { uu, v });
			}
		}
		for (int y = 0; y < segV; ++y)
			for (int x = 0; x < segU; ++x)
			{
				const uint32_t a = y * (segU + 1) + x, b = a + segU + 1;
				sphere.indices.insert(sphere.indices.end(), { a, b, a + 1, a + 1, b, b + 1 });
			}
		const uint32_t perRing = static_cast<uint32_t>(segU * 6);
		const uint32_t total   = static_cast<uint32_t>(sphere.indices.size());
		MeshSection top, mid, bot;
		top.indexOffset = 0;                 top.indexCount = perRing * 8;
		mid.indexOffset = perRing * 8;       mid.indexCount = perRing * 8;
		bot.indexOffset = perRing * 16;      bot.indexCount = total - perRing * 16;
		top.materialId = matTop; mid.materialId = matMid; bot.materialId = matBot;
		sphere.sections   = { top, mid, bot };
		sphere.materialId = matTop; // the mesh's own material = slot 0, as the loader keeps it

		auto e = m_editorWorld->createEntity("SectionTestSphere");
		const float cp = std::cos(m_editorCamera.pitch()), sp = std::sin(m_editorCamera.pitch());
		const float cy = std::cos(m_editorCamera.yaw()),   sy = std::sin(m_editorCamera.yaw());
		const glm::vec3 camFwd(cp * sy, sp, -cp * cy);
		TransformComponent tc;
		tc.position = m_editorCamera.position() + camFwd * 8.0f;
		reg.emplace<TransformComponent>(e, tc);
		if (skinned)
		{
			// The same geometry and slot table as a skeletal asset: one root
			// joint, every vertex bound to it (the uploads default the bone
			// ids/weights to exactly that), identity pose = the sphere as is.
			SkeletalMeshAsset sk;
			sk.type       = HE::AssetType::SkeletalMesh;
			sk.name       = "SectionTestSkinnedSphere";
			sk.materialId = sphere.materialId;
			sk.sections   = sphere.sections;
			sk.vertices   = sphere.vertices;
			sk.normals    = sphere.normals;
			sk.uvs        = sphere.uvs;
			sk.indices    = sphere.indices;
			SkeletonJoint root; root.name = "root";
			sk.skeleton = { root };
			const HE::UUID skId = contentManager().registerSkeletalMesh(std::move(sk));
			SkeletalMeshComponent smc; smc.meshAssetId = skId;
			reg.emplace<SkeletalMeshComponent>(e, smc);
		}
		else
		{
			const HE::UUID meshId = contentManager().registerStaticMesh(std::move(sphere));
			reg.emplace<MeshComponent>(e, MeshComponent{ meshId });
		}
		if (mode == "override")
		{
			const HE::UUID matOv = makeFlat("SectionOverride", 0.95f, 0.85f, 0.1f);
			reg.emplace<MaterialComponent>(e, MaterialComponent{ matOv });
		}
		else if (slotOnly)
		{
			const HE::UUID matOv = makeFlat("SectionSlotOverride", 0.95f, 0.85f, 0.1f);
			MaterialComponent mc;
			mc.slotOverrides = { HE::UUID{}, matOv, HE::UUID{} }; // the middle band only
			reg.emplace<MaterialComponent>(e, mc);
		}
		HE_LOG_INFO(Editor, "%s",
			("EditorApplication: HE_DUMP_SECTIONTEST three-slot sphere added ("
			 + std::string(st) + ")").c_str());
	}

	// ── Editor-icon witness (HE_DUMP_ICONTEST=1): a row of mesh-less entities
	// in front of the camera — point, spot and directional light, a camera and
	// an audio source — over a grey floor. The capture must show five icon
	// billboards (RenderExtractor::extractEditorIcons under the headless
	// editor camera), each the same size on screen although the row is
	// staggered in depth, and none of them casting a shadow onto the floor.
	if (const char* it = std::getenv("HE_DUMP_ICONTEST"); it && *it && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		const float cp = std::cos(m_editorCamera.pitch()), sp = std::sin(m_editorCamera.pitch());
		const float cy = std::cos(m_editorCamera.yaw()),   sy = std::sin(m_editorCamera.yaw());
		const glm::vec3 camFwd(cp * sy, sp, -cp * cy);
		const glm::vec3 camRight = glm::normalize(glm::cross(camFwd, glm::vec3(0, 1, 0)));
		const glm::vec3 base     = m_editorCamera.position() + camFwd * 8.0f;

		auto floorE = m_editorWorld->createEntity("IconTestFloor");
		TransformComponent ftc;
		ftc.position = base - glm::vec3(0.0f, 1.5f, 0.0f);
		ftc.scale    = glm::vec3(30.0f, 0.2f, 30.0f);
		reg.emplace<TransformComponent>(floorE, ftc);
		reg.emplace<MeshComponent>(floorE, MeshComponent{ HE::kDefaultCubeMeshId });

		auto place = [&](const char* name, float side, float depth) {
			auto e = m_editorWorld->createEntity(name);
			TransformComponent tc;
			tc.position = base + camRight * side + camFwd * depth;
			reg.emplace<TransformComponent>(e, tc);
			return e;
		};
		LightComponent point; point.type = HE::LightType::Point;
		reg.emplace<LightComponent>(place("IconTestPoint", -3.0f, 0.0f), point);
		LightComponent spot; spot.type = HE::LightType::Spot;
		reg.emplace<LightComponent>(place("IconTestSpot", -1.5f, 2.0f), spot);
		LightComponent sun; sun.type = HE::LightType::Directional; sun.intensity = 0.0f;
		reg.emplace<LightComponent>(place("IconTestSun", 0.0f, 4.0f), sun);
		reg.emplace<CameraComponent>(place("IconTestCamera", 1.5f, 6.0f), CameraComponent{});
		reg.emplace<AudioSourceComponent>(place("IconTestAudio", 3.0f, 8.0f), AudioSourceComponent{});
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_ICONTEST five icon entities added");
	}

	// ── Occlusion-culling witness (HE_DUMP_OCCLUSIONTEST=1): a wall across the
	// view (default cube scaled 8×4×0.2, six units ahead) with two cubes fully
	// behind it and one control cube beside it, in the open. The oracle is a
	// pair of captures, HE_DUMP_OCCLUSION=0 and =1: the images must be
	// pixel-identical (the hidden cubes never showed anyway) while the log's
	// "dump counters" line drops by exactly the two hidden cubes — visible= down
	// by 2, occluded=2, draws= down by 2. Everything is placed relative to the
	// editor camera the sky-test block aimed above, so PITCH=0 frames it.
	if (const char* ot = std::getenv("HE_DUMP_OCCLUSIONTEST"); ot && *ot && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		const float cp = std::cos(m_editorCamera.pitch()), sp = std::sin(m_editorCamera.pitch());
		const float cy = std::cos(m_editorCamera.yaw()),   sy = std::sin(m_editorCamera.yaw());
		const glm::vec3 camFwd(cp * sy, sp, -cp * cy);
		const glm::vec3 camRight = glm::normalize(glm::cross(camFwd, glm::vec3(0, 1, 0)));
		const glm::vec3 eye      = m_editorCamera.position();

		auto place = [&](const char* name, glm::vec3 pos, glm::vec3 scale) {
			auto e = m_editorWorld->createEntity(name);
			TransformComponent tc;
			tc.position = pos;
			tc.scale    = scale;
			reg.emplace<TransformComponent>(e, tc);
			reg.emplace<MeshComponent>(e, MeshComponent{ HE::kDefaultCubeMeshId });
			return e;
		};
		// The wall spans x/z ±0.67 of the view; the 60° / 16:9 frame reaches ±1.03.
		place("OcclusionWall",     eye + camFwd * 6.0f,                      glm::vec3(8.0f, 4.0f, 0.2f));
		place("OcclusionHiddenA",  eye + camFwd * 12.0f,                     glm::vec3(1.0f));
		place("OcclusionHiddenB",  eye + camFwd * 14.0f + camRight * 1.5f,   glm::vec3(2.0f));
		place("OcclusionControl",  eye + camFwd * 12.0f + camRight * 10.0f,  glm::vec3(1.0f)); // x/z 0.79..0.88: beside the wall
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_OCCLUSIONTEST wall + 2 hidden cubes + 1 control added");
	}

	// ── Depth-of-field witness (HE_DUMP_DOFTEST=1): five default cubes at 3, 6,
	// 12, 24 and 48 metres ahead of the editor camera, fanned out sideways and
	// scaled with their distance so each covers about the same patch of screen
	// (screen x ≈ -0.44, -0.2, 0, +0.2, +0.44 in NDC). The oracle is a trio of
	// captures: HE_DUMP_DOF=0, and =1 with HE_DUMP_DOFFOCUS=6 and =24. Against
	// the off frame the cube AT the focus distance must stay (near) pixel-
	// identical while the others go soft — and the two focus frames must differ
	// from each other in exactly those regions, or the CoC is not reading depth.
	if (const char* dt = std::getenv("HE_DUMP_DOFTEST"); dt && *dt && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		const float cp = std::cos(m_editorCamera.pitch()), sp = std::sin(m_editorCamera.pitch());
		const float cy = std::cos(m_editorCamera.yaw()),   sy = std::sin(m_editorCamera.yaw());
		const glm::vec3 camFwd(cp * sy, sp, -cp * cy);
		const glm::vec3 camRight = glm::normalize(glm::cross(camFwd, glm::vec3(0, 1, 0)));
		const glm::vec3 eye      = m_editorCamera.position();

		const float dist[5] = { 3.0f, 6.0f, 12.0f, 24.0f, 48.0f };
		const float side[5] = { -0.45f, -0.2f, 0.0f, 0.2f, 0.45f };
		const char* names[5] = { "DofCube3m", "DofCube6m", "DofCube12m", "DofCube24m", "DofCube48m" };
		for (int i = 0; i < 5; ++i)
		{
			auto e = m_editorWorld->createEntity(names[i]);
			TransformComponent tc;
			tc.position = eye + camFwd * dist[i] + camRight * (side[i] * dist[i]);
			tc.scale    = glm::vec3(dist[i] * 0.15f);
			reg.emplace<TransformComponent>(e, tc);
			reg.emplace<MeshComponent>(e, MeshComponent{ HE::kDefaultCubeMeshId });
		}
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_DOFTEST five cubes at 3/6/12/24/48 m added");
	}

	// ── SSR witness (HE_DUMP_SSRTEST=1): a mirror floor (metallic 1, roughness
	// 0.05) with a red cube standing on it. With SSR on (deferred tile path)
	// the floor must show the cube's reflection; the SSR=0 control shows only
	// the sky cubemap — the A/B diff isolates exactly the reflected pixels.
	if (const char* sw = std::getenv("HE_DUMP_SSRTEST"); sw && *sw && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		MaterialAsset mirror;
		mirror.type = HE::AssetType::Material;
		mirror.name = "SSRMirrorFloor";
		mirror.baseColor[0] = 0.9f; mirror.baseColor[1] = 0.9f; mirror.baseColor[2] = 0.9f;
		mirror.metallic  = 1.0f;
		mirror.roughness = 0.05f;
		// HE_DUMP_SSRTESTROUGH: override the floor roughness (0..1) so the High
		// tier's glossy lerp (sharp vs wide-blur) is visible in a headless A/B.
		if (const char* fr = std::getenv("HE_DUMP_SSRTESTROUGH"); fr && *fr)
			mirror.roughness = std::clamp(static_cast<float>(std::atof(fr)), 0.0f, 1.0f);
		auto floorE = m_editorWorld->createEntity("SSRFloor");
		TransformComponent ftc;
		ftc.position = glm::vec3(0.0f, -0.1f, -8.0f);
		ftc.scale    = glm::vec3(30.0f, 0.2f, 30.0f);
		reg.emplace<TransformComponent>(floorE, ftc);
		reg.emplace<MeshComponent>(floorE, MeshComponent{ HE::kDefaultCubeMeshId });
		reg.emplace<MaterialComponent>(floorE,
			MaterialComponent{ contentManager().registerMaterial(std::move(mirror)) });

		MaterialAsset red;
		red.type = HE::AssetType::Material;
		red.name = "SSRRedCube";
		red.baseColor[0] = 1.0f; red.baseColor[1] = 0.1f; red.baseColor[2] = 0.1f;
		red.roughness = 0.6f;
		auto cubeE = m_editorWorld->createEntity("SSRCube");
		TransformComponent ctc;
		ctc.position = glm::vec3(0.0f, 1.5f, -8.0f);
		ctc.scale    = glm::vec3(1.5f);
		reg.emplace<TransformComponent>(cubeE, ctc);
		reg.emplace<MeshComponent>(cubeE, MeshComponent{ HE::kDefaultCubeMeshId });
		reg.emplace<MaterialComponent>(cubeE,
			MaterialComponent{ contentManager().registerMaterial(std::move(red)) });
		// HE_DUMP_SSRTESTWALL=1: additionally a camera-FACING mirror wall with a
		// bright cube standing beside it. Its reflection rays run lateral /
		// mildly back toward the camera — the case the old forward-only facing
		// gate silently killed (mirror walls never reflected their neighbours).
		if (const char* ww = std::getenv("HE_DUMP_SSRTESTWALL"); ww && *ww)
		{
			MaterialAsset wall;
			wall.type = HE::AssetType::Material;
			wall.name = "SSRMirrorWall";
			wall.baseColor[0] = 0.9f; wall.baseColor[1] = 0.9f; wall.baseColor[2] = 0.9f;
			wall.metallic  = 1.0f;
			wall.roughness = 0.05f;
			auto wallE = m_editorWorld->createEntity("SSRWall");
			TransformComponent wtc;
			wtc.position = glm::vec3(-1.5f, 3.0f, -12.0f);
			wtc.scale    = glm::vec3(8.0f, 6.0f, 0.4f);
			reg.emplace<TransformComponent>(wallE, wtc);
			reg.emplace<MeshComponent>(wallE, MeshComponent{ HE::kDefaultCubeMeshId });
			reg.emplace<MaterialComponent>(wallE,
				MaterialComponent{ contentManager().registerMaterial(std::move(wall)) });

			MaterialAsset side;
			side.type = HE::AssetType::Material;
			side.name = "SSRWallSideCube";
			side.baseColor[0] = 1.0f; side.baseColor[1] = 0.15f; side.baseColor[2] = 0.1f;
			side.roughness = 0.5f;
			auto sideE = m_editorWorld->createEntity("SSRWallSideCube");
			TransformComponent stc;
			stc.position = glm::vec3(4.5f, 1.5f, -7.0f); // beside + in front of the wall
			stc.scale    = glm::vec3(2.0f);
			reg.emplace<TransformComponent>(sideE, stc);
			reg.emplace<MeshComponent>(sideE, MeshComponent{ HE::kDefaultCubeMeshId });
			reg.emplace<MaterialComponent>(sideE,
				MaterialComponent{ contentManager().registerMaterial(std::move(side)) });
		}
		HE_LOG_INFO(Editor, "%s",
			"EditorApplication: HE_DUMP_SSRTEST witness scene added");
	}

	// ── Volumetric fog witness (HE_DUMP_FOGTEST, Thema 225): a grey ground slab with a
	// row of tall pillars 12 m ahead of the default dump camera (a shadow caster for the
	// shafts) and a few cubes nearer. =point additionally hangs a shadow-casting point
	// light between the cubes. Pair with SKYTEST (sun position via TOD/YAW), the FOG*
	// keys and HE_DUMP_WATERTEST=floor for the bank-over-water shot. Fixed world
	// coordinates near the origin, like the other witnesses.
	if (const char* ft = std::getenv("HE_DUMP_FOGTEST"); ft && *ft && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		auto addBox = [&](const char* name, const glm::vec3& pos, const glm::vec3& scale,
		                  float r, float g, float b)
		{
			MaterialAsset m;
			m.type = HE::AssetType::Material;
			m.name = name;
			m.baseColor[0] = r; m.baseColor[1] = g; m.baseColor[2] = b;
			m.roughness = 0.85f;
			auto e = m_editorWorld->createEntity(name);
			TransformComponent tc;
			tc.position = pos;
			tc.scale    = scale;
			reg.emplace<TransformComponent>(e, tc);
			reg.emplace<MeshComponent>(e, MeshComponent{ HE::kDefaultCubeMeshId });
			reg.emplace<MaterialComponent>(e,
				MaterialComponent{ contentManager().registerMaterial(std::move(m)) });
		};
		addBox("FogGround", glm::vec3(0.0f, -0.1f, -10.0f), glm::vec3(60.0f, 0.2f, 60.0f), 0.45f, 0.45f, 0.42f);
		const bool slits = std::string(ft) == "slits";
		if (slits)
		{
			// A 14 m wall 14 m ahead with three 1.2 m slits: the sun behind it throws parallel
			// shafts through the fog toward the camera (the volumetric-shadow witness).
			const float edges[4][2] = { { -24.0f, -9.6f }, { -8.4f, -0.6f }, { 0.6f, 8.4f }, { 9.6f, 24.0f } };
			for (const auto& e : edges)
				addBox("FogWall", glm::vec3(0.5f * (e[0] + e[1]), 7.0f, -14.0f),
				       glm::vec3(e[1] - e[0], 14.0f, 0.6f), 0.55f, 0.52f, 0.48f);
		}
		for (int i = 0; i < (slits ? 0 : 5); ++i)
			addBox("FogPillar", glm::vec3(-8.0f + 4.0f * static_cast<float>(i), 4.0f, -12.0f),
			       glm::vec3(1.2f, 8.0f, 1.2f), 0.7f, 0.65f, 0.55f);
		addBox("FogCubeA", glm::vec3(-2.0f, 0.6f, -6.0f), glm::vec3(1.2f), 0.8f, 0.3f, 0.25f);
		addBox("FogCubeB", glm::vec3( 2.5f, 0.6f, -7.5f), glm::vec3(1.2f), 0.25f, 0.45f, 0.8f);
		if (std::string(ft) == "point")
		{
			auto le = m_editorWorld->createEntity("FogLamp");
			TransformComponent ltc;
			ltc.position = glm::vec3(0.0f, 2.0f, -7.0f);
			reg.emplace<TransformComponent>(le, ltc);
			LightComponent lc;
			lc.type        = HE::LightType::Point;
			lc.color       = glm::vec3(1.0f, 0.75f, 0.45f);
			lc.intensity   = 8.0f;
			lc.range       = 14.0f;
			lc.castsShadow = true;
			reg.emplace<LightComponent>(le, lc);
		}
		HE_LOG_INFO(Editor, "%s", "EditorApplication: HE_DUMP_FOGTEST witness scene added");
	}

	// ── Engine water witness (HE_DUMP_WATERTEST, Thema 152): the SHIPPED
	// Engine/Materials/Water.hasset on the engine plane (one quad — the waves are
	// normals only), 40 m square at y = 0, and no other graph material — the case
	// in which GL forward handed the translucent water a stale HeLighting (no
	// clock, no sky). =floor adds a grey opaque slab 1.5 m below so the
	// transparency has something to show. Frame it with SKYTEST (e.g. CAMY=4
	// CAMZ=6 PITCH=-25): two shots at different HE_SKY_TIME differ only if the
	// clock reaches the material, the same time twice is the noise floor.
	if (const char* wt = std::getenv("HE_DUMP_WATERTEST"); wt && *wt && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		const HE::UUID waterId = contentManager().loadAsset("Engine/Materials/Water.hasset");
		const HE::UUID planeId = contentManager().loadAsset("Engine/Meshes/Plane.hasset");
		if (waterId == HE::UUID{} || planeId == HE::UUID{})
			HE_LOG_WARN(Editor, "%s", "EditorApplication: HE_DUMP_WATERTEST could not load "
			                          "Engine/Materials/Water.hasset or Engine/Meshes/Plane.hasset");
		else
		{
			// HE_DUMP_WATERSIZE=<metres>: side of the square (default 40). The swell
			// is 14 m long, so a pattern that repeats every few wavelengths only
			// shows on a plane several times that (Thema 152, Schritt 8).
			float side = 40.0f;
			if (const char* ws = std::getenv("HE_DUMP_WATERSIZE"); ws && *ws)
				side = std::clamp(std::strtof(ws, nullptr), 1.0f, 4000.0f);
			auto e = m_editorWorld->createEntity("WaterTest");
			TransformComponent tc;
			tc.position = glm::vec3(0.0f, 0.0f, -8.0f);
			tc.scale    = glm::vec3(side, 1.0f, side);
			reg.emplace<TransformComponent>(e, tc);
			reg.emplace<MeshComponent>(e, MeshComponent{ planeId });
			auto& wmc = reg.emplace<MaterialComponent>(e, MaterialComponent{ waterId });
			// HE_DUMP_WATERPARAMS="Surface=10,0.8,0.08,0.3;DeepColor=1,0,0": per-entity
			// overrides, the same MaterialComponent::paramOverrides the Details
			// panel writes, so a shot pair can show what ONE knob does. Components
			// left out keep the material's default.
			if (const char* wp = std::getenv("HE_DUMP_WATERPARAMS"); wp && *wp)
				if (const MaterialAsset* wm = contentManager().getMaterial(waterId))
				{
					std::stringstream all(wp);
					std::string item;
					while (std::getline(all, item, ';'))
					{
						const size_t eq = item.find('=');
						if (eq == std::string::npos) continue;
						MaterialParamOverride ov;
						ov.name = item.substr(0, eq);
						size_t slot = 0;
						while (slot < wm->graphParamNames.size() && wm->graphParamNames[slot] != ov.name) ++slot;
						if (slot == wm->graphParamNames.size())
						{
							HE_LOG_WARN(Editor, "EditorApplication: HE_DUMP_WATERPARAMS: no parameter '%s'",
							            ov.name.c_str());
							continue;
						}
						for (int k = 0; k < 4 && slot * 4 + k < wm->shaderParamData.size(); ++k)
							ov.value[k] = wm->shaderParamData[slot * 4 + k];
						std::stringstream vals(item.substr(eq + 1));
						std::string v;
						for (int k = 0; k < 4 && std::getline(vals, v, ','); ++k)
							ov.value[k] = std::strtof(v.c_str(), nullptr);
						HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_WATERPARAMS %s = (%g, %g, %g, %g)",
						            ov.name.c_str(), ov.value[0], ov.value[1], ov.value[2], ov.value[3]);
						wmc.paramOverrides.push_back(std::move(ov));
					}
				}
			if (std::string(wt) == "floor")
			{
				MaterialAsset grey;
				grey.type = HE::AssetType::Material;
				grey.name = "WaterTestFloor";
				grey.baseColor[0] = grey.baseColor[1] = grey.baseColor[2] = 0.5f;
				grey.roughness = 0.8f;
				auto fe = m_editorWorld->createEntity("WaterTestFloor");
				TransformComponent ftc;
				ftc.position = glm::vec3(0.0f, -1.5f, -8.0f);
				ftc.scale    = glm::vec3(side, 0.2f, side);
				reg.emplace<TransformComponent>(fe, ftc);
				reg.emplace<MeshComponent>(fe, MeshComponent{ HE::kDefaultCubeMeshId });
				reg.emplace<MaterialComponent>(fe,
					MaterialComponent{ contentManager().registerMaterial(std::move(grey)) });
			}
			HE_LOG_INFO(Editor, "%s", "EditorApplication: HE_DUMP_WATERTEST engine water plane added");
		}
	}

	// ── Water ring witness (HE_DUMP_WATERRIPPLE, Thema 179 Schritt 3): rings on the engine
	// water (HE_DUMP_WATERTEST), without a physics run. "x,z,radius,strength,age[,kind];…"
	// in world metres, 0..1 and seconds (kind 0 impact, 1 trail, 2 script, 3 exit; default 0),
	// e.g. "0,-4,0.5,1,0.8;3,-6,0.3,0.6,0.2". "1" is one ring of a crate's size at 0.8 s. The rings
	// go through the same RippleField::add and ::pack the physics uses, then the renderer's
	// block stays exactly as written: nothing ages them (the dump advances no time), so the
	// same string twice is the same image, and the age you ask for is the age you get. Unset
	// is the control: no block is pushed, the image is the water as it was before rings.
	if (const char* wr = std::getenv("HE_DUMP_WATERRIPPLE"); wr && *wr)
	{
		const std::string spec = std::string(wr) == "1" ? std::string("0,-4,0.5,1,0.8") : std::string(wr);
		HE::water::RippleField field;
		std::stringstream all(spec);
		std::string item;
		while (std::getline(all, item, ';'))
		{
			float v[6] = { 0.0f, 0.0f, 0.5f, 1.0f, 0.0f, 0.0f };
			std::stringstream fields(item);
			std::string f;
			for (int k = 0; k < 6 && std::getline(fields, f, ','); ++k)
				v[k] = std::strtof(f.c_str(), nullptr);
			HE::water::Ripple r;
			r.pos = glm::vec2(v[0], v[1]);
			r.radius = v[2];
			r.strength = v[3];
			r.age = v[4];
			r.kind = static_cast<int>(v[5]);
			field.add(r);
		}
		field.pack(m_dumpRipples);
		m_dumpRipplesOn = true;
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_WATERRIPPLE %d ring(s) from '%s'", field.count(), spec.c_str());
	}

	// ── Water drop witness (HE_DUMP_WATERDROP, Thema 179 Schritt 3): the whole chain on one
	// image, no shortcut. A 128 m landscape at y = 300 with a lake 3 m deep, a one-metre crate
	// of half the water's density that falls on it from 3 m up, a REAL PhysicsWorld stepped until
	// the crate has landed and then HE_DUMP_WATERDROP seconds more (the age of the splash the
	// frame shows; 0.8 is a good one), and the rings that world raised handed to the renderer the
	// way the game hands them (RippleField::pack → IRenderer::SetWaterRipples). The crate lands at
	// about (0, 303, -2): frame it with SKYTEST CAMY=305 CAMZ=6 PITCH=-18. HE_DUMP_WATERDROPRINGS=0
	// leaves the rings out of the frame and keeps everything else (the A of the A/B: the same
	// crate in the same water, no rings). The log line carries the numbers as a twin to the image.
	// HE_DUMP_WATERDROPDENSITIES="300,600,900,1200,2500" (Thema 179 Schritt 6) drops one crate of each
	// density, 2.5 m apart along x and centred on x = 0, instead of the one half-density crate: three
	// float at different depths, the two heavier ones sink to the bed. The log then names each crate.
	if (const char* wd = std::getenv("HE_DUMP_WATERDROP"); wd && *wd && m_editorWorld)
	{
		namespace water = HE::water;
		auto& reg = m_editorWorld->registry();
		const float after = std::clamp(static_cast<float>(std::atof(wd)), 0.0f, 6.0f);
		auto land = m_editorWorld->createEntity("WaterDropLandscape");
		TransformComponent ltf;
		ltf.position = glm::vec3(0.0f, 300.0f, 0.0f);   // clear of any loaded scene
		reg.emplace<TransformComponent>(land, ltf);
		TerrainComponent ltc;
		ltc.sizeX = ltc.sizeZ = 128.0f;
		ltc.resolution  = 65;
		ltc.heightScale = 0.0f;
		ltc.seed        = 0;
		ltc.dirty       = true;
		ltc.water.res   = 128;
		const uint16_t lake = ltc.water.createBody(3.0f);
		const bool lakeOk = water::addPolygon(ltc, lake, { { -60, -60 }, { 60, -60 }, { 60, 60 }, { -60, 60 } }).ok;
		reg.emplace<TerrainComponent>(land, ltc);
		TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);   // the sheet the crate floats on

		std::vector<float> densities{ 500.0f };   // half the water's: it floats half out
		if (const char* dl = std::getenv("HE_DUMP_WATERDROPDENSITIES"); dl && *dl)
		{
			densities.clear();
			std::stringstream list(dl);
			for (std::string item; std::getline(list, item, ',') && densities.size() < 8;)
				if (const float d = static_cast<float>(std::atof(item.c_str())); d > 0.0f)
					densities.push_back(d);
			if (densities.empty()) densities.push_back(500.0f);
		}
		std::vector<Entity> crates;
		for (size_t i = 0; i < densities.size(); ++i)
		{
			auto crate = m_editorWorld->createEntity("WaterDropCrate");
			TransformComponent ctf;
			ctf.position = glm::vec3(2.5f * (static_cast<float>(i) - 0.5f * static_cast<float>(densities.size() - 1)), 306.0f, -2.0f);
			reg.emplace<TransformComponent>(crate, ctf);
			reg.emplace<MeshComponent>(crate, MeshComponent{ HE::kDefaultCubeMeshId });
			RigidBodyComponent crb;
			crb.type    = RigidBodyType::Dynamic;
			crb.mass    = densities[i];   // a metre cube: kg = kg/m3
			crb.density = densities[i];
			reg.emplace<RigidBodyComponent>(crate, crb);
			ColliderComponent ccol;
			ccol.shape       = ColliderShape::Box;
			ccol.halfExtents = glm::vec3(0.5f);
			reg.emplace<ColliderComponent>(crate, ccol);
			crates.push_back(crate);
		}

		PhysicsWorld pw;
		pw.initialize(*m_editorWorld);
		pw.setThreadCount(1);
		constexpr float dt = 1.0f / 60.0f;
		int landedAt = -1, steps = 0;
		for (int i = 1; i <= 900 && (landedAt < 0 || static_cast<float>(i - landedAt) * dt <= after + 0.5f * dt); ++i)
		{
			pw.step(*m_editorWorld, dt);
			steps = i;
			if (landedAt < 0 && pw.waterRipples().count() > 0)
				landedAt = i;
		}
		const bool ringsOn = [] { const char* v = std::getenv("HE_DUMP_WATERDROPRINGS"); return !(v && std::atoi(v) == 0); }();
		if (ringsOn)
			pw.waterRipples().pack(m_dumpRipples);
		m_dumpRipplesOn = true;   // the block as it is: nothing in the dump ages it further
		const glm::vec3 at = reg.get<TransformComponent>(crates.front()).position;
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_WATERDROP lake %s, landed at step %d of %d, crate at (%.2f, %.2f, %.2f), "
			"%d ring(s) on the water, rings %s, share under water %.2f",
			lakeOk ? "ok" : "FAILED", landedAt, steps, at.x, at.y, at.z, pw.waterRipples().count(),
			ringsOn ? "on" : "left out", pw.submergedFraction(static_cast<uint32_t>(crates.front())));
		if (crates.size() > 1)
			for (size_t i = 0; i < crates.size(); ++i)
			{
				const glm::vec3 p = reg.get<TransformComponent>(crates[i]).position;
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_WATERDROP crate %zu density %.0f at (%.2f, %.2f, %.2f), height over the bed %.2f m, "
					"share under water %.2f", i, densities[i], p.x, p.y, p.z, p.y - 300.0f,
					pw.submergedFraction(static_cast<uint32_t>(crates[i])));
			}
	}

	// ── sRGB-texture witness (HE_DUMP_SRGBTEST=1): two cubes side by side, both
	// textured with the same solid mid-grey (128/255) on a white material. The
	// LEFT texture is flagged linear, the RIGHT one sRGB. A backend that honours
	// TextureAsset::srgb decodes the right one to ~0.22 linear before shading,
	// so it renders visibly DARKER than the left cube (which shades at 0.5);
	// a backend that ignores the flag draws two identical cubes. Frame it with
	// PITCH=0 TOD=0.5 (camera (0,2,0) looking down -Z, noon sun).
	if (const char* st = std::getenv("HE_DUMP_SRGBTEST"); st && *st && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		auto makeCube = [&](const char* name, bool srgb, float x) {
			TextureAsset tex;
			tex.type = HE::AssetType::Texture;
			tex.name = name;
			tex.width = 8; tex.height = 8; tex.channels = 4;
			tex.srgb  = srgb;
			tex.data.assign(8 * 8 * 4, 0x80);
			for (size_t p = 3; p < tex.data.size(); p += 4) tex.data[p] = 0xFF; // opaque
			const HE::UUID texId = contentManager().registerTexture(std::move(tex));
			MaterialAsset m;
			m.type = HE::AssetType::Material;
			m.name = name;
			m.baseColor[0] = m.baseColor[1] = m.baseColor[2] = 1.0f; // texture shows as is
			m.roughness = 0.9f;
			m.texturePaths = { std::string(name) + ".tex" };
			m.textureIds   = { texId };
			auto e = m_editorWorld->createEntity(name);
			TransformComponent tc;
			tc.position = glm::vec3(x, 2.0f, -8.0f);
			tc.scale    = glm::vec3(3.0f);
			reg.emplace<TransformComponent>(e, tc);
			reg.emplace<MeshComponent>(e, MeshComponent{ HE::kDefaultCubeMeshId });
			reg.emplace<MaterialComponent>(e,
				MaterialComponent{ contentManager().registerMaterial(std::move(m)) });
		};
		makeCube("SrgbTestLinear", false, -2.5f);
		makeCube("SrgbTestSrgb",   true,   2.5f);
		HE_LOG_INFO(Editor, "%s",
			"EditorApplication: HE_DUMP_SRGBTEST linear/sRGB cube pair added");
	}

	// HE_DUMP_MIPTEST=1: a 60 x 60 m floor wearing a 1024² one-texel checker with its full box-filtered mip chain. Seen
	// at a grazing angle it is minified hard, so which mip a read takes shows directly: mip 0 is black and white, every
	// level above it grey. The witness of the upscaler's mip bias (HE_FSR_MIPBIAS=0 is the control). Frame it with
	// CAMY=1.5 CAMZ=25 PITCH=-8.
	if (const char* mt = std::getenv("HE_DUMP_MIPTEST"); mt && *mt && m_editorWorld)
	{
		TextureAsset tex;
		tex.type = HE::AssetType::Texture;
		tex.name = "DumpMipChecker";
		tex.width = tex.height = 1024; tex.channels = 4; tex.srgb = false;
		uint32_t n = 1024;
		std::vector<uint8_t> level(static_cast<size_t>(n) * n * 4);
		for (uint32_t y = 0; y < n; ++y)
			for (uint32_t x = 0; x < n; ++x)
			{
				const uint8_t v = ((x ^ y) & 1u) ? 255 : 0;
				uint8_t* p = &level[(static_cast<size_t>(y) * n + x) * 4];
				p[0] = p[1] = p[2] = v; p[3] = 255;
			}
		tex.data = level;
		tex.mipLevels = 1;
		while (n > 1)   // box filter down to 1x1, appended level after level
		{
			const uint32_t m = n / 2;
			std::vector<uint8_t> next(static_cast<size_t>(m) * m * 4);
			for (uint32_t y = 0; y < m; ++y)
				for (uint32_t x = 0; x < m; ++x)
					for (int c = 0; c < 4; ++c)
					{
						const auto at = [&](uint32_t xx, uint32_t yy) { return level[(static_cast<size_t>(yy) * n + xx) * 4 + c]; };
						next[(static_cast<size_t>(y) * m + x) * 4 + c] = static_cast<uint8_t>(
							(at(2 * x, 2 * y) + at(2 * x + 1, 2 * y) + at(2 * x, 2 * y + 1) + at(2 * x + 1, 2 * y + 1) + 2) / 4);
					}
			tex.data.insert(tex.data.end(), next.begin(), next.end());
			level.swap(next);
			n = m;
			++tex.mipLevels;
		}
		const HE::UUID texId = contentManager().registerTexture(std::move(tex));
		MaterialAsset m;
		m.type = HE::AssetType::Material;
		m.name = "DumpMipChecker";
		m.baseColor[0] = m.baseColor[1] = m.baseColor[2] = 1.0f;
		m.roughness = 1.0f;
		m.texturePaths = { "DumpMipChecker.tex" };
		m.textureIds   = { texId };
		auto& reg = m_editorWorld->registry();
		auto e = m_editorWorld->createEntity("DumpMipFloor");
		TransformComponent tc;
		tc.position = glm::vec3(0.0f, -0.05f, 0.0f);
		tc.scale    = glm::vec3(60.0f, 0.1f, 60.0f);
		reg.emplace<TransformComponent>(e, tc);
		reg.emplace<MeshComponent>(e, MeshComponent{ HE::kDefaultCubeMeshId });
		reg.emplace<MaterialComponent>(e, MaterialComponent{ contentManager().registerMaterial(std::move(m)) });
		HE_LOG_INFO(Editor, "%s", "EditorApplication: HE_DUMP_MIPTEST checker floor added (1024², 11 mips)");
	}

	// ── Shadow-instancing witness (HE_DUMP_SHADOWINSTTEST=1): a flat floor slab
	// and a row of cubes hovering above it, ALL the default cube mesh with no
	// material — so the scene pass AND every shadow cascade see one same-mesh
	// run and draw it instanced. The row's shadows on the floor are the pixels
	// that prove the instanced depth path put the casters where the per-object
	// loop did: dump once with HE_MTL_INSTANCING=0 and once with it on, and the
	// two frames must match. Frame it with PITCH=-18 TOD=0.35 CAMY=5 (camera
	// looking down -Z onto the floor, mid-morning sun for long shadows).
	if (const char* st = std::getenv("HE_DUMP_SHADOWINSTTEST"); st && *st && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		auto makeCube = [&](const char* name, glm::vec3 pos, glm::vec3 scale) {
			auto e = m_editorWorld->createEntity(name);
			TransformComponent tc;
			tc.position = pos;
			tc.scale    = scale;
			reg.emplace<TransformComponent>(e, tc);
			reg.emplace<MeshComponent>(e, MeshComponent{ HE::kDefaultCubeMeshId });
		};
		makeCube("ShadowInstFloor", glm::vec3(0.0f, -0.1f, -12.0f), glm::vec3(30.0f, 0.2f, 30.0f));
		// =contact (Thema 134): the cubes STAND on the floor, 1 / 2.5 / 4 m tall,
		// so every shadow runs from a hard contact edge at the foot to a wide
		// penumbra at the far end — the case where a spatial filter must not
		// soften what is sharp. The hovering row has no contact edge at all.
		const bool contact = std::string_view(st) == "contact";
		for (int i = 0; i < 7; ++i)
		{
			const float hgt = contact ? 1.0f + 1.5f * float(i % 3) : 1.0f + 0.4f * float(i % 3);
			makeCube("ShadowInstCube", glm::vec3(-9.0f + 3.0f * float(i), contact ? 0.5f * hgt : 2.0f, -12.0f),
			         glm::vec3(1.0f, hgt, 1.0f));
		}
		HE_LOG_INFO(Editor, "%s", contact
			? "EditorApplication: HE_DUMP_SHADOWINSTTEST=contact floor + seven standing cubes added"
			: "EditorApplication: HE_DUMP_SHADOWINSTTEST floor + seven-cube row added");
		// HE_DUMP_GLASSCUBE=<opacity>: one more cube in front of the row, translucent, so the blended tail (where
		// particles and glass draw) has something in it — the witness of FSR's reactive mask (HE_FSR_REACTIVE_STATS).
		if (const char* gc = std::getenv("HE_DUMP_GLASSCUBE"); gc && *gc)
		{
			MaterialAsset glass;
			glass.type = HE::AssetType::Material;
			glass.name = "DumpGlass";
			glass.baseColor[0] = 0.3f; glass.baseColor[1] = 0.6f; glass.baseColor[2] = 1.0f;
			glass.opacity = std::clamp(static_cast<float>(std::atof(gc)), 0.05f, 0.95f);
			const HE::UUID glassId = contentManager().registerMaterial(std::move(glass));
			auto e = m_editorWorld->createEntity("DumpGlassCube");
			TransformComponent tc;
			tc.position = glm::vec3(0.0f, 1.5f, -6.0f);
			tc.scale    = glm::vec3(3.0f, 3.0f, 1.0f);
			reg.emplace<TransformComponent>(e, tc);
			reg.emplace<MeshComponent>(e, MeshComponent{ HE::kDefaultCubeMeshId });
			MaterialComponent mc;
			mc.materialAssetId = glassId;
			reg.emplace<MaterialComponent>(e, mc);
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_GLASSCUBE translucent cube added (opacity %s)", gc);
		}
	}

	// HE_DUMP_SKINTEST=<degrees per frame>: a two-joint column right of the cube row whose upper half bends further
	// every settle frame (the frame loop below poses it) while the camera stands still — the witness of the skinned
	// meshes' own velocity (HE_TAA_VELOCITY_STATS; HE_TAA_SKINVEL=0 is its negative control).
	if (const char* sk = std::getenv("HE_DUMP_SKINTEST"); sk && *sk && m_editorWorld)
	{
		SkeletalMeshAsset col;
		col.type = HE::AssetType::SkeletalMesh;
		col.name = "DumpSkinColumn";
		// Two boxes, 0.8 m square: y 0..1.5 on joint 0, y 1.5..3 on joint 1. Four vertices per face, flat normals.
		auto box = [&](float y0, float y1, uint32_t joint)
		{
			const float h = 0.4f;
			const glm::vec3 n[6] = { {1,0,0}, {-1,0,0}, {0,1,0}, {0,-1,0}, {0,0,1}, {0,0,-1} };
			for (const glm::vec3& f : n)
			{
				const glm::vec3 u = std::abs(f.y) > 0.5f ? glm::vec3(1, 0, 0) : glm::vec3(0, 1, 0);
				const glm::vec3 v = glm::cross(f, u);
				const uint32_t base = static_cast<uint32_t>(col.vertices.size() / 3);
				for (int c = 0; c < 4; ++c)
				{
					const float su = (c == 1 || c == 2) ? 1.0f : -1.0f, sv = (c >= 2) ? 1.0f : -1.0f;
					glm::vec3 p = f + u * su + v * sv;                       // a corner of the unit cube (-1..1)
					p = glm::vec3(p.x * h, glm::mix(y0, y1, p.y * 0.5f + 0.5f), p.z * h);
					col.vertices.insert(col.vertices.end(), { p.x, p.y, p.z });
					col.normals.insert(col.normals.end(), { f.x, f.y, f.z });
					col.uvs.insert(col.uvs.end(), { 0.0f, 0.0f });
					col.boneIDs.insert(col.boneIDs.end(), { joint, 0u, 0u, 0u });
					col.boneWeights.insert(col.boneWeights.end(), { 1.0f, 0.0f, 0.0f, 0.0f });
				}
				col.indices.insert(col.indices.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
			}
		};
		box(0.0f, 1.5f, 0);
		box(1.5f, 3.0f, 1);
		SkeletonJoint j0; j0.name = "Base"; j0.parent = -1;
		SkeletonJoint j1; j1.name = "Top";  j1.parent = 0;
		const glm::mat4 id(1.0f);
		std::memcpy(j0.inverseBindMatrix.data(), &id[0][0], sizeof(float) * 16);
		std::memcpy(j1.inverseBindMatrix.data(), &id[0][0], sizeof(float) * 16);
		col.skeleton = { j0, j1 };
		s_dumpSkinMesh = contentManager().registerSkeletalMesh(std::move(col));
		auto& reg = m_editorWorld->registry();
		auto e = m_editorWorld->createEntity("DumpSkinColumn");
		TransformComponent tc;
		tc.position = glm::vec3(4.0f, 0.0f, -6.0f);
		reg.emplace<TransformComponent>(e, tc);
		SkeletalMeshComponent smc;
		smc.meshAssetId  = s_dumpSkinMesh;
		smc.boneMatrices = { glm::mat4(1.0f), glm::mat4(1.0f) };
		reg.emplace<SkeletalMeshComponent>(e, smc);
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_SKINTEST skinned column added (%s deg per frame)", sk);
	}

	// ── GI-reflections witness (HE_DUMP_GIREFLTEST=1): a mirror floor with a
	// GRAPH-material cube (ConstColor → BaseColor) and an emissive graph cube
	// (ConstColor → Emissive) standing on it. The ray-traced reflection must
	// show the green cube GREEN and the emissive cube glowing red — exactly the
	// two hit-shading terms giInstanceShading approximates via
	// matGraphApproxSurface. The SSR witness's PLAIN materials never exercised
	// them (their colour lives in MaterialAsset::baseColor, not in a graph).
	if (const char* gw = std::getenv("HE_DUMP_GIREFLTEST"); gw && *gw && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		auto addCube = [&](const char* name, HE::UUID matId,
		                   glm::vec3 pos, glm::vec3 scale)
		{
			auto e = m_editorWorld->createEntity(name);
			TransformComponent tc;
			tc.position = pos;
			tc.scale    = scale;
			reg.emplace<TransformComponent>(e, tc);
			reg.emplace<MeshComponent>(e, MeshComponent{ HE::kDefaultCubeMeshId });
			reg.emplace<MaterialComponent>(e, MaterialComponent{ matId });
		};

		MaterialAsset mirror;
		mirror.type = HE::AssetType::Material;
		mirror.name = "GIReflMirrorFloor";
		mirror.baseColor[0] = 0.9f; mirror.baseColor[1] = 0.9f; mirror.baseColor[2] = 0.9f;
		mirror.metallic  = 1.0f;
		mirror.roughness = 0.05f;
		addCube("GIReflFloor", contentManager().registerMaterial(std::move(mirror)),
		        glm::vec3(0.0f, -0.1f, -8.0f), glm::vec3(30.0f, 0.2f, 30.0f));

		MaterialAsset green;
		green.type = HE::AssetType::Material;
		green.name = "GIReflGraphGreen";
		{
			HE::MaterialGraph g = HE::MaterialGraph::makeDefault(); // Output + ConstColor→BaseColor
			for (auto& n : g.nodes)
				if (n.type == HE::MatNodeType::ConstColor)
				{ n.p[0] = 0.05f; n.p[1] = 0.85f; n.p[2] = 0.1f; }
			green.nodeGraphJson = HE::materialGraphToJson(g);
		}
		const HE::UUID greenId = contentManager().registerMaterial(std::move(green));
		contentManager().regenerateMaterialFromGraph(greenId); // codegen + approx fold
		addCube("GIReflGraphCube", greenId,
		        glm::vec3(-2.5f, 1.5f, -8.0f), glm::vec3(1.5f));

		MaterialAsset glow;
		glow.type = HE::AssetType::Material;
		glow.name = "GIReflEmissive";
		{
			HE::MaterialGraph g = HE::MaterialGraph::makeDefault();
			for (auto& n : g.nodes)               // near-black base: the glow must
				if (n.type == HE::MatNodeType::ConstColor) // come from the emissive term
				{ n.p[0] = 0.02f; n.p[1] = 0.02f; n.p[2] = 0.02f; }
			int outId = 0;
			for (auto& n : g.nodes)
				if (n.type == HE::MatNodeType::Output) { outId = n.id; break; }
			const int em = g.addNode(HE::MatNodeType::ConstColor, 0.0f, 200.0f);
			if (HE::MatGraphNode* n = g.findNode(em))
			{ n->p[0] = 3.0f; n->p[1] = 0.25f; n->p[2] = 0.25f; } // HDR red
			g.connect(em, 0, outId, HE::kMatOutputEmissivePin);
			glow.nodeGraphJson = HE::materialGraphToJson(g);
		}
		const HE::UUID glowId = contentManager().registerMaterial(std::move(glow));
		contentManager().regenerateMaterialFromGraph(glowId);
		addCube("GIReflEmissiveCube", glowId,
		        glm::vec3(2.5f, 1.5f, -8.0f), glm::vec3(1.5f));

		// Bounce witness: an upright MIRROR SLAB behind the cubes. Its image in
		// the mirror FLOOR is the second bounce — with bounces ≥ 2 it must show
		// the green/emissive cubes mirrored again, with 1 bounce it flattens to
		// the slab's base colour.
		MaterialAsset mirror2;
		mirror2.type = HE::AssetType::Material;
		mirror2.name = "GIReflMirrorSlab";
		mirror2.baseColor[0] = 0.9f; mirror2.baseColor[1] = 0.9f; mirror2.baseColor[2] = 0.9f;
		mirror2.metallic  = 1.0f;
		mirror2.roughness = 0.05f;
		addCube("GIReflMirrorSlab", contentManager().registerMaterial(std::move(mirror2)),
		        glm::vec3(0.0f, 2.5f, -11.5f), glm::vec3(7.0f, 5.0f, 0.4f));
		HE_LOG_INFO(Editor, "%s",
			"EditorApplication: HE_DUMP_GIREFLTEST witness scene added");
	}

	// ── Landscape-in-a-mirror witness (HE_DUMP_GIREFLLANDSCAPE=1) ────────────
	// A painted landscape with a Landscape Layer Blend material, and an upright
	// mirror standing on it. A GI hit shades per instance with no texel to
	// sample, so a landscape first reflected plain white (the layer-blend pin
	// folded to nothing, and the FBM a real terrain material multiplies in
	// whitened even the layers), and then — once the layers folded — ONE colour
	// for the whole terrain, which flattens paint that varies across it.
	//
	// So the paint here deliberately varies: layer 0 is green × FBM everywhere,
	// layer 1 is red in a BAND across the middle. The mirror must show green
	// with a red band through it, at the same place the terrain has it. A
	// uniformly green (or uniformly orange) mirror is the regression.
	// HE_DUMP_GIREFLLANDSCAPE=2 floods the red layer over everything instead —
	// the whole mirror must follow.
	if (const char* lw = std::getenv("HE_DUMP_GIREFLLANDSCAPE"); lw && *lw && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		const bool paintRed = std::atoi(lw) >= 2;

		MaterialAsset lm;
		lm.type = HE::AssetType::Material;
		lm.name = "GIReflLandscape";
		{
			HE::MaterialGraph g;
			const int out = g.addNode(HE::MatNodeType::Output);
			const int lb  = g.addNode(HE::MatNodeType::LandscapeLayerBlend);
			g.findNode(lb)->s = "Grass\nClay";
			// Layer 0: green × FBM — the mottling chain a real landscape uses,
			// and the one that used to whiten the whole pin.
			const int green = g.addNode(HE::MatNodeType::ConstColor);
			g.findNode(green)->p[0] = 0.07f; g.findNode(green)->p[1] = 0.92f;
			g.findNode(green)->p[2] = 0.33f;
			const int fbm = g.addNode(HE::MatNodeType::Fbm);
			const int mul = g.addNode(HE::MatNodeType::Multiply);
			g.connect(green, 0, mul, 0);
			g.connect(fbm,   0, mul, 1);
			g.connect(mul,   0, lb,  0);
			const int red = g.addNode(HE::MatNodeType::ConstColor);
			g.findNode(red)->p[0] = 0.95f; g.findNode(red)->p[1] = 0.10f;
			g.findNode(red)->p[2] = 0.05f;
			g.connect(red, 0, lb, 1);
			g.connect(lb,  0, out, HE::kMatOutputBaseColorPin);
			lm.nodeGraphJson = HE::materialGraphToJson(g);
		}
		const HE::UUID lmId = contentManager().registerMaterial(std::move(lm));
		contentManager().regenerateMaterialFromGraph(lmId); // codegen + approx fold

		auto land = m_editorWorld->createEntity("GIReflLandscape");
		TransformComponent ltf;
		ltf.position = glm::vec3(0.0f, 300.0f, 0.0f); // clear of any loaded scene
		reg.emplace<TransformComponent>(land, ltf);
		TerrainComponent ltc;
		ltc.sizeX = ltc.sizeZ = 120.0f;
		ltc.resolution  = 33;    // already 2ⁿ+1 → no resample
		ltc.heightScale = 0.0f;  // flat: the colour is the whole point
		ltc.seed        = 0;
		ltc.weightRes   = 128;
		ltc.dirty       = true;
		TerrainPaint::ensureWeightmap(ltc);       // every texel on layer 0 (grass)
		if (paintRed)
			TerrainPaint::paint(ltc, 0.0f, 0.0f, /*Clay*/1, 200.0f, 1.0f, 1.0f);
		else
			// A band, not a disc: a straight edge in the mirror is unmistakable,
			// and its POSITION is what proves the sample follows the hit point.
			for (float z = -60.0f; z <= 60.0f; z += 3.0f)
				TerrainPaint::paint(ltc, 0.0f, z, /*Clay*/1, 9.0f, 2.0f, 1.0f);
		reg.emplace<TerrainComponent>(land, ltc);
		reg.emplace<MaterialComponent>(land, MaterialComponent{ lmId });

		MaterialAsset mirror;
		mirror.type = HE::AssetType::Material;
		mirror.name = "GIReflLandscapeMirror";
		mirror.baseColor[0] = mirror.baseColor[1] = mirror.baseColor[2] = 0.9f;
		mirror.metallic  = 1.0f;
		// HE_DUMP_GIREFLROUGH overrides the mirror roughness: a near-mirror (the
		// default) never opens the glossy cone, so it cannot show the sampling
		// noise the GLOSSY tier is judged on. 0.3–0.5 is the band that does.
		mirror.roughness = 0.05f;
		if (const char* rr = std::getenv("HE_DUMP_GIREFLROUGH"); rr && *rr)
			mirror.roughness = static_cast<float>(std::atof(rr));
		const HE::UUID mirrorId = contentManager().registerMaterial(std::move(mirror));
		auto addMirror = [&](const char* name, glm::vec3 pos, float yawDeg, glm::vec3 scale)
		{
			auto e = m_editorWorld->createEntity(name);
			TransformComponent tf;
			tf.position = pos;
			tf.rotation = glm::vec3(0.0f, yawDeg, 0.0f);
			tf.scale    = scale;
			reg.emplace<TransformComponent>(e, tf);
			reg.emplace<MeshComponent>(e, MeshComponent{ HE::kDefaultCubeMeshId });
			reg.emplace<MaterialComponent>(e, MaterialComponent{ mirrorId });
		};
		// Camera-facing mirror: its reflected rays run straight back at the eye,
		// which SCREEN-space tracing cannot resolve by construction (SSR's own
		// facing gate rejects them and falls back to the sky cubemap). Only the
		// ray-traced GI reflection answers here — so this is the one that shows
		// whether a GI hit on the landscape carries the landscape's colour.
		addMirror("GIReflLandscapeMirror", glm::vec3(0.0f, 306.0f, -22.0f), 0.0f,
		          glm::vec3(24.0f, 12.0f, 0.4f));
		// Yawed mirror: its rays run ACROSS the frame and land on terrain that is
		// itself on screen — the case SSR can trace. Both techniques must show the
		// same painted colour here.
		addMirror("GIReflLandscapeMirrorAngled", glm::vec3(-24.0f, 305.0f, -12.0f), 55.0f,
		          glm::vec3(18.0f, 10.0f, 0.4f));

		// The headless dump renders from OnInit, BEFORE the main loop's
		// SceneSystems::tickWorld — without this the terrain has no chunk
		// entities yet and there is nothing for the rays to hit.
		TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
		HE_LOG_INFO(Editor, "%s",
			"EditorApplication: HE_DUMP_GIREFLLANDSCAPE witness scene added");
	}

	// ── Decal witness (HE_DUMP_DECALTEST=1): a grey floor slab with a red decal
	// projector box over its centre. In the deferred (tile) path the floor must
	// show a red patch exactly under the box; forward ignores decals (v1) — the
	// A/B diff isolates the projected pixels.
	if (const char* dt = std::getenv("HE_DUMP_DECALTEST"); dt && *dt && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		auto floorE = m_editorWorld->createEntity("DecalFloor");
		TransformComponent ftc;
		ftc.position = glm::vec3(0.0f, -0.1f, -8.0f);
		ftc.scale    = glm::vec3(30.0f, 0.2f, 30.0f);
		reg.emplace<TransformComponent>(floorE, ftc);
		reg.emplace<MeshComponent>(floorE, MeshComponent{ HE::kDefaultCubeMeshId });

		auto decalE = m_editorWorld->createEntity("DecalProjector");
		TransformComponent dtc;
		dtc.position = glm::vec3(0.0f, 0.0f, -8.0f);
		dtc.scale    = glm::vec3(5.0f, 2.0f, 5.0f);
		reg.emplace<TransformComponent>(decalE, dtc);
		DecalComponent dc;
		dc.color = glm::vec4(1.0f, 0.1f, 0.1f, 0.85f);
		reg.emplace<DecalComponent>(decalE, dc);
		HE_LOG_INFO(Editor, "%s",
			"EditorApplication: HE_DUMP_DECALTEST witness scene added");
	}

	// ── GPU-instancing witness (HE_DUMP_INSTANCETEST=<n>, default 8): n default
	// cubes in a row, same mesh, no material — exactly the run GeometryPass folds
	// into ONE DrawCall carrying n transforms. The image must show n cubes at n
	// distinct places (all of them stacked at the origin is the signature of a
	// wrong instance-matrix layout); the "dump counters" line below must show the
	// row costing one draw, not n. See docs/gpu-instancing-cross-backend-plan.md §5.
	if (const char* it = std::getenv("HE_DUMP_INSTANCETEST"); it && *it && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		const int n = std::clamp(std::atoi(it), 2, 64);
		for (int i = 0; i < n; ++i)
		{
			auto e = m_editorWorld->createEntity("InstCube" + std::to_string(i));
			TransformComponent tc;
			// A row along X, staggered in Y so a collapsed batch cannot be mistaken
			// for a correct one seen edge-on.
			tc.position = glm::vec3(-(n - 1) * 1.5f * 0.5f + i * 1.5f,
			                        1.0f + (i % 2) * 1.2f, -10.0f);
			tc.scale    = glm::vec3(1.0f);
			reg.emplace<TransformComponent>(e, tc);
			reg.emplace<MeshComponent>(e, MeshComponent{ HE::kDefaultCubeMeshId });
		}
		auto floorE = m_editorWorld->createEntity("InstFloor");
		TransformComponent ftc;
		ftc.position = glm::vec3(0.0f, -0.6f, -10.0f);
		ftc.scale    = glm::vec3(40.0f, 0.2f, 40.0f);
		reg.emplace<TransformComponent>(floorE, ftc);
		reg.emplace<MeshComponent>(floorE, MeshComponent{ HE::kDefaultCubeMeshId });
		HE_LOG_INFO(Editor, "%s",
			("EditorApplication: HE_DUMP_INSTANCETEST witness scene added ("
			 + std::to_string(n) + " cubes)").c_str());
	}

	// ── Local-light shadow witness (HE_DUMP_LOCALSHADOW=point|spot): a floor
	// slab + caster cube + ONE shadow-casting local light. Shot at midnight
	// (TOD=0) the local light dominates: the cube must throw a visible shadow
	// onto the floor away from the light. Before the local shadow maps this
	// floor stayed uniformly lit (local lights shone through geometry).
	if (const char* ls = std::getenv("HE_DUMP_LOCALSHADOW"); ls && *ls && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		// Isolate the witness: pre-existing scene lights lose their shadow flag so
		// the atlas holds ONLY the witness light's layers (deterministic layer 0).
		for (auto [e, plc] : reg.view<LightComponent>().each())
			plc.castsShadow = false;
		auto floorE = m_editorWorld->createEntity("LocalShadowFloor");
		TransformComponent ftc;
		ftc.position = glm::vec3(0.0f, 199.0f, -8.0f); // high above any loaded scene content
		ftc.scale    = glm::vec3(24.0f, 0.25f, 24.0f);
		reg.emplace<TransformComponent>(floorE, ftc);
		reg.emplace<MeshComponent>(floorE, MeshComponent{ HE::kDefaultCubeMeshId });
		// "...mat" variants (pointmat/spotmat/+off): the floor gets a NODE-GRAPH
		// material (custom shader → heLitP path), witnessing that CUSTOM materials
		// receive local-light shadows too — not just the built-in PBR pipeline.
		if (std::string(ls).find("mat") != std::string::npos)
		{
			MaterialAsset fm;
			fm.type = HE::AssetType::Material;
			fm.name = "LocalShadowFloorMat";
			HE::MaterialGraph g;
			const int out = g.addNode(HE::MatNodeType::Output);
			const int col = g.addNode(HE::MatNodeType::ConstColor);
			g.findNode(col)->p[0] = 0.8f; g.findNode(col)->p[1] = 0.8f; g.findNode(col)->p[2] = 0.8f;
			g.connect(col, 0, out, 0); // BaseColor → lit output (heLitP)
			fm.nodeGraphJson = HE::materialGraphToJson(g);
			const HE::MatShaderGen gen = HE::generateFragment(g);
			fm.customShaderFragGlsl = gen.glsl;
			fm.customShaderGBufGlsl = gen.glslGBuffer;
			fm.customShaderVertGlsl = gen.vertexBody;
			fm.customShaderDispGlsl = gen.displacementBody;
			fm.blendMode            = gen.blendMode;
			fm.domain               = gen.domain;
			reg.emplace<MaterialComponent>(floorE,
				MaterialComponent{ contentManager().registerMaterial(std::move(fm)) });
		}

		auto caster = m_editorWorld->createEntity("LocalShadowCaster");
		TransformComponent ctc;
		ctc.position = glm::vec3(0.0f, 200.25f, -8.0f);
		reg.emplace<TransformComponent>(caster, ctc);
		reg.emplace<MeshComponent>(caster, MeshComponent{ HE::kDefaultCubeMeshId });

		auto lightE = m_editorWorld->createEntity("LocalShadowLight");
		TransformComponent ltc;
		LightComponent lc;
		// "...off" control variant (pointoff/spotoff): identical scene WITHOUT the
		// shadow flag — the A/B image diff isolates exactly the shadowed pixels.
		std::string lsMode(ls);
		lc.castsShadow = lsMode.find("off") == std::string::npos;
		lc.intensity   = 8.0f;
		lc.range       = 40.0f;
		if (lsMode.rfind("spot", 0) == 0)
		{
			lc.type      = HE::LightType::Spot;
			lc.spotAngle = 70.0f;
			// Off to the side so the cast shadow lands NEXT to the cube in screen
			// space (on-axis it hides exactly behind the caster from this camera).
			ltc.position = glm::vec3(-3.0f, 206.0f, -3.0f);
			ltc.rotation = glm::vec3(-55.0f, 0.0f, 0.0f); // aim down-forward
		}
		else
		{
			lc.type      = HE::LightType::Point;
			ltc.position = glm::vec3(2.5f, 202.0f, -5.0f);
		}
		reg.emplace<TransformComponent>(lightE, ltc);
		reg.emplace<LightComponent>(lightE, lc);
		HE_LOG_INFO(Editor, "%s",
			"EditorApplication: HE_DUMP_LOCALSHADOW witness scene added");
	}

	// ── Many-lights witness (HE_DUMP_MANYLIGHTS=N[builtin]): a floor slab under
	// two rows of N small coloured point lights (default 16, max 64). The floor
	// carries a NODE-GRAPH material (heLitP), so with clustered forward lighting
	// every light leaves its pool; the 8-light window (HE_FORWARD_CLUSTER=0)
	// lights only a handful. "...builtin" drops the material — the built-in PBR
	// floor is the negative control on a backend whose built-in shader still
	// shades the window (Metal forward). Shot at midnight from above:
	//   he_shot.py out.png MANYLIGHTS=16 TOD=0 CAMY=207 CAMZ=2 PITCH=-38
	if (const char* ml = std::getenv("HE_DUMP_MANYLIGHTS"); ml && *ml && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		const std::string mlMode(ml);
		const int n = std::clamp(std::atoi(ml) > 1 ? std::atoi(ml) : 16, 1, 64);
		auto floorE = m_editorWorld->createEntity("ManyLightsFloor");
		TransformComponent ftc;
		ftc.position = glm::vec3(0.0f, 199.0f, -10.0f); // high above any loaded scene content
		ftc.scale    = glm::vec3(36.0f, 0.25f, 14.0f);
		reg.emplace<TransformComponent>(floorE, ftc);
		reg.emplace<MeshComponent>(floorE, MeshComponent{ HE::kDefaultCubeMeshId });
		if (mlMode.find("builtin") == std::string::npos)
		{
			MaterialAsset fm;
			fm.type = HE::AssetType::Material;
			fm.name = "ManyLightsFloorMat";
			HE::MaterialGraph g;
			const int out = g.addNode(HE::MatNodeType::Output);
			const int col = g.addNode(HE::MatNodeType::ConstColor);
			g.findNode(col)->p[0] = 0.8f; g.findNode(col)->p[1] = 0.8f; g.findNode(col)->p[2] = 0.8f;
			g.connect(col, 0, out, 0); // BaseColor → lit output (heLitP)
			fm.nodeGraphJson = HE::materialGraphToJson(g);
			const HE::MatShaderGen gen = HE::generateFragment(g);
			fm.customShaderFragGlsl = gen.glsl;
			fm.customShaderGBufGlsl = gen.glslGBuffer;
			fm.customShaderVertGlsl = gen.vertexBody;
			fm.customShaderDispGlsl = gen.displacementBody;
			fm.blendMode            = gen.blendMode;
			fm.domain               = gen.domain;
			// HE_DUMP_MATPRECOMPILE bakes the floor exactly as the exporter would
			// (Thema 123): with the clustered twin baked, the pak floor must show
			// every pool too, pixel-identical to the cross-compiled run.
			if (const char* pc = std::getenv("HE_DUMP_MATPRECOMPILE"); pc && *pc)
			{
				HE::MaterialShaderLibrary lib;
				for (HE::RendererBackend rb : { HE::RendererBackend::OpenGL, HE::RendererBackend::Metal })
				{
					MaterialShaderVariant var;
					std::string error;
					std::vector<std::string> warnings;
					if (HE::bakeMaterialShaderVariant(lib, rb, gen.glsl, gen.vertexBody, var, error, warnings))
						fm.precompiledShaders.push_back(std::move(var));
				}
			}
			reg.emplace<MaterialComponent>(floorE,
				MaterialComponent{ contentManager().registerMaterial(std::move(fm)) });
		}
		const int perRow = (n + 1) / 2;
		for (int i = 0; i < n; ++i)
		{
			const int row = i / perRow, col = i % perRow;
			auto lightE = m_editorWorld->createEntity("ManyLights" + std::to_string(i));
			TransformComponent ltc;
			ltc.position = glm::vec3((col - (perRow - 1) * 0.5f) * 3.0f, 200.0f, -7.0f - row * 5.0f);
			LightComponent lc;
			lc.type      = HE::LightType::Point;
			lc.intensity = 6.0f;
			lc.range     = 2.4f;
			// Distinct hues around the wheel, so a missing pool is easy to name.
			const float h = static_cast<float>(i) / static_cast<float>(n) * 6.0f;
			lc.color = glm::clamp(glm::vec3(std::abs(h - 3.0f) - 1.0f,
			                                2.0f - std::abs(h - 2.0f),
			                                2.0f - std::abs(h - 4.0f)), 0.0f, 1.0f);
			reg.emplace<TransformComponent>(lightE, ltc);
			reg.emplace<LightComponent>(lightE, lc);
		}
		HE_LOG_INFO(Editor, "%s",
			("EditorApplication: HE_DUMP_MANYLIGHTS witness scene added ("
			 + std::to_string(n) + " point lights)").c_str());
	}

	// ── Light-on-the-same-entity witness (HE_DUMP_LIGHTONMESH=…) ─────────────
	// Two identical cubes left/right of ONE point light that sits on its own
	// entity: both must be lit the same. The mode string then attaches a SECOND
	// light to the RIGHT cube's own entity — the case where an entity carries a
	// LightComponent AND a MeshComponent (a lamp model with its lamp light):
	//   "control" — nothing attached (the A/B baseline)
	//   "point"   — a tiny point light (intensity 0.01, range 1) on the cube, so
	//               it changes nothing about the illumination; if the cube goes
	//               dark, merely HAVING a light on the entity is what did it
	//   "dir"     — a directional light on the cube instead. Directional light
	//               ignores position, so "the mesh can't light its own convex
	//               hull from its own pivot" cannot explain a dark result.
	//   "…shadow" — the attached light also casts shadows (isolates the local
	//               shadow atlas from the light window/cluster bookkeeping).
	if (const char* lm = std::getenv("HE_DUMP_LIGHTONMESH"); lm && *lm && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		const std::string mode(lm);
		// Isolate the witness the way LOCALSHADOW does: no pre-existing scene
		// light may cast, so the atlas holds only what this scene puts in it.
		for (auto [e, plc] : reg.view<LightComponent>().each())
			plc.castsShadow = false;

		auto slab = m_editorWorld->createEntity("LightOnMeshFloor");
		TransformComponent ftc;
		ftc.position = glm::vec3(0.0f, 399.0f, -8.0f); // high above any loaded scene content
		ftc.scale    = glm::vec3(24.0f, 0.25f, 24.0f);
		reg.emplace<TransformComponent>(slab, ftc);
		MeshComponent fmc{ HE::kDefaultCubeMeshId };
		// "…norecv": the FLOOR stops receiving shadows. Everything else about the
		// frame is identical, so the cube shadows on it must disappear and nothing
		// may change — the A/B for receivesShadow that a default-true render
		// cannot give, since true is a no-op by construction.
		fmc.receivesShadow = mode.find("norecv") == std::string::npos;
		reg.emplace<MeshComponent>(slab, fmc);

		auto cube = [&](const char* name, float x)
		{
			auto e = m_editorWorld->createEntity(name);
			TransformComponent tc;
			tc.position = glm::vec3(x, 400.5f, -8.0f);
			reg.emplace<TransformComponent>(e, tc);
			reg.emplace<MeshComponent>(e, MeshComponent{ HE::kDefaultCubeMeshId });
			return e;
		};
		cube("LightOnMeshLeft", -3.0f);              // control cube
		const Entity right = cube("LightOnMeshRight", 3.0f); // carries the attached light

		// The one light that actually illuminates the scene — its OWN entity.
		// "lamp" drops it: there the ONLY light in the scene is the one sitting on
		// the right cube's entity, which is the "a lamp model carries its own
		// light" case in its purest form.
		const bool lamp = mode.rfind("lamp", 0) == 0;
		if (!lamp)
		{
			auto lightE = m_editorWorld->createEntity("LightOnMeshKeyLight");
			TransformComponent ktc;
			ktc.position = glm::vec3(0.0f, 403.0f, -5.0f);
			LightComponent klc;
			klc.type      = HE::LightType::Point;
			klc.intensity = 2.0f;
			klc.range     = 25.0f;
			// "…ks": the key light casts shadows too, so the atlas holds TWO
			// layers and a mixed-up layer index would show as one cube going dark.
			klc.castsShadow = mode.find("ks") != std::string::npos;
			reg.emplace<TransformComponent>(lightE, ktc);
			reg.emplace<LightComponent>(lightE, klc);
		}

		if (mode.rfind("control", 0) != 0)
		{
			LightComponent alc;
			alc.castsShadow = mode.find("shadow") != std::string::npos;
			if (mode.rfind("dir", 0) == 0)
			{
				alc.type      = HE::LightType::Directional;
				alc.intensity = 1.5f;
				// Left at the default rotation ON PURPOSE: the light then travels
				// along -Z and lands on the camera-facing (+Z) faces of BOTH
				// cubes, so the two stay geometrically identical and the only
				// difference between them is which entity owns the light.
			}
			else
			{
				alc.type      = HE::LightType::Point;
				// "lamp" = a light that is meant to light the room from a mesh
				// entity; the other modes keep it negligible so that PRESENCE,
				// not brightness, is the only variable.
				alc.intensity = lamp ? 2.0f : 0.01f;
				alc.range     = lamp ? 25.0f : 1.0f;
			}
			reg.emplace<LightComponent>(right, alc);
		}
		HE_LOG_INFO(Editor, "%s",
			("EditorApplication: HE_DUMP_LIGHTONMESH witness scene added (" + mode + ")").c_str());
	}

	// ── Landscape layer-blend witness (HE_DUMP_LANDSCAPELAYERS=1) ────────────
	// A flat landscape with a THREE-LAYER material (red / green / blue) and a
	// painted weightmap: a green disc in the middle of a red field, with a blue
	// stripe. Proves the whole chain — layer-blend codegen → per-draw weightmap
	// binding → painted weights — lands on pixels, and the three colours make a
	// wrong channel obvious at a glance.
	//
	// HE_DUMP_LAYEREDIT (below, AFTER WarmupMaterials) then re-authors that
	// material's layers the way the Material Editor does — the "the blend works
	// exactly once" case.
	//
	// HE_DUMP_LANDSCAPELAYERS=8 is the eight-layer variant (Thema 158): the same
	// three discs plus yellow (layer 3, page 0), magenta (4), white (6) and
	// orange (7) — the last three on the weightmap's SECOND page, which the
	// renderer uploads as the right half of the one heLandscapeWeights texture.
	// =12 adds lime (8), pink (9), brown (10) and navy (11) on the THIRD page,
	// the right third of a 3:1 texture.
	if (const char* ll = std::getenv("HE_DUMP_LANDSCAPELAYERS"); ll && *ll && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();

		MaterialAsset lm;
		lm.type = HE::AssetType::Material;
		lm.name = "LayerBlendWitness";
		HE::MaterialGraph g;
		const int out = g.addNode(HE::MatNodeType::Output);
		const int lb  = g.addNode(HE::MatNodeType::LandscapeLayerBlend);
		const bool twelve = std::string_view(ll) == "12";
		const bool eight  = twelve || std::string_view(ll) == "8";
		g.findNode(lb)->s = twelve ? "Red\nGreen\nBlue\nYellow\nMagenta\nCyan\nWhite\nOrange\nLime\nPink\nBrown\nNavy"
		                  : eight  ? "Red\nGreen\nBlue\nYellow\nMagenta\nCyan\nWhite\nOrange"
		                           : "Red\nGreen\nBlue";
		const float rgb[12][3] = { { 0.90f, 0.10f, 0.10f },
		                           { 0.10f, 0.85f, 0.15f },
		                           { 0.15f, 0.25f, 0.95f },
		                           { 0.95f, 0.90f, 0.10f },
		                           { 0.90f, 0.10f, 0.90f },
		                           { 0.10f, 0.90f, 0.90f },
		                           { 0.95f, 0.95f, 0.95f },
		                           { 0.95f, 0.50f, 0.05f },
		                           { 0.60f, 0.95f, 0.10f },
		                           { 1.00f, 0.60f, 0.75f },
		                           { 0.45f, 0.25f, 0.10f },
		                           { 0.05f, 0.05f, 0.40f } };
		for (int i = 0; i < (twelve ? 12 : eight ? 8 : 3); ++i)
		{
			const int c = g.addNode(HE::MatNodeType::ConstColor);
			g.findNode(c)->p[0] = rgb[i][0];
			g.findNode(c)->p[1] = rgb[i][1];
			g.findNode(c)->p[2] = rgb[i][2];
			g.connect(c, 0, lb, i);
		}
		g.connect(lb, 0, out, HE::kMatOutputBaseColorPin);
		lm.nodeGraphJson = HE::materialGraphToJson(g);
		const HE::MatShaderGen gen = HE::generateFragment(g);
		lm.customShaderFragGlsl = gen.glsl;
		lm.customShaderGBufGlsl = gen.glslGBuffer;
		lm.customShaderVertGlsl = gen.vertexBody;
		lm.customShaderDispGlsl = gen.displacementBody;
		lm.blendMode            = gen.blendMode;
		lm.domain               = gen.domain;
		lm.graphLayerNames      = gen.layerNames;
		const HE::UUID lmId = contentManager().registerMaterial(std::move(lm));
		s_layerMatId = lmId;

		auto land = m_editorWorld->createEntity("LayerLandscape");
		TransformComponent ltf;
		// HE_DUMP_LANDY moves the witness landscape off y=300 (Thema 159: the GI
		// G-buffer stores world positions as half floats, quantised by height).
		const char* landY = std::getenv("HE_DUMP_LANDY");
		ltf.position = glm::vec3(0.0f, landY && *landY ? static_cast<float>(std::atof(landY)) : 300.0f, 0.0f); // clear of any loaded scene
		reg.emplace<TransformComponent>(land, ltf);
		TerrainComponent ltc;
		ltc.sizeX = ltc.sizeZ = 100.0f;
		ltc.resolution = 33;      // already 2ⁿ+1 → no resample
		ltc.heightScale = 0.0f;   // flat: the colours are the whole point
		ltc.seed = 0;
		ltc.weightRes = 128;
		ltc.dirty = true;
		TerrainPaint::ensureWeightmap(ltc);
		TerrainPaint::paint(ltc,   0.0f,  0.0f, /*Green*/1, 22.0f, 6.0f, 1.0f);
		TerrainPaint::paint(ltc, -34.0f, 20.0f, /*Blue*/ 2, 12.0f, 4.0f, 1.0f);
		if (eight)
		{
			TerrainPaint::paint(ltc,  34.0f, -30.0f, /*Yellow*/  3, 9.0f, 3.0f, 1.0f);
			TerrainPaint::paint(ltc,  34.0f,  30.0f, /*Magenta*/ 4, 9.0f, 3.0f, 1.0f);
			TerrainPaint::paint(ltc, -34.0f, -30.0f, /*White*/   6, 9.0f, 3.0f, 1.0f);
			TerrainPaint::paint(ltc,   0.0f,  40.0f, /*Orange*/  7, 7.0f, 2.0f, 1.0f);
		}
		if (twelve)   // the third weight page: the right third of the 3:1 map
		{
			TerrainPaint::paint(ltc,   0.0f, -36.0f, /*Lime*/    8, 7.0f, 2.0f, 1.0f);
			TerrainPaint::paint(ltc, -36.0f,  -5.0f, /*Pink*/    9, 7.0f, 3.0f, 1.0f);
			TerrainPaint::paint(ltc,  34.0f,   0.0f, /*Brown*/  10, 8.0f, 2.0f, 1.0f);
			TerrainPaint::paint(ltc,  20.0f,  46.0f, /*Navy*/   11, 4.0f, 2.0f, 1.0f);
		}
		reg.emplace<TerrainComponent>(land, ltc);
		reg.emplace<MaterialComponent>(land, MaterialComponent{ lmId });
		// The headless dump renders from OnInit, BEFORE the main loop's
		// SceneSystems::tickWorld — without this the terrain has no chunk
		// entities yet and there is simply nothing to draw.
		TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_LANDSCAPELAYERS witness landscape added "
			"(%d layers, weightmap %ux%u)", twelve ? 12 : eight ? 8 : 3,
			static_cast<unsigned>(TerrainPaint::weightPageCount(ltc)) * ltc.weightRes,
			ltc.weightRes);
	}

	// ── GI height-field shadow witness (HE_DUMP_GIHFTEST=1) ─────────────────────
	// A 300 m landscape with hills (a ridge, two rounded hills) and three crates standing on it, default
	// material. With GI on, the sun shadows of the hills on the ground and on each other come from the RT
	// mask; scripts/he_gi_hf_check.py dumps it with the landscape traced as meshes and as a height field
	// (HE_GI_HEIGHTFIELD=0/1) and diffs the pictures. Use HE_DUMP_SKYTEST with a low TOD for long shadows.
	if (const char* hw = std::getenv("HE_DUMP_GIHFTEST"); hw && *hw && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		auto land = m_editorWorld->createEntity("GiHfLandscape");
		reg.emplace<TransformComponent>(land, TransformComponent{});
		TerrainComponent ltc;
		ltc.sizeX = ltc.sizeZ = 300.0f;
		ltc.resolution  = 257;
		ltc.heightScale = 0.0f;
		ltc.seed        = 0;
		ltc.dirty       = true;
		ltc.sculptHeights.resize(static_cast<size_t>(ltc.resolution) * ltc.resolution);
		auto hillAt = [&](float x, float z) {
			auto bump = [](float x, float z, float cx, float cz, float r, float h) {
				const float d = std::sqrt((x - cx) * (x - cx) + (z - cz) * (z - cz)) / r;
				return d >= 1.0f ? 0.0f : h * 0.5f * (1.0f + std::cos(d * 3.14159265f));
			};
			float h = 1.5f * std::sin(x * 0.05f) * std::cos(z * 0.04f);
			h += bump(x, z, -40.0f, -30.0f, 70.0f, 28.0f);
			h += bump(x, z,  50.0f,  40.0f, 45.0f, 16.0f);
			// a ridge along X at z = 60
			h += 22.0f * std::exp(-((z - 60.0f) * (z - 60.0f)) / (2.0f * 8.0f * 8.0f)) * (0.5f + 0.5f * std::cos(x * 0.03f));
			return h;
		};
		for (uint32_t zi = 0; zi < ltc.resolution; ++zi)
			for (uint32_t xi = 0; xi < ltc.resolution; ++xi)
			{
				const float x = -150.0f + 300.0f * float(xi) / float(ltc.resolution - 1);
				const float z = -150.0f + 300.0f * float(zi) / float(ltc.resolution - 1);
				ltc.sculptHeights[static_cast<size_t>(zi) * ltc.resolution + xi] = hillAt(x, z);
			}
		reg.emplace<TerrainComponent>(land, ltc);
		const glm::vec2 crates[3] = { { -100.0f, 20.0f }, { 20.0f, -60.0f }, { 90.0f, 80.0f } };
		for (const glm::vec2& c : crates)
		{
			auto e = m_editorWorld->createEntity("GiHfCrate");
			TransformComponent tc;
			tc.position = glm::vec3(c.x, hillAt(c.x, c.y) + 2.0f, c.y);
			tc.scale    = glm::vec3(4.0f);
			reg.emplace<TransformComponent>(e, tc);
			reg.emplace<MeshComponent>(e, MeshComponent{ HE::kDefaultCubeMeshId });
		}
		TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);   // the dump renders before the first tick
		HE_LOG_INFO(Editor, "%s", "EditorApplication: HE_DUMP_GIHFTEST landscape with hills and three crates added");
	}

	// ── Texture-array witness (HE_DUMP_TEXARRAY=1, Thema 158 Schritt 3) ──────
	// A flat 100 m landscape at y=300 with an UNLIT graph material that reads the
	// three engine texture arrays (T_Landscape_{Albedo,Normal,Mask}_Array, five
	// slices each) plus one plain 2D texture — all four heTexP slots live, three
	// of them sampler2DArray. Five stripes across U = slices 0..4 (Grass, Dirt,
	// Rock, Snow, WetGround); four bands across V = Albedo array / Normal array /
	// Mask array / the 2D Rock albedo. Unlit, so the frame IS the sampled texels
	// and no lighting difference between backends can fake or hide a slice.
	// HE_DUMP_TEXARRAY=slice2 is the negative control: every stripe reads slice 2
	// (Rock), so only the stripes that were NOT Rock may change. =fallback swaps
	// the bands for the mismatch paths (missing array, 2D asset in an array slot,
	// array asset in a 2D slot) — see below.
	if (const char* ta = std::getenv("HE_DUMP_TEXARRAY"); ta && *ta && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		const bool fixedSlice = std::string_view(ta) == "slice2";

		HE::MaterialGraph g;
		const int out = g.addNode(HE::MatNodeType::Output);
		g.findNode(out)->p[0] = 0.0f; // unlit
		const int raw = g.addNode(HE::MatNodeType::UV);           // 0..1 over the terrain
		const int uvT = g.addNode(HE::MatNodeType::UV);           // the texture's tiling
		g.findNode(uvT)->p[0] = g.findNode(uvT)->p[1] = 10.0f;
		const int split = g.addNode(HE::MatNodeType::SplitRGBA);
		g.connect(raw, 0, split, 0);
		// slice = u * 5 - 0.5: rounded to the nearest layer by the node, that is
		// floor(u * 5) — five equal stripes, one per slice.
		int slice = -1;
		if (fixedSlice)
		{
			slice = g.addNode(HE::MatNodeType::ConstFloat);
			g.findNode(slice)->p[0] = 2.0f;
		}
		else
		{
			const int five = g.addNode(HE::MatNodeType::ConstFloat);
			g.findNode(five)->p[0] = 5.0f;
			const int half = g.addNode(HE::MatNodeType::ConstFloat);
			g.findNode(half)->p[0] = 0.5f;
			const int mul = g.addNode(HE::MatNodeType::Multiply);
			g.connect(split, 0, mul, 0);
			g.connect(five, 0, mul, 1);
			slice = g.addNode(HE::MatNodeType::Subtract);
			g.connect(mul, 0, slice, 0);
			g.connect(half, 0, slice, 1);
		}
		// HE_DUMP_TEXARRAY=fallback drives every MISMATCH path instead: band 1 reads a
		// missing array (→ the backend's white array), band 2 a plain 2D asset through
		// an array slot (→ a one-slice array, every slice clamped to 0 = Rock), band 3
		// the real albedo array, band 4 that ARRAY asset through a 2D slot (→ slice 0,
		// Grass, in every stripe).
		const bool fallback = std::string_view(ta) == "fallback";
		const char* kArrays[3] = { "Engine/Textures/Landscape/T_Landscape_Albedo_Array.hasset",
		                           "Engine/Textures/Landscape/T_Landscape_Normal_Array.hasset",
		                           "Engine/Textures/Landscape/T_Landscape_Mask_Array.hasset" };
		if (fallback)
		{
			kArrays[0] = "Engine/Textures/Landscape/T_Landscape_Missing_Array.hasset";
			kArrays[1] = "Engine/Textures/Landscape/T_Landscape_Rock_Albedo.hasset";
			kArrays[2] = "Engine/Textures/Landscape/T_Landscape_Albedo_Array.hasset";
		}
		int band[4];
		for (int i = 0; i < 3; ++i)
		{
			band[i] = g.addNode(HE::MatNodeType::TextureArraySample);
			g.findNode(band[i])->s = kArrays[i];
			g.connect(uvT, 0, band[i], 0);
			g.connect(slice, 0, band[i], 1);
		}
		band[3] = g.addNode(HE::MatNodeType::TextureSample);
		g.findNode(band[3])->s = fallback ? "Engine/Textures/Landscape/T_Landscape_Albedo_Array.hasset"
		                                  : "Engine/Textures/Landscape/T_Landscape_Rock_Albedo.hasset";
		g.connect(uvT, 0, band[3], 0);
		// Normal Map Array on the Normal pin: compiled and bound on every backend
		// even though an unlit frame does not show it.
		const int nrm = g.addNode(HE::MatNodeType::NormalMapArraySample);
		g.findNode(nrm)->s = kArrays[1];
		g.connect(uvT, 0, nrm, 0);
		g.connect(slice, 0, nrm, 1);
		g.connect(nrm, 0, out, HE::kMatOutputNormalPin);
		// Bands across V: v < 0.25 → Albedo, < 0.5 → Normal, < 0.75 → Mask, else 2D.
		int pick = band[3];
		for (int i = 2; i >= 0; --i)
		{
			const int edge = g.addNode(HE::MatNodeType::ConstFloat);
			g.findNode(edge)->p[0] = 0.25f * static_cast<float>(i + 1);
			const int less = g.addNode(HE::MatNodeType::Less);
			g.connect(split, 1, less, 0);
			g.connect(edge, 0, less, 1);
			const int sel = g.addNode(HE::MatNodeType::If);
			g.connect(less, 0, sel, 0);
			g.connect(band[i], 0, sel, 1);
			g.connect(pick, 0, sel, 2);
			pick = sel;
		}
		g.connect(pick, 0, out, HE::kMatOutputBaseColorPin);

		MaterialAsset am;
		am.type = HE::AssetType::Material;
		am.name = "TextureArrayWitness";
		am.nodeGraphJson = HE::materialGraphToJson(g);
		const HE::MatShaderGen gen = HE::generateFragment(g);
		am.customShaderFragGlsl = gen.glsl;
		am.customShaderGBufGlsl = gen.glslGBuffer;
		am.customShaderVertGlsl = gen.vertexBody;
		am.customShaderDispGlsl = gen.displacementBody;
		am.blendMode            = gen.blendMode;
		am.domain               = gen.domain;
		am.graphTexturePaths    = gen.textures;
		const HE::UUID amId = contentManager().registerMaterial(std::move(am));

		auto land = m_editorWorld->createEntity("TextureArrayLandscape");
		TransformComponent ltf;
		ltf.position = glm::vec3(0.0f, 300.0f, 0.0f); // clear of any loaded scene
		reg.emplace<TransformComponent>(land, ltf);
		TerrainComponent ltc;
		ltc.sizeX = ltc.sizeZ = 100.0f;
		ltc.resolution = 33;
		ltc.heightScale = 0.0f;
		ltc.seed = 0;
		ltc.dirty = true;
		reg.emplace<TerrainComponent>(land, ltc);
		reg.emplace<MaterialComponent>(land, MaterialComponent{ amId });
		TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_TEXARRAY witness landscape added "
			"(%s, %zu graph textures, array mask %u)",
			fallback ? "fallback paths" : fixedSlice ? "slice 2 everywhere" : "slices 0..4",
			gen.textures.size(), gen.textureArrayMask);
	}

	// ── Texture-bombing witness (HE_DUMP_TEXBOMB=1, Thema 158 Schritt 4) ─────
	// The same flat, UNLIT 100 m landscape as HE_DUMP_TEXARRAY: five stripes across
	// U = slices 0..4 of the engine arrays, texture tiling 10. Four bands across V:
	//   1  the PLAIN Albedo array read — the reference, it repeats every tile;
	//   2  the Albedo array through Texture Array Bombing;
	//   3  (N.x, height, N.z) — the Normal Map Array Bombing output's world X/Z
	//      packed around the bombed Mask's height (B). The placeholder normal IS the
	//      height's slope, so the image gradient of G must follow R and B in every
	//      hex: a hex whose normal were turned the wrong way, or read on another
	//      grid, breaks that correlation;
	//   4  the Mask array through Texture Array Bombing.
	// =off is the negative control for the repetition measure (bands 2..4 read
	// plainly), =seed7 moves every bombed hex (band 1 must stay put), =mismatch
	// reads the normal on another seed than the height (the correlation must drop).
	if (const char* tb = std::getenv("HE_DUMP_TEXBOMB"); tb && *tb && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		const std::string_view mode(tb);
		const bool off      = mode == "off";
		const float seed    = mode == "seed7" ? 7.0f : 0.0f;
		const float nrmSeed = mode == "mismatch" ? seed + 1.0f : seed;

		HE::MaterialGraph g;
		const int out = g.addNode(HE::MatNodeType::Output);
		g.findNode(out)->p[0] = 0.0f; // unlit
		const int raw = g.addNode(HE::MatNodeType::UV);
		const int uvT = g.addNode(HE::MatNodeType::UV);
		g.findNode(uvT)->p[0] = g.findNode(uvT)->p[1] = 10.0f;
		const int split = g.addNode(HE::MatNodeType::SplitRGBA);
		g.connect(raw, 0, split, 0);
		auto constF = [&](float v) {
			const int c = g.addNode(HE::MatNodeType::ConstFloat);
			g.findNode(c)->p[0] = v;
			return c;
		};
		// slice = u * 5 - 0.5 → floor(u * 5) after the node's rounding.
		const int mul5 = g.addNode(HE::MatNodeType::Multiply);
		g.connect(split, 0, mul5, 0);
		g.connect(constF(5.0f), 0, mul5, 1);
		const int slice = g.addNode(HE::MatNodeType::Subtract);
		g.connect(mul5, 0, slice, 0);
		g.connect(constF(0.5f), 0, slice, 1);
		auto read = [&](HE::MatNodeType bombed, HE::MatNodeType plain, const char* path, float s) {
			const int n = g.addNode(off ? plain : bombed);
			g.findNode(n)->s = path;
			if (!off) g.findNode(n)->p[2] = s;
			g.connect(uvT, 0, n, 0);
			g.connect(slice, 0, n, 1);
			return n;
		};
		const char* kAlb = "Engine/Textures/Landscape/T_Landscape_Albedo_Array.hasset";
		const char* kNrm = "Engine/Textures/Landscape/T_Landscape_Normal_Array.hasset";
		const char* kMsk = "Engine/Textures/Landscape/T_Landscape_Mask_Array.hasset";
		int band[4];
		band[0] = g.addNode(HE::MatNodeType::TextureArraySample);
		g.findNode(band[0])->s = kAlb;
		g.connect(uvT, 0, band[0], 0);
		g.connect(slice, 0, band[0], 1);
		band[1] = read(HE::MatNodeType::TextureArrayBombSample, HE::MatNodeType::TextureArraySample, kAlb, seed);
		band[3] = read(HE::MatNodeType::TextureArrayBombSample, HE::MatNodeType::TextureArraySample, kMsk, seed);
		const int nrm = read(HE::MatNodeType::NormalMapArrayBombSample, HE::MatNodeType::NormalMapArraySample,
		                     kNrm, nrmSeed);
		// Band 3: (N.x * 0.5 + 0.5, height, N.z * 0.5 + 0.5).
		const int nSplit = g.addNode(HE::MatNodeType::SplitRGBA);
		g.connect(nrm, 0, nSplit, 0);
		const int mSplit = g.addNode(HE::MatNodeType::SplitRGBA);
		g.connect(band[3], 0, mSplit, 0);
		auto toUnit = [&](int pin) {
			const int m = g.addNode(HE::MatNodeType::Multiply);
			g.connect(nSplit, pin, m, 0);
			g.connect(constF(0.5f), 0, m, 1);
			const int a = g.addNode(HE::MatNodeType::Add);
			g.connect(m, 0, a, 0);
			g.connect(constF(0.5f), 0, a, 1);
			return a;
		};
		band[2] = g.addNode(HE::MatNodeType::Combine3);
		g.connect(toUnit(0), 0, band[2], 0);
		g.connect(mSplit, 2, band[2], 1);
		g.connect(toUnit(2), 0, band[2], 2);
		int pick = band[3];
		for (int i = 2; i >= 0; --i)
		{
			const int less = g.addNode(HE::MatNodeType::Less);
			g.connect(split, 1, less, 0);
			g.connect(constF(0.25f * static_cast<float>(i + 1)), 0, less, 1);
			const int sel = g.addNode(HE::MatNodeType::If);
			g.connect(less, 0, sel, 0);
			g.connect(band[i], 0, sel, 1);
			g.connect(pick, 0, sel, 2);
			pick = sel;
		}
		g.connect(pick, 0, out, HE::kMatOutputBaseColorPin);

		MaterialAsset am;
		am.type = HE::AssetType::Material;
		am.name = "TextureBombWitness";
		am.nodeGraphJson = HE::materialGraphToJson(g);
		const HE::MatShaderGen gen = HE::generateFragment(g);
		am.customShaderFragGlsl = gen.glsl;
		am.customShaderGBufGlsl = gen.glslGBuffer;
		am.customShaderVertGlsl = gen.vertexBody;
		am.customShaderDispGlsl = gen.displacementBody;
		am.blendMode            = gen.blendMode;
		am.domain               = gen.domain;
		am.graphTexturePaths    = gen.textures;
		const HE::UUID amId = contentManager().registerMaterial(std::move(am));

		auto land = m_editorWorld->createEntity("TextureBombLandscape");
		TransformComponent ltf;
		ltf.position = glm::vec3(0.0f, 300.0f, 0.0f);
		reg.emplace<TransformComponent>(land, ltf);
		TerrainComponent ltc;
		ltc.sizeX = ltc.sizeZ = 100.0f;
		ltc.resolution = 33;
		ltc.heightScale = 0.0f;
		ltc.seed = 0;
		ltc.dirty = true;
		reg.emplace<TerrainComponent>(land, ltc);
		reg.emplace<MaterialComponent>(land, MaterialComponent{ amId });
		TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
		size_t grids = 0;
		for (size_t at = gen.glsl.find("heBombGrid(n"); at != std::string::npos;
		     at = gen.glsl.find("heBombGrid(n", at + 1)) ++grids;
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_TEXBOMB witness landscape added "
			"(mode %s, %zu graph textures, array mask %u, %zu hex grid(s))",
			tb, gen.textures.size(), gen.textureArrayMask, grids);
	}

	// ── Foliage witness (HE_DUMP_FOLIAGETEST=<N>, Thema 163 Schritt 2c) ─────────
	// A flat landscape with ONE foliage layer of N instances of a built-in mesh,
	// so the cost of scattered vegetation (extract, cull, sort, batch, draw) has
	// a repeatable subject and the picture before/after a rendering change can
	// be compared. The instances are scattered here, synchronously, and the time
	// FoliageSystem took goes into the log together with the count it really
	// placed (the density is derived from N and the area, so it is N).
	//   HE_DUMP_FOLIAGESIZE=<m>        terrain side, default 400 m, centred on 0,0,0
	//   HE_DUMP_FOLIAGEDIST=<m>        drawDistance, default 1e6 (every instance
	//                                  is in range; a small value is the "only a
	//                                  part is in range" case)
	//   HE_DUMP_FOLIAGEMESH=cube|sphere  default cube
	//   HE_DUMP_FOLIAGESCALE=<min>,<max> instance scale, default 0.5,1.0
	//   HE_DUMP_FOLIAGESEED=<n>        scatter seed, default 42
	//   HE_DUMP_FOLIAGELOD=<from>[:mesh[:density]],...  detail levels, see below
	// The camera is the dump's own (HE_DUMP_CAMX/CAMY/CAMZ/PITCH/YAW); a view
	// over the middle of the field is CAMX=0 CAMY=40 CAMZ=-120 PITCH=-20.
	if (const char* ft = std::getenv("HE_DUMP_FOLIAGETEST"); ft && *ft && m_editorWorld)
	{
		auto envF = [](const char* k, float d)
		{ const char* v = std::getenv(k); return v && *v ? static_cast<float>(std::atof(v)) : d; };
		const long  want = std::max(1L, std::atol(ft));
		const float side = std::max(10.0f, envF("HE_DUMP_FOLIAGESIZE", 400.0f));
		const bool  sphere = [] { const char* m = std::getenv("HE_DUMP_FOLIAGEMESH");
		                          return m && std::string_view(m) == "sphere"; }();
		float scaleMin = 0.5f, scaleMax = 1.0f;
		if (const char* sc = std::getenv("HE_DUMP_FOLIAGESCALE"); sc && *sc)
		{
			const char* comma = std::strchr(sc, ',');
			scaleMin = static_cast<float>(std::atof(sc));
			scaleMax = comma ? static_cast<float>(std::atof(comma + 1)) : scaleMin;
		}

		auto& reg  = m_editorWorld->registry();
		auto  land = m_editorWorld->createEntity("FoliageTestField");
		reg.emplace<TransformComponent>(land, TransformComponent{});
		TerrainComponent ftc;
		ftc.sizeX = ftc.sizeZ = side;
		ftc.resolution  = 129;
		ftc.heightScale = 0.0f;    // flat: terrainHeightAt is 0 everywhere
		ftc.seed        = 0;
		ftc.dirty       = true;
		reg.emplace<TerrainComponent>(land, ftc);
		FoliageComponent fol;
		FoliageLayer&    fl = fol.layers[0];
		fl.meshAssetId  = sphere ? HE::UUID{ 257ULL, 1ULL } : HE::kDefaultCubeMeshId;
		// +0.5: the scatter takes int(area * density), and float rounding must
		// not cost the last instance.
		fl.density      = (static_cast<float>(want) + 0.5f) / (side * side);
		fl.seed         = static_cast<int>(envF("HE_DUMP_FOLIAGESEED", 42.0f));
		fl.minScale     = scaleMin;
		fl.maxScale     = scaleMax;
		fl.drawDistance = envF("HE_DUMP_FOLIAGEDIST", 1.0e6f);
		fl.dirty        = true;
		// HE_DUMP_FOLIAGEMAT=graph: the layer carries a node-graph material (one flat
		// magenta ConstColor, no animation) instead of the built-in PBR. A backend that
		// instances the batch with its built-in program draws it grey; one that keeps
		// the material draws it magenta, once per instance (Thema 163 Teil 2b, GL gate).
		// =wind adds a Wind Sway node on the WPO pin (the Foliage template's vertex), so
		// the batch exercises the instanced WPO vertex (Thema 182, 2e). The offset is
		// windSpeed * 0.1 m at the top of a 1 m bend: pin it with HE_DUMP_WINDSPEED and
		// HE_SKY_TIME (the graph's clock), and A/B against HE_GRAPH_INSTANCING=0.
		const char* fm = std::getenv("HE_DUMP_FOLIAGEMAT");
		const bool  windMat = fm && std::string_view(fm) == "wind";
		// =displace puts a constant height (HE_DUMP_DISPCONST metres, default 0.1) on the
		// Displacement pin: on a tessellating GL the batch must draw per instance as
		// patches, not as one GL_TRIANGLES instanced call a tessellation program rejects
		// (Thema 207, step 9). A/B against HE_TESSELLATION=0 (untessellated, instanced).
		const bool  dispMat = fm && std::string_view(fm) == "displace";
		// =masked cuts every other cell of an 8x8 checker out of each face (Masked blend mode, cutoff 0.5): the alpha-cut
		// foliage witness for the TAA / upscaler velocity behind the holes (Hive 356 step 6, HE_TAA_STATICVEL).
		const bool  maskMat = fm && std::string_view(fm) == "masked";
		if (fm && (std::string_view(fm) == "graph" || windMat || dispMat || maskMat))
		{
			MaterialAsset mat;
			mat.type = HE::AssetType::Material;
			mat.name = windMat ? "FoliageWindTest" : dispMat ? "FoliageDisplaceTest" : maskMat ? "FoliageMaskedTest" : "FoliageGraphTest";
			HE::MaterialGraph g;
			const int out = g.addNode(HE::MatNodeType::Output);
			const int col = g.addNode(HE::MatNodeType::ConstColor);
			g.findNode(col)->p[0] = 0.9f; g.findNode(col)->p[1] = 0.1f; g.findNode(col)->p[2] = 0.8f;
			g.connect(col, 0, out, 0);
			if (windMat)
				g.connect(g.addNode(HE::MatNodeType::WindSway), 0, out, HE::kMatOutputWPOPin);
			if (maskMat)
			{
				g.findNode(out)->p[1] = static_cast<float>(HE::MatBlendMode::Masked);
				g.findNode(out)->p[2] = 0.5f;
				const int uv = g.addNode(HE::MatNodeType::UV);   // explicit: an unwired UV pin may read zero
				const int ck = g.addNode(HE::MatNodeType::Checker);
				g.connect(uv, 0, ck, 0);
				g.connect(ck, 0, out, HE::kMatOutputOpacityPin);
			}
			if (dispMat)
			{
				const char* dc = std::getenv("HE_DUMP_DISPCONST");
				const int height = g.addNode(HE::MatNodeType::ConstFloat);
				g.findNode(height)->p[0] = (dc && *dc) ? static_cast<float>(std::atof(dc)) : 0.1f;
				g.connect(height, 0, out, HE::kMatOutputDisplacementPin);
				HE::MatTessSettings& t = g.findNode(out)->tess;
				t.maxFactor = 8.0f; t.fadeNear = 20.0f; t.fadeFar = 60.0f; t.maxDisplacement = 1.0f;
			}
			mat.nodeGraphJson = HE::materialGraphToJson(g);
			const HE::MatShaderGen gen = HE::generateFragment(g);
			mat.customShaderFragGlsl = gen.glsl;
			mat.customShaderGBufGlsl = gen.glslGBuffer;
			mat.customShaderVertGlsl = gen.vertexBody;
			mat.customShaderDispGlsl = gen.displacementBody;
			mat.blendMode            = gen.blendMode;
			mat.domain               = gen.domain;
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_FOLIAGEMAT=%s (vertex body %zu chars)",
			            fm, gen.vertexBody.size());
			fl.materialAssetId = contentManager().registerMaterial(std::move(mat));
		}
		// HE_DUMP_FOLIAGELOD=<from>[:cube|sphere|card[:density]],... adds detail levels
		// (Thema 182, 3a): e.g. "30:sphere,60:card:0.5". A level without a mesh only thins
		// the layer's. "card" is the engine's cross-card FILE, loaded here so the witness
		// also shows that it ships; the log line says whether it resolved.
		if (const char* fd = std::getenv("HE_DUMP_FOLIAGELOD"); fd && *fd)
		{
			std::string spec(fd);
			for (size_t at = 0; at < spec.size() && fl.lods.size() < FoliageLayer::kMaxLods;)
			{
				const size_t end = std::min(spec.find(',', at), spec.size());
				const std::string item = spec.substr(at, end - at);
				at = end + 1;
				FoliageLod d;
				d.distance = static_cast<float>(std::atof(item.c_str()));
				const size_t c1 = item.find(':');
				if (c1 != std::string::npos)
				{
					const size_t c2 = item.find(':', c1 + 1);
					const std::string mesh = item.substr(c1 + 1, c2 == std::string::npos ? std::string::npos : c2 - c1 - 1);
					if (mesh == "cube")   d.meshAssetId = HE::kDefaultCubeMeshId;
					if (mesh == "sphere")   // an engine FILE too: not resident until loaded
						d.meshAssetId = contentManager().loadAsset("Engine/Meshes/Sphere.hasset");
					if (mesh == "card")
					{
						const HE::UUID card = contentManager().loadAsset("Engine/Meshes/CrossCard.hasset");
						HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_FOLIAGELOD cross card %s",
						            card == HE::kEngineCrossCardMeshId ? "loaded with its engine UUID" : "NOT loaded");
						d.meshAssetId = HE::kEngineCrossCardMeshId;
					}
					if (c2 != std::string::npos) d.density = std::clamp(static_cast<float>(std::atof(item.c_str() + c2 + 1)), 0.0f, 1.0f);
				}
				fl.lods.push_back(d);
			}
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_FOLIAGELOD %zu level(s) from '%s'", fl.lods.size(), fd);
		}
		// HE_DUMP_FOLIAGEIMPOSTOR=<from>:<card path>:<material path> adds a baked impostor level
		// (Thema 331 S4): the card and its cut-out material are project files, loaded by
		// path, so the dump needs the project in the config (LastProjectPath). The log line
		// says whether the three assets (card, material, its atlas) resolved; this is how
		// the far level is seen on a backend the editor loop cannot drive headless (GL).
		if (const char* ip = std::getenv("HE_DUMP_FOLIAGEIMPOSTOR"); ip && *ip && fl.lods.size() < FoliageLayer::kMaxLods)
		{
			const std::string spec(ip);
			const size_t c1 = spec.find(':'), c2 = c1 == std::string::npos ? c1 : spec.find(':', c1 + 1);
			if (c2 != std::string::npos)
			{
				FoliageLod d;
				d.distance = static_cast<float>(std::atof(spec.c_str()));
				d.meshAssetId     = contentManager().loadAsset(spec.substr(c1 + 1, c2 - c1 - 1));
				d.materialAssetId = contentManager().loadAsset(spec.substr(c2 + 1));
				const MaterialAsset* im = contentManager().getMaterial(d.materialAssetId);
				const std::string atlas = im && !im->texturePaths.empty() ? im->texturePaths[0] : std::string{};
				const HE::UUID atlasId = atlas.empty() ? HE::UUID{} : contentManager().loadAsset(atlas);
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_FOLIAGEIMPOSTOR card %s, material %s, atlas '%s' %s",
				            d.meshAssetId == HE::UUID{} ? "NOT loaded" : "loaded",
				            d.materialAssetId == HE::UUID{} ? "NOT loaded" : "loaded", atlas.c_str(),
				            atlasId == HE::UUID{} ? "NOT loaded" : "loaded");
				fl.lods.push_back(d);
			}
		}
		reg.emplace<FoliageComponent>(land, fol);
		TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
		const auto t0 = std::chrono::steady_clock::now();
		FoliageSystem::update(*m_editorWorld);
		const double scatterMs = std::chrono::duration<double, std::milli>(
			std::chrono::steady_clock::now() - t0).count();
		const FoliageLayer& placedFol = reg.get<FoliageComponent>(land).layers[0];
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_FOLIAGETEST witness field added "
			"(%zu instances placed of %ld asked, %s, %.0f m square, scale %.2f-%.2f, "
			"drawDistance %.0f, scatter %.1f ms)",
			placedFol.cachedInstances.size(), want, sphere ? "sphere" : "cube", side,
			placedFol.minScale, placedFol.maxScale, placedFol.drawDistance, scatterMs);
	}

	// ── Auto landscape material witness (HE_DUMP_AUTOLAND, Thema 158 Schritt 5) ─
	// A 128 m landscape at y=300 whose relief is ANALYTIC, so every column's
	// expected layer is known: a flat plain (x < -24), a smoothstep ramp up to a
	// 40 m plateau (-24..8, slope 0 → ~62° → 0), the plateau (x > 8). Constant
	// along Z. Snow Height is moved to y=320 (the shipped default, 60 m, assumes a
	// terrain at y=0), so snow covers the plateau and the upper ramp, rock the
	// steep middle, grass/dirt and puddles the plain.
	//   =1 / lit   the SHIPPED asset, loaded by path (Engine/Materials/
	//              M_AutoLandscape.hasset — fixed UUID, Engine/ prefix, regenerate
	//              on load), through a Material Instance overriding Snow Height
	//   =nobomb    the same instance with the "Texture Bombing" switch off (its own
	//              permutation): the negative control for the repetition measure
	//   =masks     unlit, R = rock, G = snow, B = standing water (builder graph)
	//   =ground    unlit, R = dirt, G = wet ground, B = flat (builder graph)
	//   =normal    unlit, the final world normal * 0.5 + 0.5 (builder graph)
	//   =surface   unlit, R = AO, G = roughness (builder graph)
	//   =builtin   the same relief with the engine's default terrain material:
	//              the control that separates lighting/shadow differences
	//              between backends from the material's
	//   =plaingraph a lit graph material that is only a constant grey: the
	//              graph lighting path without textures or normal map
	// HE_DUMP_TILEWORLD=<pack file>[,<texture group 0..3>]: a TILE landscape in the dump scene (LandscapeWorldComponent, Thema 326),
	// through the editor's own runtime, provider and renderer. The pack is any landscape pack (landscape_gpu_check --write-pack
	// writes a small painted one). The tiles are streamed in before the capture, further down.
	if (const char* tw = std::getenv("HE_DUMP_TILEWORLD"); tw && *tw && m_editorWorld)
	{
		std::string packFile(tw);
		int group = 1;
		if (const size_t comma = packFile.rfind(','); comma != std::string::npos)
		{
			group = std::atoi(packFile.c_str() + comma + 1);
			packFile.resize(comma);
		}
		const Entity e = m_editorWorld->createEntity("TileLandscape");
		LandscapeWorldComponent lw;
		lw.pack = packFile;
		lw.textureGroup = group;
		m_editorWorld->registry().emplace<LandscapeWorldComponent>(e, lw);
	}
	if (const char* al = std::getenv("HE_DUMP_AUTOLAND"); al && *al && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		const std::string_view mode(al);
		const bool masks   = mode == "masks";
		const bool ground  = mode == "ground";
		const bool noBomb  = mode == "nobomb";
		const bool builtin = mode == "builtin";
		const bool normalV = mode == "normal";
		const bool surface = mode == "surface";
		const bool baseCol = mode == "basecolor";   // unlit albedo: what the far-landscape bake photographs
		// HE_DUMP_AUTOLANDGROUP=Forest|Grassland|Desert (Thema 233): the texture group the witness shows
		// (default Mountains = the shipped material). Its arrays are its own, so a group without them
		// in the cache or EngineContent draws the white fallback, like Mountains does without its own.
		const HE::AutoLandscapeGroup* group = &HE::autoLandscapeGroup(HE::AutoLandscapeGroupId::Mountains);
		if (const char* gn = std::getenv("HE_DUMP_AUTOLANDGROUP"); gn && *gn)
			for (const HE::AutoLandscapeGroup& g : HE::kAutoLandscapeGroups)
				if (std::string_view(gn) == g.name) group = &g;
		constexpr float kBaseY = 300.0f;
		// HE_DUMP_AUTOLANDHEIGHT / HE_DUMP_AUTOLANDRAMP (metres): the plateau height and the
		// width of the smoothstep ramp. The defaults (40 / 32) are the steep ramp every
		// earlier witness used; a gentle hillside (e.g. 12 / 48) shows how a puddle meets
		// a slope that bends slowly (Thema 180 Schritt 8).
		auto envMetres = [](const char* name, float def)
		{
			const char* v = std::getenv(name);
			const float f = (v && *v) ? static_cast<float>(std::atof(v)) : def;
			return f > 0.0f ? f : def;
		};
		const float kPlateau = envMetres("HE_DUMP_AUTOLANDHEIGHT", 40.0f);
		const float kRamp    = envMetres("HE_DUMP_AUTOLANDRAMP", 32.0f);
		const bool mixWitnessSnow = [] { const char* v = std::getenv("HE_DUMP_AUTOLANDMIX"); return v && *v && *v != '0'; }();
		const float snowHeight = kBaseY + (mixWitnessSnow ? 400.0f : 20.0f);   // the mix witness shows ground, not snow

		// HE_DUMP_AUTOLANDMIX=1 (Thema 233): the mix material on a terrain with groupMix on, Mountains in the
		// middle, Forest painted on the left and Desert on the right (placeholder fat arrays unless real ones
		// are in EngineContent). Needs the fat arrays: landscape_tex_gen <dir> --mix --from <group arrays>.
		const bool mixWitness = [] { const char* v = std::getenv("HE_DUMP_AUTOLANDMIX"); return v && *v && *v != '0'; }();
		HE::UUID amId{};
		std::string what;
		if (builtin)
			what = "default terrain material";
		else if (mode == "plaingraph" || mode == "rawconst")
		{
			// A lit graph material with nothing but a constant grey: the graph
			// lighting path (heLitP) without textures or a perturbed normal.
			// "rawconst": the same UNLIT with the colour (0.2, 0.4, 0.6), the oracle of HE_DUMP_RAWTEST.
			HE::MaterialGraph g;
			const int out = g.addNode(HE::MatNodeType::Output);
			const int col = g.addNode(HE::MatNodeType::ConstColor);
			if (mode == "rawconst")
			{
				g.findNode(out)->p[0] = 0.0f;
				g.findNode(col)->p[0] = 0.2f; g.findNode(col)->p[1] = 0.4f; g.findNode(col)->p[2] = 0.6f;
			}
			g.connect(col, 0, out, HE::kMatOutputBaseColorPin);
			MaterialAsset am;
			am.type = HE::AssetType::Material;
			am.name = "AutoLandscapePlainGraph";
			am.nodeGraphJson = HE::materialGraphToJson(g);
			amId = contentManager().registerMaterial(std::move(am));
			contentManager().regenerateMaterialFromGraph(amId);
			what = "plain lit graph material";
		}
		else if (masks || ground || normalV || surface || baseCol)
		{
			HE::AutoLandscapeGraph built = HE::buildAutoLandscapeGraph(
				masks   ? HE::AutoLandscapeView::MasksRockSnowWater :
				ground  ? HE::AutoLandscapeView::MasksDirtWet :
				baseCol ? HE::AutoLandscapeView::BaseColor :
				normalV ? HE::AutoLandscapeView::Normal : HE::AutoLandscapeView::Surface, group->id);
			for (HE::MatGraphNode& n : built.graph.nodes)
				if (n.type == HE::MatNodeType::ParamFloat && n.s == HE::kAutoLandscapeParamSnowHeight)
					n.p[0] = snowHeight;
			MaterialAsset am;
			am.type = HE::AssetType::Material;
			am.name = "AutoLandscapeMaskWitness";
			am.nodeGraphJson = HE::materialGraphToJson(built.graph);
			amId = contentManager().registerMaterial(std::move(am));
			contentManager().regenerateMaterialFromGraph(amId);
			what = masks ? "masks rock/snow/water" : ground ? "masks dirt/wet/flat"
			     : baseCol ? "unlit albedo" : normalV ? "final normal" : "AO/roughness";
		}
		else
		{
			// The mix witness is an instance of the mix material (Snow Height moved like the group ones).
			const char* parentPath = mixWitness ? HE::kAutoLandscapeMixMaterialPath : group->materialPath;
			const HE::UUID parentId = mixWitness ? HE::kAutoLandscapeMixMaterialId : group->materialId;
			const HE::UUID parent = contentManager().loadAsset(parentPath);
			MaterialAsset inst;
			inst.type = HE::AssetType::Material;
			inst.name = "AutoLandscapeWitness";
			inst.parentMaterialPath       = parentPath;
			inst.graphParamNames          = { HE::kAutoLandscapeParamSnowHeight };
			inst.shaderParamData          = { snowHeight, 0.0f, 0.0f, 0.0f };
			inst.instanceOverriddenParams = { HE::kAutoLandscapeParamSnowHeight };
			if (noBomb)
			{
				inst.instanceSwitchNames  = { HE::kAutoLandscapeSwitchBombing };
				inst.instanceSwitchValues = { 0 };
			}
			amId = contentManager().registerMaterial(std::move(inst));
			contentManager().syncMaterialInstance(amId);
			what = std::string(parent == parentId ? "shipped asset" : "ASSET NOT FOUND")
			     + (mixWitness ? " (mix)" : std::string(" (") + group->name + ")")
			     + (noBomb ? ", bombing off" : ", bombing on");
		}

		auto land = m_editorWorld->createEntity("AutoLandscape");
		TransformComponent ltf;
		// HE_DUMP_AUTOLANDX=<m> (Thema 357): the witness landscape that far from the world origin along X, for the
		// world-position precision pictures (0 / 8700 / 45000). The camera follows with HE_DUMP_CAMX.
		const char* landX = std::getenv("HE_DUMP_AUTOLANDX");
		ltf.position = glm::vec3((landX && *landX) ? static_cast<float>(std::atof(landX)) : 0.0f, kBaseY, 0.0f);
		reg.emplace<TransformComponent>(land, ltf);
		TerrainComponent ltc;
		// HE_DUMP_AUTOLANDSIZE=<m>: a power of two, 128 (default) up to 2048: 4 .. 1024 chunks, for the cost of a page against
		// the size of the landscape the scratch world holds (Thema 333).
		float landSize = 128.0f;
		if (const char* ls = std::getenv("HE_DUMP_AUTOLANDSIZE"); ls && *ls)
			landSize = std::clamp(static_cast<float>(std::atof(ls)), 128.0f, 2048.0f);
		ltc.sizeX = ltc.sizeZ = landSize;
		ltc.resolution = static_cast<uint32_t>(landSize) + 1;   // 2^n + 1: no resample, one vertex per metre
		ltc.heightScale = 0.0f;
		ltc.seed = 0;
		ltc.sculptHeights.resize(static_cast<size_t>(ltc.resolution) * ltc.resolution);
		for (uint32_t zi = 0; zi < ltc.resolution; ++zi)
			for (uint32_t xi = 0; xi < ltc.resolution; ++xi)
			{
				const float x = -0.5f * landSize + static_cast<float>(xi);
				const float t = std::clamp((x + 24.0f) / kRamp, 0.0f, 1.0f);
				ltc.sculptHeights[static_cast<size_t>(zi) * ltc.resolution + xi] =
					kPlateau * t * t * (3.0f - 2.0f * t);
			}
		ltc.dirty = true;
		// HE_DUMP_TRAILTEST (Thema 328): the refined ground carries the trails as real geometry; one vertex per metre
		// refined four times is the field's 0.25 m.
		// HE_DUMP_TRAILDRAG=<frames> (the cost witness, below) uses the same refined ground; HE_DUMP_TRAILTESS=1|2|4
		// overrides the factor (1 = no refinement, the baseline).
		const char* tdw = std::getenv("HE_DUMP_TRAILDRAG");
		const char* ttw = std::getenv("HE_DUMP_TRAILTEST");
		if ((tdw && *tdw && *tdw != '0') || (ttw && *ttw && *ttw != '0'))
		{
			const char* tf = std::getenv("HE_DUMP_TRAILTESS");
			ltc.tessellationFactor   = (tf && *tf) ? std::atoi(tf) : 4;
			ltc.tessellationDistance = 80.0f;
		}
		if (mixWitness)
		{
			ltc.weightRes = 256;
			TerrainPaint::ensureWeightmap(ltc);
			TerrainPaint::enableGroupMix(ltc, static_cast<int>(HE::AutoLandscapeGroupId::Mountains));
			TerrainPaint::paintGroup(ltc, -34.0f, 0.0f, static_cast<int>(HE::AutoLandscapeGroupId::Forest),    26.0f, 8.0f, 1.0f);
			TerrainPaint::paintGroup(ltc,  34.0f, 0.0f, static_cast<int>(HE::AutoLandscapeGroupId::Desert),    26.0f, 8.0f, 1.0f);
			TerrainPaint::paintGroup(ltc,   0.0f, 44.0f, static_cast<int>(HE::AutoLandscapeGroupId::Grassland), 16.0f, 8.0f, 1.0f);
		}
		reg.emplace<TerrainComponent>(land, ltc);
		if (!builtin) // without one, TerrainSystem attaches kDefaultTerrainMaterialId
			reg.emplace<MaterialComponent>(land, MaterialComponent{ amId });
		TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
		// HE_DUMP_TRAILTEST=1 (Thema 328 step 5b): over the snow plateau (x 12..60) and the plain (x -100..-30, sand)
		// boot-sized footprints along parallel lines (a press: a pit and nothing else), two tracks DRAGGED through
		// (z = -8 and z = -16: a groove with a heap on both sides) and a set-down tyre line (z = -22, a pit only). The
		// pose looks toward -Z. Stamped
		// once here; the scene tick heals them with the (calm) weather.
		if (const char* tt = std::getenv("HE_DUMP_TRAILTEST"); tt && *tt && *tt != '0')
		{
			HE::TrailField& tf = TrailSystem::runtime(*m_editorWorld).field;
			auto walk = [&](float x0, float x1, float z, HE::TrailSurface kind) {
				int i = 0;
				for (float x = x0; x < x1; x += 0.8f, ++i)
					tf.stampEllipse(x, z + ((i & 1) ? 0.25f : -0.25f), 0.4f, 0.17f, 0.0f, 0.9f, kind);
			};
			auto drag = [&](float x0, float x1, float z, HE::TrailSurface kind) {
				// One short segment per "frame", as gameplay will call it.
				for (float x = x0; x < x1; x += 0.35f)
					tf.plowCapsule(x, z, x + 0.35f, z, 0.35f, 0.7f, 0.55f, 0.55f, kind);
			};
			for (float z = -16.0f; z <= 16.0f; z += 4.0f)
			{
				if (z == -8.0f || z == -16.0f)
				{
					drag(12.0f, 60.0f, z, HE::TrailSurface::Snow);
					drag(-100.0f, -30.0f, z, HE::TrailSurface::Sand);
					continue;
				}
				walk(12.0f, 60.0f, z, HE::TrailSurface::Snow);
				walk(-100.0f, -30.0f, z, HE::TrailSurface::Sand);
			}
			tf.stampCapsule(12.0f, -22.0f, 60.0f, -22.0f, 0.3f, 0.8f, HE::TrailSurface::Snow);
			tf.stampCapsule(-100.0f, -22.0f, -30.0f, -22.0f, 0.3f, 0.8f, HE::TrailSurface::Sand);
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_TRAILTEST stamped %zu texels on %zu pages",
			            tf.activeTexels(), tf.pageCount());
		}
		const MaterialAsset* ma = contentManager().getMaterial(amId);
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_AUTOLAND witness landscape added "
			"(mode %s, %s, %zu graph textures, array mask %u, %zu params, snow at y=%.0f)",
			al, what.c_str(), ma ? ma->graphTexturePaths.size() : size_t(0),
			ma ? HE::matGlslTextureArrayMask(ma->customShaderFragGlsl) : 0u,
			ma ? ma->graphParamNames.size() : size_t(0), snowHeight);

		// HE_DUMP_AUTOLANDMESHES=tuft,pebble,rocka,rockb,rockc,snowdrift,fern,.. (Thema 180 Schritt 5, any kind's stem): a
		// Foliage component on this landscape with one layer per named kind, each filled by its
		// preset (LayerMeshPresets.h) and so drawn through the foliage cluster path. Every level
		// file is loaded here (engine files are not resident by themselves, and a mesh the
		// extractor cannot read gets no box, so its clusters would never cull); the log line says
		// how many levels came with their engine UUID. The presets assume a terrain at y=0:
		// Snow Drift's heightMin is moved up with the snow line of this witness.
		//   HE_DUMP_AUTOLANDMESHDENS=<f>   multiplies every layer's density (default 1): the two
		//                                  instance counts of the draw-count measurement
		//   HE_DUMP_AUTOLANDMESHSHADOW=0   no layer casts a shadow or counts for AO: the control for
		//                                  "the shadow and AO passes draw the instances" (an A/B on
		//                                  the same binary; the SHADOW knob does not switch every
		//                                  backend's pass off). =1 makes every layer cast and count.
		//   HE_DUMP_AUTOLANDMESHRULES=0    drops every layer's placement rules, so a rock stands on
		//                                  the plain too and its shadow falls on flat ground
		// Camera that shows plain, slope and plateau: CAMX=-30 CAMY=312 CAMZ=-50 PITCH=-18 YAW=30.
		if (const char* lm = std::getenv("HE_DUMP_AUTOLANDMESHES"); lm && *lm)
		{
			const char* ds = std::getenv("HE_DUMP_AUTOLANDMESHDENS");
			const float densMul = ds && *ds ? std::max(0.0f, static_cast<float>(std::atof(ds))) : 1.0f;
			FoliageComponent fol;
			const std::string spec(lm);
			int made = 0, levelsAsked = 0, levelsLoaded = 0;
			for (size_t at = 0; at < spec.size();)
			{
				const size_t end = std::min(spec.find(',', at), spec.size());
				std::string item = spec.substr(at, end - at);
				at = end + 1;
				for (char& ch : item) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
				// A kind's file stem, any case (tuft, pebble, rocka .. snowdrift, fern, foreststump,
				// fallenlog, mossrock, tallgrass, flowertuft, screechip).
				const HE::LayerMeshKind kindOfItem = HE::layerMeshKindOfStem(item);
				const HE::LayerMeshKind* kind = kindOfItem == HE::LayerMeshKind::Count ? nullptr : &kindOfItem;
				if (!kind) continue;
				FoliageLayer* layer = made == 0 ? &fol.layers[0] : fol.addLayer();
				if (!layer) break;
				++made;
				HE::applyLayerMeshPreset(*layer, *kind, group->id);   // the witness's HE_DUMP_AUTOLANDGROUP
				layer->density *= densMul;
				if (const char* ru = std::getenv("HE_DUMP_AUTOLANDMESHRULES"); ru && *ru && std::atoi(ru) == 0)
				{
					layer->slopeMin = 0.0f; layer->slopeMax = 1.0f;
					layer->heightMin = -FoliageLayer::kNoHeightLimit; layer->heightMax = FoliageLayer::kNoHeightLimit;
				}
				if (const char* sh = std::getenv("HE_DUMP_AUTOLANDMESHSHADOW"); sh && *sh)
				{
					const bool on = std::atoi(sh) != 0;
					layer->castsShadow = on; layer->contributesAO = on;
					if (on && layer->shadowDistance <= 0.0f) layer->shadowDistance = 60.0f;
				}
				if (*kind == HE::LayerMeshKind::SnowDrift)
					layer->heightMin = snowHeight + 6.0f;
				for (int n = 0; n < HE::layerMeshLevelCount(*kind); ++n)
				{
					++levelsAsked;
					const HE::UUID got = contentManager().loadAsset(HE::layerMeshLevelPath(*kind, n));
					if (got == HE::layerMeshLevelId(*kind, n)) ++levelsLoaded;
				}
			}
			reg.emplace<FoliageComponent>(land, fol);
			FoliageSystem::update(*m_editorWorld);
			const FoliageComponent& placed = reg.get<FoliageComponent>(land);
			size_t total = 0;
			std::string per;
			for (const FoliageLayer& pl : placed.layers)
			{
				total += pl.cachedInstances.size();
				per += (per.empty() ? "" : ", ") + pl.name + " " + std::to_string(pl.cachedInstances.size());
			}
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_AUTOLANDMESHES %d layer(s), %d of %d level mesh(es) "
				"loaded with their engine UUID, density x%.2f, %zu instances (%s)",
				made, levelsLoaded, levelsAsked, densMul, total, per.c_str());
		}

		// HE_DUMP_AUTOLANDMIRROR=1 (Thema 173): two mirrors on the plain, for the
		// GI-reflection question "does a mirror show the sky and the auto
		// material?". The camera-facing one (x -40, z -14) reflects the plain
		// behind the camera in its lower half and the sky in its upper half; the
		// one yawed 45° (x -54, z -10) throws its rays toward +x, onto the rock
		// slope and the snow plateau. Camera: CAMX=-40 CAMY=304 CAMZ=14 PITCH=-4.
		if (const char* mm = std::getenv("HE_DUMP_AUTOLANDMIRROR"); mm && *mm)
		{
			MaterialAsset mirror;
			mirror.type = HE::AssetType::Material;
			mirror.name = "AutoLandscapeMirror";
			mirror.baseColor[0] = mirror.baseColor[1] = mirror.baseColor[2] = 0.9f;
			mirror.metallic  = 1.0f;
			mirror.roughness = 0.05f;
			const HE::UUID mirrorId = contentManager().registerMaterial(std::move(mirror));
			auto addMirror = [&](const char* name, glm::vec3 pos, float yawDeg, glm::vec3 scale)
			{
				auto e = m_editorWorld->createEntity(name);
				TransformComponent tf;
				tf.position = pos;
				tf.rotation = glm::vec3(0.0f, yawDeg, 0.0f);
				tf.scale    = scale;
				reg.emplace<TransformComponent>(e, tf);
				reg.emplace<MeshComponent>(e, MeshComponent{ HE::kDefaultCubeMeshId });
				reg.emplace<MaterialComponent>(e, MaterialComponent{ mirrorId });
			};
			addMirror("AutoLandscapeMirror", glm::vec3(-40.0f, kBaseY + 5.0f, -14.0f), 0.0f,
			          glm::vec3(14.0f, 10.0f, 0.4f));
			addMirror("AutoLandscapeMirrorAngled", glm::vec3(-54.0f, kBaseY + 4.0f, -10.0f), 45.0f,
			          glm::vec3(10.0f, 8.0f, 0.4f));
			// What a GI hit on this landscape is shaded with: the CPU fold of the
			// material (re-fetched — registerMaterial may move the asset table).
			const MaterialAsset* lma = contentManager().getMaterial(amId);
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_AUTOLANDMIRROR mirrors added "
				"(landscape GI fold: approxBaseColor %.3f %.3f %.3f, approxLayerCount %d)",
				lma ? lma->approxBaseColor[0] : -1.0f, lma ? lma->approxBaseColor[1] : -1.0f,
				lma ? lma->approxBaseColor[2] : -1.0f, lma ? lma->approxLayerCount : -1);
			// Since Schritt 3 an auto material gets its own GI landscape entry
			// (GiLandscape.h): the slice means and the mask parameters the
			// kernels see — the numeric oracle for the mirror's colours.
			HE::GiLandscape gl;
			HE::UUID    texId{};
			std::string texPath;
			const int slot = lma ? HE::giAutoLandscapeParams(*lma, {}, gl) : -1;
			if (slot >= 0)
			{
				if (static_cast<size_t>(slot) < lma->graphTextureIds.size())   texId   = lma->graphTextureIds[slot];
				if (static_cast<size_t>(slot) < lma->graphTexturePaths.size()) texPath = lma->graphTexturePaths[slot];
			}
			const TextureAsset* arr = slot >= 0 ? contentManager().resolveTextureRef(texId, texPath) : nullptr;
			const bool means = arr && HE::giAutoLandscapeSliceMeans(*arr, gl);
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_AUTOLANDMIRROR GI auto entry: slot %d, means %s "
				"(grass %.3f %.3f %.3f, dirt %.3f %.3f %.3f, rock %.3f %.3f %.3f, snow %.3f %.3f %.3f, "
				"puddle %.3f %.3f %.3f share %.2f), rock %.2f+%.2f, dirt %.2f, snow y %.0f+%.1f max slope %.2f, "
				"puddle max slope %.3f", slot, means ? "yes" : "NO",
				gl.layerColor[0].x, gl.layerColor[0].y, gl.layerColor[0].z,
				gl.layerColor[1].x, gl.layerColor[1].y, gl.layerColor[1].z,
				gl.layerColor[2].x, gl.layerColor[2].y, gl.layerColor[2].z,
				gl.layerColor[3].x, gl.layerColor[3].y, gl.layerColor[3].z,
				gl.autoWet.x, gl.autoWet.y, gl.autoWet.z, gl.autoWet.w,
				gl.autoSlope.x, gl.autoSlope.y, gl.autoSlope.z,
				gl.autoSnow.x, gl.autoSnow.y, gl.autoSnow.z, gl.autoSlope.w);
		}
	}

	// ── Water surface witness (HE_DUMP_WATERLAKE, Thema 174 Schritte 4 und 5): a
	// 128 m landscape at y=300 and water drawn into its water field the way the lake
	// tool will — polygons through HE::water::addPolygon — then updateTerrains, which
	// builds the surface meshes and their entities. The shapes are the ones the mesh
	// has to get right (all on flat ground at the water's level unless noted):
	//   =l     an L (concave corner)
	//   =star  a five-pointed star (five concave notches, off the grid)
	//   =ring  a square lake with a square island and a pond on the island
	//   =two   two lakes side by side, two bodies 0.8 m apart in level
	//   =slope a lake over a BANK (Schritt 5): the ground rises to the east (0.12 m
	//          per metre, a wobble across z) and the lake polygon runs on over the hill
	//   =bowl  a lake drawn bigger than the hollow it lies in (round bank, Schritt 5)
	//   =brush the same bank, with the water painted by brush dabs instead of a polygon
	//   =none  the landscape and no water: the control for every other frame
	// HE_DUMP_WATERLEVEL moves the surface above the ground (default 0.4 m, 2 m for
	// the bank shapes). HE_DUMP_WATERCLIP=0 switches the shore clipping off (the A of
	// the A/B; default on), HE_DUMP_WATEROVERSHOOT sets the margin in metres,
	// HE_DUMP_WATERHIDEGROUND=1 hides the landscape's own chunks so the frame shows
	// the sheets alone (from above the terrain hides every part of a sheet that is
	// under it, which is exactly why the clipped and the unclipped picture look the
	// same there). The log line carries the numbers as a twin to the image.
	// Camera: CAMY=375 CAMZ=48 PITCH=-60.
	if (const char* wl = std::getenv("HE_DUMP_WATERLAKE"); wl && *wl && m_editorWorld)
	{
		namespace water = HE::water;
		auto& reg = m_editorWorld->registry();
		// The dump runs before the editor's own content scan: index the content now, so every asset the water
		// names by UUID (its material, the foam's, the spray's particle assets) resolves the way it does in a session.
		contentManager().scanContentDirectory();
		const std::string_view mode(wl);
		const bool bank = mode == "slope" || mode == "bowl" || mode == "brush" || mode == "cascade" || mode == "hill" || mode == "join" || mode == "fall"
		               || mode == "crest" || mode == "river";
		const float level = [bank] { const char* v = std::getenv("HE_DUMP_WATERLEVEL"); return v && *v ? static_cast<float>(std::atof(v)) : (bank ? 2.0f : 0.4f); }();
		auto land = m_editorWorld->createEntity("WaterLakeLandscape");
		TransformComponent ltf;
		ltf.position = glm::vec3(0.0f, 300.0f, 0.0f);   // clear of any loaded scene
		reg.emplace<TransformComponent>(land, ltf);
		TerrainComponent ltc;
		ltc.sizeX = ltc.sizeZ = 128.0f;
		ltc.resolution  = 65;
		ltc.heightScale = 0.0f;
		ltc.seed        = 0;
		ltc.dirty       = true;
		ltc.water.res   = 256;
		// HE_DUMP_WATERRES=<cells per side>: the water grid of the witness. 33 on this
		// 128 m landscape is the 3.9 m cell of a real 1000 m landscape at res 256, which
		// is what the shore contour is as coarse as (Thema 206 baseline).
		if (const char* r = std::getenv("HE_DUMP_WATERRES"); r && *r)
			ltc.water.res = static_cast<uint32_t>(std::clamp(std::atoi(r), 8, 1024));
		if (bank)
		{
			// The ground, as a sculpted height field (terrain-local metres). 129 is
			// 2^7+1, so TerrainSystem does not resample it.
			const uint32_t hr = 129;
			// HE_DUMP_WATERSLOPE=<m per m> (default 0.12) and HE_DUMP_WATERROUGH=<m> (default 0, a
			// per-vertex jitter of the 1 m height field): a gentle beach with facet noise is what
			// makes the shoreline of a flat sheet jagged, a steep smooth bank does not (Thema 206).
			const float bankSlope = [] { const char* v = std::getenv("HE_DUMP_WATERSLOPE"); return v && *v ? static_cast<float>(std::atof(v)) : 0.12f; }();
			const float bankRough = [] { const char* v = std::getenv("HE_DUMP_WATERROUGH"); return v && *v ? static_cast<float>(std::atof(v)) : 0.0f; }();
			// "crest": a rounded crest (the brush on a steep valley wall, not a cut cliff): 14 m over a tanh profile, at
			// most 2 m/m, its edge bending back at the sides, a pool at the foot. HE_DUMP_CRESTLEDGE=1 cuts a shelf into
			// the face over part of its width (z < 1): flat from x = -0.5 to 2.5, then a hard step of ~3 m back down.
			const bool crestLedge = [] { const char* v = std::getenv("HE_DUMP_CRESTLEDGE"); return v && std::atoi(v) != 0; }();
			auto crestHeight = [crestLedge](float x, float z) {
				auto profile = [z](float px) { return 14.0f * (0.5f - 0.5f * std::tanh((px - (-2.0f + 0.025f * z * z)) / 3.5f)); };
				float h = profile(x);
				if (crestLedge && x > -0.5f && x < 2.5f)
					h += (profile(-0.5f) - h) * (0.5f - 0.5f * std::tanh((z - 1.0f) / 0.5f));
				return h - 1.6f * std::exp(-((x - 14.0f) * (x - 14.0f) + z * z) / 40.0f) + 0.15f * std::sin(0.7f * z);
			};
			auto hashNoise = [](uint32_t a, uint32_t b) {
				uint32_t h = a * 374761393u + b * 668265263u;
				h = (h ^ (h >> 13)) * 1274126177u;
				h ^= h >> 16;
				return static_cast<float>(h & 0xffffu) / 32767.5f - 1.0f;   // -1..1
			};
			ltc.resolution = hr;
			ltc.sculptHeights.assign(static_cast<size_t>(hr) * hr, 0.0f);
			for (uint32_t zi = 0; zi < hr; ++zi)
				for (uint32_t xi = 0; xi < hr; ++xi)
				{
					const float x = -64.0f + 128.0f * static_cast<float>(xi) / static_cast<float>(hr - 1);
					const float z = -64.0f + 128.0f * static_cast<float>(zi) / static_cast<float>(hr - 1);
					ltc.sculptHeights[static_cast<size_t>(zi) * hr + xi] =
						mode == "bowl" ? 0.004f * (x * x + z * z) - 6.0f
						// a modelled hill (Thema 232 step 10): a gaussian mound, 24 m high, with a ridged undulation so it is not a plane
						// a waterfall (Thema 232): a plateau 14 m up, a cliff (2.5 m/m) down to the plain, a pool below it
						: mode == "fall" ? (x < 4.0f ? 14.0f : x < 9.6f ? 14.0f - (x - 4.0f) * 2.5f : 0.0f)
						                   - 1.6f * std::exp(-((x - 15.0f) * (x - 15.0f) + z * z) / 30.0f)
						                   + 0.15f * std::sin(0.7f * z)
						: mode == "crest" ? crestHeight(x, z)
						: (mode == "hill" || mode == "join") ? 24.0f * std::exp(-(x * x + z * z) / (2.0f * 18.0f * 18.0f))
						                     + 0.6f * std::sin(0.35f * x + 0.5f * z) + 0.4f * std::sin(0.23f * z - 0.2f * x)
						: mode == "cascade" ? bankSlope * x     // a plain ramp, rising toward +X (HE_DUMP_WATERSLOPE, steep: 0.8)
						               : bankSlope * x + 10.0f * bankSlope * std::sin(0.15f * z) + bankRough * hashNoise(xi, zi);
				}
		}
		if (const char* c = std::getenv("HE_DUMP_WATERCLIP"); c && *c)
			ltc.water.clipToGround = std::atoi(c) != 0;
		if (const char* t = std::getenv("HE_DUMP_WATERTESS"); t && *t)
			ltc.water.tessellation = std::atoi(t) != 0;   // the water's swell as GPU-tessellated geometry
		if (const char* o = std::getenv("HE_DUMP_WATEROVERSHOOT"); o && *o)
			ltc.water.shoreOvershoot = std::clamp(static_cast<float>(std::atof(o)), 0.0f, water::kMaxShoreOvershoot);

		auto rect = [](float x0, float z0, float x1, float z1) {
			return std::vector<glm::vec2>{ { x0, z0 }, { x1, z0 }, { x1, z1 }, { x0, z1 } };
		};
		bool ok = true;
		if (mode == "l")
		{
			const uint16_t b = ltc.water.createBody(level);
			ok = water::addPolygon(ltc, b, { { -44, -30 }, { 30, -30 }, { 30, -8 }, { -12, -8 }, { -12, 40 }, { -44, 40 } }).ok;
		}
		else if (mode == "star")
		{
			std::vector<glm::vec2> star;
			for (int i = 0; i < 10; ++i)
			{
				const float a = 3.14159265f * static_cast<float>(i) / 5.0f - 1.5707963f;
				const float rad = (i & 1) ? 19.0f : 46.0f;
				star.emplace_back(2.3f + rad * std::cos(a), 3.1f + rad * std::sin(a));
			}
			const uint16_t b = ltc.water.createBody(level);
			ok = water::addPolygon(ltc, b, star).ok;
		}
		else if (mode == "ring")
		{
			const uint16_t b = ltc.water.createBody(level);
			ok = water::addPolygon(ltc, b, rect(-48, -40, 48, 40)).ok
			  && water::removePolygon(ltc, { { -22, -16 }, { 20, -22 }, { 26, 14 }, { -14, 20 } }).ok   // a slanted island
			  && water::addPolygon(ltc, b, { { -6, -4 }, { 6, -4 }, { 8, 4 }, { -4, 6 } }).ok;           // a pond on it
		}
		else if (mode == "slope")
		{
			const uint16_t b = ltc.water.createBody(level);
			ok = water::addPolygon(ltc, b, { { -60, -46 }, { 20, -52 }, { 58, -30 }, { 60, 44 }, { 6, 52 }, { -58, 40 } }).ok;
		}
		else if (mode == "bowl")
		{
			// The hollow's rim stands at r² = (level + 6) / 0.004, 45 m at level 2: inside the polygon.
			const uint16_t b = ltc.water.createBody(level);
			ok = water::addPolygon(ltc, b, { { -54, -50 }, { 50, -56 }, { 58, 40 }, { -48, 52 } }).ok;
		}
		else if (mode == "brush")
		{
			const uint16_t b = ltc.water.createBody(level);
			ok = true;
			for (int i = 0; i < 9; ++i)       // a trail of dabs across the bank, like a stroke
			{
				const float t = static_cast<float>(i) / 8.0f;
				ok = ok && water::addCircle(ltc, b, -34.0f + 62.0f * t, -26.0f + 50.0f * std::sin(t * 3.0f), 17.0f, 6.0f).ok;
			}
		}
		else if (mode == "cascade" || mode == "hill" || mode == "join" || mode == "fall" || mode == "crest" || mode == "river")
		{
			// Thema 232: a stroke dragged DOWN the ramp (or the mound) with Follow Slope on, through the brush's
			// own begin/dab/end, so the witness shows what the tool makes: a stream that lies on the ground
			// and runs down it, and a pond where it flattens out. HE_DUMP_WATERLEVEL is not used (levels come
			// from the ground).
			namespace brush = HE::water::brush;
			brush::Params p;
			p.radius = 2.5f; p.falloff = 1.0f; p.amount = 1.0f;
			p.levelFromGround = true; p.levelOffset = 0.3f;
			p.followSlope = true; p.autoFlow = true;
			// The stream's depth is the panel's Above Ground (levelOffset); HE_DUMP_WATERDEPTH=<m> sets it.
			if (const char* v = std::getenv("HE_DUMP_WATERDEPTH"); v && *v) p.levelOffset = static_cast<float>(std::atof(v));
			// Dig Bed along the stroke (Thema 232 Schritt 12, the stream's channel): HE_DUMP_WATERDIG=<Max Depth m>
			// switches it on, HE_DUMP_WATERDIGSLOPE=<m per m> is the panel's Slope (default kDefaultBedSlope).
			if (const char* v = std::getenv("HE_DUMP_WATERDIG"); v && *v && std::atof(v) > 0.0)
			{
				p.dig = true;
				p.digDepth = static_cast<float>(std::atof(v));
				if (const char* sl = std::getenv("HE_DUMP_WATERDIGSLOPE"); sl && *sl) p.bedSlope = static_cast<float>(std::atof(sl));
			}
			// "hill": from near the crest down the +X flank of the mound, with a gentle sideways meander.
			// "river": Thema 232 Schritt 17 — the OTHER shape of curve, on the gentle default terrain (bankSlope
			// 0.12 m/m, the fallback height formula below), not a mound or a ramp: three full bends over a long
			// run, the point of the witness being that the current must still run downhill round every one of
			// them on a slope this slight, not just on the steep hill/fall/crest witnesses' flanks.
			const bool hill  = mode == "hill" || mode == "join";
			const bool fall  = mode == "fall";
			const bool crest = mode == "crest";
			const bool river = mode == "river";
			const float x0 = crest ? -16.0f : fall ? -14.0f : hill ? 3.0f : river ? 48.0f : 22.0f;
			const float x1 = crest ? 26.0f : fall ? 28.0f : hill ? 46.0f : river ? -48.0f : -12.0f;
			if (fall) { p.radius = 3.0f; p.falloff = 1.0f; }
			if (crest) { p.radius = 5.0f; p.falloff = 1.0f; }   // a broad stroke, as on a valley wall
			auto zAt = [hill, river](float t) { return hill ? 5.0f * std::sin(t * 4.0f) : river ? 18.0f * std::sin(t * 9.42478f) : 0.0f; };
			const std::vector<float> groundBefore = ltc.sculptHeights;
			brush::Stroke st;
			brush::begin(st, ltc, x0, zAt(0.0f), p);
			const int steps = (hill || river) ? 200 : 120;
			uint32_t dugVertices = 0;
			for (int i = 0; i <= steps; ++i)
			{
				const float t = static_cast<float>(i) / static_cast<float>(steps);
				dugVertices += brush::dab(st, ltc, x0 + (x1 - x0) * t, zAt(t), p).ground;
			}
			// The channel as a number next to the picture: the deepest cut and how many vertices moved.
			float deepestCut = 0.0f;
			uint32_t movedVertices = 0;
			for (size_t i = 0; i < ltc.sculptHeights.size() && i < groundBefore.size(); ++i)
				if (ltc.sculptHeights[i] != groundBefore[i]) { ++movedVertices; deepestCut = std::max(deepestCut, groundBefore[i] - ltc.sculptHeights[i]); }
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_WATERLAKE=cascade: %zu bodies, dig %s: %u vertices moved, "
			            "deepest cut %.2f m (%u vertex updates)",
			            st.bodies.size(), p.dig ? "on" : "off", movedVertices, deepestCut, dugVertices);
			brush::end(st, ltc);
			// "join": the same hill, and at its foot two lakes painted separately (Follow Slope off) at ONE level, side by
			// side, next to the stream's end: the seams the joining of neighbouring water closes (WaterMesh.h joinReaches).
			if (mode == "join")
			{
				brush::Params lp = p;
				lp.followSlope = false; lp.dig = false;
				lp.radius = 3.0f; lp.falloff = 0.5f;
				lp.levelFromGround = false;
				lp.level = terrainHeightAt(ltc, 47.0f, 0.0f) + 0.4f;
				for (const float zc : { -3.2f, 3.2f })
				{
					brush::Stroke ls;
					brush::begin(ls, ltc, 47.0f, zc, lp);
					for (int i = 0; i <= 12; ++i) brush::dab(ls, ltc, 47.0f + 4.0f * static_cast<float>(i) / 12.0f, zc, lp);
					brush::end(ls, ltc);
				}
				// A second stream beside the main one, close enough to touch it: a stream joining a stream (Thema 232
				// Schritt 19), the same one-cell reach as into a lake above, but deeper so an unclamped overlap shows.
				brush::Params sp = p;
				sp.levelOffset = p.levelOffset + 0.3f;
				brush::Stroke s2;
				brush::begin(s2, ltc, x0, zAt(0.0f) + 1.3f, sp);
				for (int i = 0; i <= steps; ++i)
				{
					const float t = static_cast<float>(i) / static_cast<float>(steps);
					brush::dab(s2, ltc, x0 + (x1 - x0) * t, zAt(t) + 1.3f, sp);
				}
				brush::end(s2, ltc);
			}
		}
		else if (mode == "two")
		{
			const uint16_t a = ltc.water.createBody(level);
			const uint16_t c = ltc.water.createBody(level + 0.8f);
			ok = water::addPolygon(ltc, a, { { -50, -36 }, { -8, -42 }, { -2, 10 }, { -44, 18 } }).ok
			  && water::addPolygon(ltc, c, { { 8, -6 }, { 52, -14 }, { 56, 38 }, { 20, 44 }, { 12, 20 } }).ok;
		}
		// The underwater post pass's per-body knobs (Thema 185 Schritt 4), for the A/B and the
		// depth series: HE_DUMP_UWFOG="density[,falloff]" and
		// HE_DUMP_UWCAUSTICS="intensity[,scale[,speed[,depth]]]" are set on EVERY body of the
		// witness through the same setters the Water tab uses (so the clamp applies). Unset =
		// the bodies keep their defaults. Density 0 / intensity 0 switch that stage off.
		// Camera under water: CAMY = surface (302 for bank shapes at the default level) - depth.
		auto uwFloats = [](const char* name, float* out, int n) {
			const char* v = std::getenv(name);
			if (!v || !*v) return false;
			char* end = nullptr;
			for (int i = 0; i < n; ++i)
			{
				const float val = std::strtof(v, &end);
				if (end == v) break;   // fewer numbers than knobs: the rest keep their defaults
				out[i] = val;
				v = end;
				if (*v == ',') ++v;
			}
			return true;
		};
		{
			water::UnderwaterFogParams fogOv{};
			float f[2] = { fogOv.density, fogOv.falloff };
			const bool haveFog = uwFloats("HE_DUMP_UWFOG", f, 2);
			water::UnderwaterCausticsParams cauOv{};
			float c[4] = { cauOv.intensity, cauOv.scale, cauOv.speed, cauOv.depth };
			const bool haveCau = uwFloats("HE_DUMP_UWCAUSTICS", c, 4);
			if (haveFog) { fogOv.density = f[0]; fogOv.falloff = f[1]; }
			if (haveCau) { cauOv.intensity = c[0]; cauOv.scale = c[1]; cauOv.speed = c[2]; cauOv.depth = c[3]; }
			if (haveFog || haveCau)
			{
				for (const water::Body& body : std::vector<water::Body>(ltc.water.bodies))
				{
					if (haveFog) water::setUnderwaterFog(ltc, body.id, fogOv);
					if (haveCau) water::setUnderwaterCaustics(ltc, body.id, cauOv);
				}
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_UWFOG/UWCAUSTICS applied to %zu body(ies): "
					"fog %s density %.3f falloff %.2f, caustics %s intensity %.2f scale %.2f speed %.2f depth %.1f",
					ltc.water.bodies.size(), haveFog ? "set" : "default", fogOv.density, fogOv.falloff,
					haveCau ? "set" : "default", cauOv.intensity, cauOv.scale, cauOv.speed, cauOv.depth);
			}
		}
		// HE_DUMP_WATERFLOW="x,z": a current (terrain-local, m/s) on EVERY body of the witness, through
		// the same setter the Water tab uses (Thema 232 step 3): the flowing bodies draw with the
		// WaterFlow material variant, the ripples carried along it. Pair with HE_SKY_TIME (the
		// material clock) at two values to see the pattern move, and HE_DUMP_SETTLEMS=1500 HE_DUMP_FRAMES=6
		// so the new material's pipeline has landed (a pending one is not drawn). A project that overrides
		// Engine/Materials/Water.hasset keeps ITS graph, which has no Flow switch: the variant then draws as
		// the plain water. Unset = still water, as before.
		{
			float fl[2] = { 0.0f, 0.0f };
			if (uwFloats("HE_DUMP_WATERFLOW", fl, 2))
			{
				for (const water::Body& body : std::vector<water::Body>(ltc.water.bodies))
				{
					water::BodyPhysics ph = body.physics;
					ph.flow = glm::vec2(fl[0], fl[1]);
					water::setPhysics(ltc, body.id, ph);
				}
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_WATERFLOW %.2f,%.2f set on %zu body(ies)",
					fl[0], fl[1], ltc.water.bodies.size());
			}
		}
		reg.emplace<TerrainComponent>(land, ltc);
		// HE_DUMP_WATERLANDMAT=<content path> | rock: the landscape's material (default: the engine's plain terrain).
		// White spray is hard to see on the white default; "rock" is a lit constant dark grey-brown graph material that
		// needs no texture.
		if (const char* lm = std::getenv("HE_DUMP_WATERLANDMAT"); lm && *lm)
		{
			HE::UUID landMat;
			if (std::string_view(lm) == "rock")
			{
				HE::MaterialGraph g;
				const int out = g.addNode(HE::MatNodeType::Output);
				const int col = g.addNode(HE::MatNodeType::ConstColor);
				g.findNode(col)->p[0] = 0.30f; g.findNode(col)->p[1] = 0.27f; g.findNode(col)->p[2] = 0.24f;
				g.connect(col, 0, out, HE::kMatOutputBaseColorPin);
				MaterialAsset am;
				am.type = HE::AssetType::Material;
				am.name = "WaterWitnessRock";
				am.nodeGraphJson = HE::materialGraphToJson(g);
				landMat = contentManager().registerMaterial(std::move(am));
				contentManager().regenerateMaterialFromGraph(landMat);
			}
			else
				landMat = contentManager().loadAsset(lm);
			if (landMat != HE::UUID{}) reg.emplace_or_replace<MaterialComponent>(land, MaterialComponent{ landMat });
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_WATERLANDMAT %s %s", lm, landMat != HE::UUID{} ? "set" : "NOT FOUND");
		}
		TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
		// HE_DUMP_WATEROBSTACLE=x,z,size[;x,z,size...] (world X/Z, metres): a grey block with a WaterObstacleComponent
		// standing in the water there — its centre at the water's level, size wide, twice as tall — so the foam the
		// running water gathers around it shows (WaterObstacle.h). A block in still water must show none.
		if (const char* wo = std::getenv("HE_DUMP_WATEROBSTACLE"); wo && *wo)
		{
			HE::propagateTransforms(*m_editorWorld);
			const HE::water::WaterIndex idx = HE::water::WaterIndex::build(*m_editorWorld);
			// The blocks are dark grey rock (a lit constant graph material), so the white foam reads against them.
			HE::UUID rockMat;
			{
				HE::MaterialGraph g;
				const int out = g.addNode(HE::MatNodeType::Output);
				const int col = g.addNode(HE::MatNodeType::ConstColor);
				g.findNode(col)->p[0] = 0.22f; g.findNode(col)->p[1] = 0.21f; g.findNode(col)->p[2] = 0.20f;
				g.connect(col, 0, out, HE::kMatOutputBaseColorPin);
				MaterialAsset am;
				am.type = HE::AssetType::Material;
				am.name = "WaterObstacleWitnessRock";
				am.nodeGraphJson = HE::materialGraphToJson(g);
				rockMat = contentManager().registerMaterial(std::move(am));
				contentManager().regenerateMaterialFromGraph(rockMat);
			}
			std::string spec(wo);
			size_t at = 0;
			while (at < spec.size())
			{
				const size_t end = std::min(spec.find(';', at), spec.size());
				float ox = 0.0f, oz = 0.0f, osz = 1.0f;
				if (std::sscanf(spec.substr(at, end - at).c_str(), "%f,%f,%f", &ox, &oz, &osz) >= 2)
				{
					HE::water::Surface ws;
					const bool wet = idx.surfaceAt(ox, oz, 0.0, ws) && ws.wet;
					float y = wet ? ws.level : 300.0f;
					if (!wet)
						for (int k = 0; k < 8 && !wet; ++k)
						{
							const float th = 0.785398f * static_cast<float>(k);
							HE::water::Surface s2;
							if (idx.surfaceAt(ox + std::cos(th) * osz, oz + std::sin(th) * osz, 0.0, s2) && s2.wet) y = s2.level;
						}
					auto rock = m_editorWorld->createEntity("WaterObstacleWitness");
					TransformComponent rt;
					rt.position = glm::vec3(ox, y, oz);
					rt.scale    = glm::vec3(osz, osz * 2.0f, osz);
					rt.dirty    = true;
					reg.emplace_or_replace<TransformComponent>(rock, rt);
					reg.emplace_or_replace<MeshComponent>(rock, MeshComponent{ HE::kDefaultCubeMeshId });
					reg.emplace_or_replace<WaterObstacleComponent>(rock, WaterObstacleComponent{});
					reg.emplace_or_replace<MaterialComponent>(rock, MaterialComponent{ rockMat });
					HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_WATEROBSTACLE block at (%.1f, %.2f, %.1f) size %.1f, water %s, flow (%.2f, %.2f)",
					            ox, y, oz, osz, wet ? "here" : "beside it", ws.flow.x, ws.flow.z);
				}
				at = end + 1;
			}
			HE::propagateTransforms(*m_editorWorld);
		}
		// The spray and the falls are particle emitters (WaterSpray.h). The settle frames below only render, so they
		// would show none: run the particles here, in real 60 Hz steps, for HE_DUMP_PARTICLESECS seconds (default 3).
		{
			float secs = 3.0f;
			if (const char* ps = std::getenv("HE_DUMP_PARTICLESECS"); ps && *ps) secs = static_cast<float>(std::atof(ps));
			const int steps = std::clamp(static_cast<int>(secs * 60.0f), 0, 6000);
			HE::propagateTransforms(*m_editorWorld);
			for (int i = 0; i < steps; ++i) ParticleSystem::update(*m_editorWorld, contentManager(), 1.0f / 60.0f, nullptr);
			size_t emitters = 0, particles = 0;
			for (auto [pe, pws, pps] : reg.view<WaterSurfaceComponent, ParticleSystemComponent>().each())
				if (pws.spray) { ++emitters; particles += pps.particles.size(); }
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_WATERLAKE spray: %zu emitter(s), %zu particle(s) after %.1f s",
			            emitters, particles, secs);
			// Where each emitter stands and where its particles are (world metres): the twin of the image for "does the
			// spray sit where the water falls". The landscape is at ltf.position, so subtract it for terrain-local.
			for (auto [pe, pws, pps] : reg.view<WaterSurfaceComponent, ParticleSystemComponent>().each())
			{
				if (!pws.spray || pps.particles.empty()) continue;
				glm::vec3 lo(1e30f), hi(-1e30f);
				for (const auto& pt : pps.particles) { lo = glm::min(lo, pt.position); hi = glm::max(hi, pt.position); }
				const glm::vec3 at = glm::vec3(HE::worldMatrixOf(*m_editorWorld, pe)[3]) - ltf.position;
				const glm::vec3 l2 = lo - ltf.position, h2 = hi - ltf.position;
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_WATERLAKE emitter %016llx at local (%.2f, %.2f, %.2f), %zu particle(s) in "
				            "(%.2f..%.2f, %.2f..%.2f, %.2f..%.2f)", static_cast<unsigned long long>(pps.particleAssetId.hi),
				            at.x, at.y, at.z, pps.particles.size(), l2.x, h2.x, l2.y, h2.y, l2.z, h2.z);
			}
			// The falls' edges as the spray sees them: every lip, and the lines they were merged into.
			if (const auto* ltcNow = reg.try_get<TerrainComponent>(land))
			{
				for (const HE::water::FallLip& l : HE::water::findFallLips(*ltcNow))
					HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_WATERLAKE fall lip at (%.2f, %.2f) dir (%.2f, %.2f) surface %.2f height %.1f",
					            l.pos.x, l.pos.y, l.dir.x, l.dir.y, l.surfaceY, l.height);
				for (const HE::water::FallLine& f : HE::water::findFallLines(*ltcNow))
					HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_WATERLAKE fall line at (%.2f, %.2f) dir (%.2f, %.2f) half width %.2f "
					            "surface %.2f height %.1f, %u lip(s), lands %.1f m on at (%.2f, %.2f) y %.2f",
					            f.center.x, f.center.y, f.dir.x, f.dir.y, f.halfWidth, f.surfaceY, f.height, f.lips, f.run,
					            f.landing.x, f.landing.y, f.landingY);
				for (const HE::water::SprayFoot& ft : HE::water::findSprayFeet(*ltcNow))
					HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_WATERLAKE spray foot at (%.2f, %.2f) dir (%.2f, %.2f) drop %.1f strength %.2f",
					            ft.pos.x, ft.pos.y, ft.dir.x, ft.dir.y, ft.drop, ft.strength);
			}
		}
		const WaterSurface::Stats& ws = WaterSurface::lastStats();
		// Which material each sheet draws with (the Flow witness: a flowing body must say 0x600,3).
		for (auto [we, wsc, wmat] : reg.view<WaterSurfaceComponent, MaterialComponent>().each())
		{
			const MaterialAsset* wm = contentManager().getMaterial(wmat.materialAssetId);
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_WATERLAKE body %u draws with material %llx,%llx (%s, shader %s), %zu override(s)",
				static_cast<unsigned>(wsc.body), static_cast<unsigned long long>(wmat.materialAssetId.hi),
				static_cast<unsigned long long>(wmat.materialAssetId.lo), wm ? wm->name.c_str() : "not loaded",
				wm && !wm->customShaderFragGlsl.empty() ? "ready" : "missing", wmat.paramOverrides.size());
		}
		// The sheet alone: the landscape's chunks stay in the world (collision, the
		// field) but are not drawn.
		if (const char* hg = std::getenv("HE_DUMP_WATERHIDEGROUND"); hg && std::atoi(hg) != 0)
			for (auto [ce, cc, mc] : reg.view<TerrainChunkComponent, MeshComponent>().each())
				mc.visible = false;
		// The ground alone (Thema 232 Schritt 12): the sheets and bands stay in the world but are not
		// drawn, so a dig witness shows the channel the stroke cut without the water over it.
		if (const char* hw = std::getenv("HE_DUMP_WATERHIDEWATER"); hw && std::atoi(hw) != 0)
			for (auto [we, wc, mc] : reg.view<WaterSurfaceComponent, MeshComponent>().each())
				mc.visible = false;
		// The number that says what the picture cannot: how far the ground stands
		// above the sheet's level at the sheet's own vertices (a clipped sheet has
		// the overshoot at most), and the vertex span in x.
		float worstOver = -1.0e30f, lo = 1.0e30f, hi = -1.0e30f;
		uint32_t verts = 0;
		for (auto [we, wsc, wtf] : reg.view<WaterSurfaceComponent, TransformComponent>().each())
			if (const StaticMeshAsset* m = contentManager().getStaticMesh(wsc.meshId))
				for (size_t i = 0; i + 2 < m->vertices.size(); i += 3, ++verts)
				{
					const float x = m->vertices[i] + wtf.position.x, z = m->vertices[i + 2] + wtf.position.z;
					worstOver = std::max(worstOver, terrainHeightAt(reg.get<TerrainComponent>(land), x, z) - wsc.level);
					lo = std::min(lo, x); hi = std::max(hi, x);
				}
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_WATERLAKE witness landscape added "
			"(mode %s, polygons %s, surfaces created %u, triangles %u, level %.2f, clip %d, overshoot %.2f, "
			"vertices %u, x span %.2f..%.2f, ground over sheet at the vertices at most %.3f m)",
			wl, ok ? "ok" : "FAILED", ws.created, ws.triangles, level,
			ltc.water.clipToGround ? 1 : 0, ltc.water.shoreOvershoot, verts, lo, hi, worstOver);
		// HE_DUMP_SAVESCENE=<file.hescene> writes the witness world out as it stands (landscape,
		// water body with the HE_DUMP_UWFOG / HE_DUMP_UWCAUSTICS knobs, the sky the SKYTEST block
		// configured) so the REAL editor loop can open it: a perf capture (scripts/he_perf_capture.py
		// --scene) of the underwater stage needs a scene file, and the lake only ever existed as
		// an env-var witness. Same call the editor's File > Save makes.
		if (const char* sv = std::getenv("HE_DUMP_SAVESCENE"); sv && *sv)
		{
			SceneSerializer saver;
			const bool saved = saver.save(*m_editorWorld, sv, SerializeFormat::JSON);
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_SAVESCENE %s -> %s", saved ? "wrote" : "FAILED to write", sv);
		}
	}

	// ── Water brush witness (HE_DUMP_WATERBRUSH, Thema 174 Schritt 7): a flat
	// 100 m landscape at y=300, painted the way the Landscape tool's Water mode
	// paints it — a drag of several dabs through HE::water::brush (begin/dab/end),
	// the same calls TerrainTools::sculptInViewport makes, not a shortcut through
	// addCircle. Modes:
	//   =paint  a straight drag, water at the ground's height plus the default
	//           offset (no dig): the sheet floats a little above flat ground.
	//   =dig    the same drag with Dig Bed on: a pit under the water, so the
	//           sheet has a visible depth instead of a film on the surface.
	//   =undo   paints, then takes the stroke back through EditorUndo (one
	//           snapshot before, one undo after) — the A/B for "undo removes a
	//           whole stroke": compare against =paint at the same settings.
	//   =pit    (Thema 188 Schritt 3) the case the dry crater showed in: ground
	//           rising 8 % to the east, the editor's pacing (amount = strength 5 ·
	//           1/60 s, a dab every half metre) and its default brush (radius 10,
	//           falloff 5), Dig Bed on, a 128 m landscape at a vertex per metre
	//           and a water cell four vertices wide (the editor's own proportions).
	//           The log line counts the vertices the stroke lowered that no
	//           triangle of the sheet covers — the mesh buildSurface makes, the one
	//           WaterSurface draws, not the point test the dig itself asks. Those
	//           still at or above the water's reach are the bank (Schritt 4), a line
	//           of their own with the wall left at the shore and the steepest step.
	// HE_DUMP_WATERLEVEL (default: ground + 0.3, i.e. unset) can pin a fixed
	// level instead. Camera: CAMY=375 CAMZ=48 PITCH=-60, the WATERLAKE framing.
	if (const char* wb = std::getenv("HE_DUMP_WATERBRUSH"); wb && *wb && m_editorWorld)
	{
		namespace WB = HE::water::brush;
		auto& reg = m_editorWorld->registry();
		const std::string_view mode(wb);
		const bool pit = mode == "pit";
		auto land = m_editorWorld->createEntity("WaterBrushLandscape");
		TransformComponent ltf;
		ltf.position = glm::vec3(0.0f, 300.0f, 0.0f);
		reg.emplace<TransformComponent>(land, ltf);
		TerrainComponent ltc;
		ltc.sizeX = ltc.sizeZ = pit ? 128.0f : 100.0f;
		ltc.resolution  = 129;
		ltc.heightScale = 0.0f;
		ltc.seed        = 0;
		ltc.dirty       = true;
		ltc.water.res   = pit ? 32 : 128;
		if (pit)
		{
			ltc.sculptHeights.resize(static_cast<size_t>(ltc.resolution) * ltc.resolution);
			for (uint32_t zi = 0; zi < ltc.resolution; ++zi)
				for (uint32_t xi = 0; xi < ltc.resolution; ++xi)
					ltc.sculptHeights[static_cast<size_t>(zi) * ltc.resolution + xi] =
						0.08f * (-64.0f + static_cast<float>(xi));
		}
		reg.emplace<TerrainComponent>(land, ltc);
		TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);   // bake the flat chunks first

		m_undo.setWorld(m_editorWorld.get());
		m_undo.clearHistory();
		if (mode == "undo") m_undo.snapshotNow("Paint Water");   // the editor's protocol: snapshot, then the stroke

		WB::Params p;
		p.radius = 14.0f; p.falloff = 6.0f; p.amount = 1.0f;
		p.levelFromGround = true; p.levelOffset = 0.3f;
		if (const char* lv = std::getenv("HE_DUMP_WATERLEVEL"); lv && *lv)
		{ p.levelFromGround = false; p.level = static_cast<float>(std::atof(lv)); }
		p.dig = mode == "dig"; p.digDepth = 1.5f;
		if (pit)
		{
			p.radius = 10.0f; p.falloff = 5.0f; p.amount = 5.0f / 60.0f;
			p.dig = true; p.digDepth = 1.0f;
		}

		auto& ltc2 = reg.get<TerrainComponent>(land);
		const std::vector<float> groundBefore = ltc2.sculptHeights;
		const float x0 = pit ? -30.0f : -24.0f, x1 = pit ? 18.0f : 24.0f;
		const int steps = pit ? 96 : 12;
		WB::Stroke s;
		WB::begin(s, ltc2, x0, 0.0f, p);
		for (int i = 0; i <= steps; ++i)
			WB::dab(s, ltc2, x0 + (x1 - x0) * static_cast<float>(i) / static_cast<float>(steps), 0.0f, p);
		const bool created = s.created;
		const float strokeLevel = s.level;
		const uint32_t dabs = s.dabs;
		const uint16_t strokeBody = s.body;
		WB::end(s, ltc2);
		const uint32_t wetAfterPaint = ltc2.water.wetCells();

		std::string pitNote;
		if (pit && strokeBody != HE::water::kNoBody && groundBefore.size() == ltc2.sculptHeights.size())
		{
			// The sheet as WaterSurface builds it (the field's own shore clipping).
			HE::water::SurfaceOptions so;
			so.clipToGround   = ltc2.water.clipToGround;
			so.shoreOvershoot = ltc2.water.shoreOvershoot;
			HE::water::SurfaceMesh sheet;
			const bool built = HE::water::buildSurface(ltc2, strokeBody, so, sheet);
			const std::vector<float>&    sv = sheet.mesh.vertices;
			const std::vector<uint32_t>& si = sheet.mesh.indices;
			// A point on a triangle or within `tol` of its edges counts as covered.
			auto covered = [&](float x, float z, float tol)
			{
				const float px = x - sheet.center.x, pz = z - sheet.center.y;
				auto side = [&](float ax, float az, float bx, float bz)
				{
					const float len = std::sqrt((bx - ax) * (bx - ax) + (bz - az) * (bz - az));
					return len > 0.0f ? ((bx - ax) * (pz - az) - (bz - az) * (px - ax)) / len : 0.0f;
				};
				for (size_t t = 0; t + 2 < si.size(); t += 3)
				{
					const float ax = sv[si[t] * 3], az = sv[si[t] * 3 + 2];
					const float bx = sv[si[t + 1] * 3], bz = sv[si[t + 1] * 3 + 2];
					const float cx = sv[si[t + 2] * 3], cz = sv[si[t + 2] * 3 + 2];
					const float d1 = side(ax, az, bx, bz), d2 = side(bx, bz, cx, cz), d3 = side(cx, cz, ax, az);
					if ((d1 >= -tol && d2 >= -tol && d3 >= -tol) || (d1 <= tol && d2 <= tol && d3 <= tol)) return true;
				}
				return false;
			};
			const uint32_t res = ltc2.resolution;
			const float step = ltc2.sizeX / static_cast<float>(res - 1);
			// Schritt 4: a lowered vertex off the sheet that still stands at or above
			// the water's reach (level + the shore clipping's overshoot) is the bank,
			// dry land, not a pit; counted apart.
			const float reachY = strokeLevel + (ltc2.water.clipToGround ? ltc2.water.shoreOvershoot : 0.0f);
			uint32_t dug = 0, dugDry = 0, wetUndug = 0, bank = 0;
			float dryDepth = 0.0f, deepest = 0.0f, bankLowest = 1e9f;
			float dryMinX = 1e9f, dryMaxX = -1e9f;
			glm::vec2 dugMin(1e9f), dugMax(-1e9f), sheetMin(1e9f), sheetMax(-1e9f);
			for (size_t k = 0; k + 2 < sv.size(); k += 3)
			{
				const glm::vec2 q(sv[k] + sheet.center.x, sv[k + 2] + sheet.center.y);
				sheetMin = glm::min(sheetMin, q); sheetMax = glm::max(sheetMax, q);
			}
			for (uint32_t zi = 0; zi < res; ++zi)
				for (uint32_t xi = 0; xi < res; ++xi)
				{
					const size_t i = static_cast<size_t>(zi) * res + xi;
					const float x = -ltc2.sizeX * 0.5f + static_cast<float>(xi) * step;
					const float z = -ltc2.sizeZ * 0.5f + static_cast<float>(zi) * step;
					const float lowered = groundBefore[i] - ltc2.sculptHeights[i];
					if (!(lowered > 0.0f)) { if (covered(x, z, 0.0f)) ++wetUndug; continue; }
					++dug;
					deepest = std::max(deepest, lowered);
					dugMin = glm::min(dugMin, glm::vec2(x, z)); dugMax = glm::max(dugMax, glm::vec2(x, z));
					if (covered(x, z, 0.005f)) continue;
					if (ltc2.sculptHeights[i] >= reachY)
					{
						++bank;
						bankLowest = std::min(bankLowest, ltc2.sculptHeights[i] - strokeLevel);
						continue;
					}
					++dugDry;
					dryDepth = std::max(dryDepth, lowered);
					dryMinX = std::min(dryMinX, x); dryMaxX = std::max(dryMaxX, x);
				}
			// The wall where the pit ends: how far the first vertex off the sheet
			// (a 4-neighbour of one under it) stands above the level, at most, and
			// the steepest step between two neighbours off the sheet, one lowered.
			std::vector<uint8_t> under(static_cast<size_t>(res) * res, 0);
			for (uint32_t zi = 0; zi < res; ++zi)
				for (uint32_t xi = 0; xi < res; ++xi)
					under[static_cast<size_t>(zi) * res + xi] =
						covered(-ltc2.sizeX * 0.5f + static_cast<float>(xi) * step,
						        -ltc2.sizeZ * 0.5f + static_cast<float>(zi) * step, 0.005f) ? 1 : 0;
			float shoreRise = 0.0f, bankSteep = 0.0f;
			for (uint32_t zi = 0; zi < res; ++zi)
				for (uint32_t xi = 0; xi < res; ++xi)
				{
					const size_t i = static_cast<size_t>(zi) * res + xi;
					if (under[i]) continue;
					const size_t nb[4] = { xi > 0 ? i - 1 : i, xi + 1 < res ? i + 1 : i,
					                       zi > 0 ? i - res : i, zi + 1 < res ? i + res : i };
					for (const size_t n : nb)
					{
						if (n == i) continue;
						if (under[n]) shoreRise = std::max(shoreRise, ltc2.sculptHeights[i] - strokeLevel);
						else if (ltc2.sculptHeights[i] < groundBefore[i] || ltc2.sculptHeights[n] < groundBefore[n])
							bankSteep = std::max(bankSteep, std::abs(ltc2.sculptHeights[i] - ltc2.sculptHeights[n]));
					}
				}
			char pb[640];
			std::snprintf(pb, sizeof pb, "; pit vs sheet: sheet built %d (%u triangles), %u vertices dug (deepest %.2f m), "
			              "%u of them dry (deepest dry %.2f m, x %.1f..%.1f), %u under water but not dug; "
			              "dug vertices span x %.2f..%.2f z %.2f..%.2f, the sheet x %.2f..%.2f z %.2f..%.2f",
			              built ? 1 : 0, sheet.triangles, dug, deepest, dugDry, dryDepth,
			              dugDry ? dryMinX : 0.0f, dugDry ? dryMaxX : 0.0f, wetUndug,
			              dugMin.x, dugMax.x, dugMin.y, dugMax.y, sheetMin.x, sheetMax.x, sheetMin.y, sheetMax.y);
			pitNote = pb;
			// A line of its own: HE_LOG cuts at ~512 characters, and the pit note is long already.
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_WATERBRUSH pit: bank %u vertices off the sheet above "
			            "the water's reach (lowest %.2f m above the level), shore wall at most %.2f m above the level, "
			            "steepest step off the water %.2f m per %.2f m",
			            bank, bank ? bankLowest : 0.0f, shoreRise, bankSteep, step);
			// Where the sheet reaches past the pit (downhill, the west end): ground
			// the water covers without a dig, below the stroke's level by nature.
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_WATERBRUSH pit: ground at the sheet's west end (%.2f,0) "
			            "%.2f m, at the pit's west end (%.2f,0) %.2f m, level %.2f m",
			            sheetMin.x, terrainHeightAt(ltc2, sheetMin.x, 0.0f),
			            dugMin.x, terrainHeightAt(ltc2, dugMin.x, 0.0f), strokeLevel);
		}

		bool undone = false;
		if (mode == "undo")
		{
			undone = m_undo.undo();
			TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
		}
		else
			TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);

		const TerrainComponent& afterTc = [&]() -> const TerrainComponent& {
			// undo() replaces every entity; find the one landscape again.
			auto view = reg.view<TerrainComponent>();
			return reg.get<TerrainComponent>(*view.begin());
		}();
		const uint32_t wetNow = afterTc.water.wetCells();
		const WaterSurface::Stats& ws = WaterSurface::lastStats();
		if (const char* hg = std::getenv("HE_DUMP_WATERHIDEGROUND"); hg && std::atoi(hg) != 0)
			for (auto [ce, cc, mc] : reg.view<TerrainChunkComponent, MeshComponent>().each())
				mc.visible = false;
		// The other half of a pit-against-sheet picture: the ground alone, the
		// pit with no water in it.
		if (const char* hs = std::getenv("HE_DUMP_WATERHIDESHEET"); hs && std::atoi(hs) != 0)
			for (auto [we, wsc, mc] : reg.view<WaterSurfaceComponent, MeshComponent>().each())
				mc.visible = false;
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_WATERBRUSH witness landscape added "
			"(mode %s, created %d, level %.2f, dabs %u, wet cells after paint %u, surfaces created %u, "
			"triangles %u, undone %d, wet cells now %u)%s",
			wb, created ? 1 : 0, strokeLevel, dabs, wetAfterPaint, ws.created, ws.triangles,
			mode == "undo" ? (undone ? 1 : 0) : -1, wetNow, pitNote.c_str());
	}

	// ── Lake witness (HE_DUMP_LAKEEDIT, Thema 174 Schritt 8): a lake drawn from a
	// closed spline, widened with the water brush, reshaped by moving its points,
	// or converted from a painted pond — every step through the code the editor
	// runs (HE::water::lake::create, HE::water::brush begin/dab/end, the spline
	// sync inside updateTerrains, lake::convertBody), not a shortcut through the
	// model. A flat 100 m landscape at y=300, the spline's own lines and handles
	// drawn on top by ViewportOverlays. Modes:
	//   =drawn      the bean-shaped spline made a lake (bed 2.5 m, bank 6 m).
	//   =extended   drawn, then a brush stroke dug out of the east shore (Dig Bed
	//               on) and the eraser cut an island out of the middle.
	//   =reshaped   extended, then two points pulled out and one pushed in: the
	//               outline moved, the channel and the island did not, and the
	//               lake's own bed followed the outline (Thema 188 Schritt 2; the
	//               log line reads the ground under the lobe and in the bay).
	//   =converted  a pond painted with the brush (dug), then "To Lake": the same
	//               pond, now with a spline of its own to edit.
	//   =undo       drawn, then Ctrl+Z through EditorUndo — the editor's own
	//               protocol (snapshotNow("Create Lake") right before L::create,
	//               the same order SplineTool's button uses): the lake must
	//               disappear, the spline must stay.
	//   =redo       undo, then Ctrl+Shift+Z: the lake must come back, same body.
	//   =slope      drawn, but over a bank instead of flat ground (the WATERLAKE
	//               witness's own bank heightfield, Thema 174 Schritt 13: both
	//               sides of the outline meet at the water's own level, a gentle
	//               shore, not the cliff a `falloff = 0` first attempt left here).
	//   =drag       (Thema 188 Schritt 3) drawn, then the east tip (30,0) pulled
	//               out to (42,0) a metre per frame, one updateTerrains per step —
	//               the editor's frame during a point drag (the sync and the chunk
	//               rebuild). One log line per step: the ground at (36,0) and
	//               (41,0) and what the step cost.
	//   =dragback   drag, then back to (30,0) the same way: the ground must end
	//               where it started (the line says by how much it does not).
	//   =play       drawn, then Play (setPlayMode), the tip pulled out to (40,0)
	//               while playing and the world ticked as the play loop ticks it
	//               (SceneSystems::tickWorld with the physics world): the ground
	//               AND the collider under (36,0); then Stop (the snapshot restore)
	//               and the same pull in edit mode — the bed restored with the
	//               world must still follow.
	// HE_DUMP_LAKERES (default 129) sets the landscape's resolution, for timing
	// the drag on a denser grid.
	// Camera as WATERBRUSH: CAMY=375 CAMZ=48 PITCH=-60. The log line carries the
	// numbers as a twin to the picture.
	if (const char* le = std::getenv("HE_DUMP_LAKEEDIT"); le && *le && m_editorWorld)
	{
		namespace L  = HE::water::lake;
		namespace WB = HE::water::brush;
		auto& reg = m_editorWorld->registry();
		const std::string_view mode(le);
		const bool extend  = mode == "extended" || mode == "reshaped";
		const bool reshape = mode == "reshaped";
		const bool undoIt  = mode == "undo" || mode == "redo";
		const bool redoIt  = mode == "redo";
		const bool dragIt  = mode == "drag" || mode == "dragback";
		const bool playIt  = mode == "play";

		const Entity land = m_editorWorld->createEntity("LakeLandscape");
		TransformComponent ltf;
		ltf.position = glm::vec3(0.0f, 300.0f, 0.0f);
		reg.emplace<TransformComponent>(land, ltf);
		TerrainComponent ltc;
		ltc.sizeX = ltc.sizeZ = 100.0f;
		ltc.resolution  = 129;
		if (const char* lr = std::getenv("HE_DUMP_LAKERES"); lr && std::atoi(lr) > 1)
			ltc.resolution = static_cast<uint32_t>(std::atoi(lr));
		// The editor's default rig is 1 km at 1025 with 256 water cells:
		// HE_DUMP_LAKESIZE=1000 HE_DUMP_LAKERES=1025 HE_DUMP_LAKEWATERRES=256.
		if (const char* ls = std::getenv("HE_DUMP_LAKESIZE"); ls && std::atof(ls) > 0.0)
			ltc.sizeX = ltc.sizeZ = static_cast<float>(std::atof(ls));
		if (const char* lw = std::getenv("HE_DUMP_LAKEWATERRES"); lw && std::atoi(lw) > 1)
			ltc.water.res = static_cast<uint32_t>(std::atoi(lw));
		ltc.heightScale = 0.0f;
		ltc.seed        = 0;
		ltc.dirty       = true;
		ltc.water.res   = 128;
		if (mode == "slope")
		{
			// The WATERLAKE witness's own bank heightfield (EditorApplication.cpp,
			// HE_DUMP_WATERLAKE=slope), same shape, so the two witnesses agree.
			ltc.sculptHeights.assign(static_cast<size_t>(ltc.resolution) * ltc.resolution, 0.0f);
			for (uint32_t zi = 0; zi < ltc.resolution; ++zi)
				for (uint32_t xi = 0; xi < ltc.resolution; ++xi)
				{
					const float x = -50.0f + 100.0f * static_cast<float>(xi) / static_cast<float>(ltc.resolution - 1);
					const float z = -50.0f + 100.0f * static_cast<float>(zi) / static_cast<float>(ltc.resolution - 1);
					ltc.sculptHeights[static_cast<size_t>(zi) * ltc.resolution + xi] = 0.12f * x + 1.2f * std::sin(0.15f * z);
				}
		}
		reg.emplace<TerrainComponent>(land, ltc);
		TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);   // bake the flat (or banked) chunks first
		auto& tc = reg.get<TerrainComponent>(land);

		// Terrain-local XZ outline of a bean, a spline of nine points at the
		// landscape's world position (so local == world in x and z).
		const glm::vec2 bean[] = { { -30, 0 }, { -22, -14 }, { -8, -18 }, { 8, -10 }, { 20, -12 },
		                           { 30, 0 }, { 22, 14 }, { 4, 18 }, { -14, 14 } };
		const Entity spline = m_editorWorld->createEntity("Shore");
		reg.emplace<TransformComponent>(spline);
		SplineComponent sc;
		sc.closed = true;
		for (const glm::vec2& p : bean) sc.controlPoints.emplace_back(p.x, 300.0f, p.y);

		std::string note;
		uint16_t body = HE::water::kNoBody;
		Entity shown = spline;
		if (mode == "converted")
		{
			// A pond painted with the brush, dug, then turned into a lake.
			WB::Params p;
			p.radius = 8.0f; p.falloff = 3.0f; p.amount = 1.0f;
			p.levelFromGround = true; p.levelOffset = 0.0f;
			p.dig = true; p.digDepth = 2.0f;
			WB::Stroke s;
			WB::begin(s, tc, -26.0f, -2.0f, p);
			for (int i = 0; i <= 12; ++i)
				WB::dab(s, tc, -26.0f + 52.0f * static_cast<float>(i) / 12.0f,
				        -2.0f + 6.0f * std::sin(static_cast<float>(i) * 0.5f), p);
			body = s.body;
			WB::end(s, tc);
			m_editorWorld->destroyEntity(spline);
			TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
			const uint32_t pondCells = tc.water.wetCells(body);
			const L::Converted cv = L::convertBody(*m_editorWorld, land, body);
			shown = cv.spline;
			TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
			char buf[200];
			std::snprintf(buf, sizeof buf, "pond %u cells -> lake %u cells, %u spline points, error '%s'",
			              pondCells, tc.water.wetCells(body), cv.points, cv.error.c_str());
			note = buf;
		}
		else
		{
			reg.emplace<SplineComponent>(spline, sc);
			L::Params lp;
			lp.levelFromGround = true; lp.levelOffset = 0.0f;
			lp.dig = true; lp.depth = 2.5f; lp.bank = 6.0f;
			if (undoIt)
			{
				m_undo.setWorld(m_editorWorld.get());
				m_undo.clearHistory();
				m_undo.snapshotNow("Create Lake");   // SplineTool's button: snapshot, then L::create
			}
			const L::Created made = L::create(*m_editorWorld, land, spline, lp);
			body = made.body;
			TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
			// The largest height step between adjacent terrain vertices, anywhere:
			// the number a cliff at the outline would show up as, against the
			// smooth background slope's own per-step change (a few tenths of a
			// metre here). The twin to the picture for `=slope` (Thema 174 Schritt
			// 13): a cliff at the bank reads as a clear outlier, a gentle one does
			// not.
			float worstStep = 0.0f;
			{
				const uint32_t res = tc.resolution;
				for (uint32_t zi = 0; zi < res; ++zi)
					for (uint32_t xi = 0; xi < res; ++xi)
					{
						const float here = tc.sculptHeights[static_cast<size_t>(zi) * res + xi];
						if (xi + 1 < res)
							worstStep = std::max(worstStep, std::fabs(tc.sculptHeights[static_cast<size_t>(zi) * res + xi + 1] - here));
						if (zi + 1 < res)
							worstStep = std::max(worstStep, std::fabs(tc.sculptHeights[static_cast<size_t>(zi + 1) * res + xi] - here));
					}
			}
			char buf[200];
			std::snprintf(buf, sizeof buf, "lake %s, level %.2f, %u cells, %u ground vertices dug%s%s, worst step %.3f m",
			              made.ok ? "made" : "FAILED", made.level, made.cells, made.ground,
			              made.error.empty() ? "" : ", error ", made.error.c_str(), worstStep);
			note = buf;

			if (extend)
			{
				// A channel out of the east shore, dug, and an island cut out of the middle.
				WB::Params p;
				p.radius = 3.5f; p.falloff = 1.5f; p.amount = 1.0f;
				p.levelFromGround = true; p.levelOffset = 0.0f;
				p.dig = true; p.digDepth = 2.0f;
				WB::Stroke s;
				WB::begin(s, tc, 26.0f, 0.0f, p);
				const bool continued = !s.created;
				for (int i = 0; i <= 10; ++i)
					WB::dab(s, tc, 26.0f + 20.0f * static_cast<float>(i) / 10.0f,
					        8.0f * static_cast<float>(i) / 10.0f, p);
				WB::end(s, tc);
				WB::Params e = p;
				e.erase = true; e.dig = false; e.radius = 4.0f; e.falloff = 0.5f;
				WB::begin(s, tc, -8.0f, 3.0f, e);
				for (int i = 0; i < 3; ++i) WB::dab(s, tc, -8.0f, 3.0f, e);
				WB::end(s, tc);
				TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
				char b2[160];
				std::snprintf(b2, sizeof b2, "; brush continued the lake: %d, wet cells now %u",
				              continued ? 1 : 0, tc.water.wetCells(body));
				note += b2;
			}
			if (reshape)
			{
				// Pull the east lobe out and the south bay in: the spline moves, the
				// brush share (channel, island) stays, and the lake's own bed moves
				// with the outline (Thema 188 Schritt 2) — dug under the pulled-out
				// lobe, filled back in where the bay was pushed in.
				auto& pts = reg.get<SplineComponent>(spline).controlPoints;
				pts[4].x += 8.0f; pts[4].z -= 6.0f;
				pts[5].x += 8.0f;
				pts[7].z -= 8.0f;
				const uint32_t before = tc.water.wetCells(body);
				const float lobeBefore = terrainHeightAt(tc, 27.0f, -12.0f), bayBefore = terrainHeightAt(tc, 4.0f, 16.0f);
				TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);   // the sync inside it reshapes
				const float chx = 40.0f, chz = 6.4f;   // far down the channel the brush dug
				char b3[320];
				std::snprintf(b3, sizeof b3, "; reshaped: %u -> %u cells, channel still wet: %d, island still dry: %d"
				              ", ground under the pulled lobe (27,-12) %.2f -> %.2f m, in the pushed-in bay (4,16) %.2f -> %.2f m",
				              before, tc.water.wetCells(body),
				              HE::water::bodyAt(tc, chx, chz) == body ? 1 : 0,
				              HE::water::bodyAt(tc, -8.0f, 3.0f) == HE::water::kNoBody ? 1 : 0,
				              lobeBefore, terrainHeightAt(tc, 27.0f, -12.0f), bayBefore, terrainHeightAt(tc, 4.0f, 16.0f));
				note += b3;
			}
			if (dragIt)
			{
				// The east tip (point 5, at (30,0)) dragged a metre per frame; each
				// frame is what the editor's own frame does with a moved point — the
				// spline sync and the chunk rebuild, both inside updateTerrains.
				const std::vector<float> start = tc.sculptHeights;
				double worstMs = 0.0, sumMs = 0.0;
				int frames = 0;
				auto frameAt = [&](float tipX)
				{
					reg.get<SplineComponent>(spline).controlPoints[5].x = tipX;
					const auto t0 = std::chrono::steady_clock::now();
					TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
					const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
					worstMs = std::max(worstMs, ms); sumMs += ms; ++frames;
					HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_LAKEEDIT drag: tip x %.0f -> ground (36,0) %.2f m, "
					            "(41,0) %.2f m, %u wet cells, chunks rebuilt %s, frame %.2f ms",
					            tipX, terrainHeightAt(tc, 36.0f, 0.0f), terrainHeightAt(tc, 41.0f, 0.0f),
					            tc.water.wetCells(body), (tc.dirty || tc.regionDirty) ? "NO (still dirty)" : "yes", ms);
				};
				for (int i = 1; i <= 12; ++i) frameAt(30.0f + static_cast<float>(i));
				if (mode == "dragback")
					for (int i = 11; i >= 0; --i) frameAt(30.0f + static_cast<float>(i));
				float worstDiff = 0.0f;
				uint32_t differ = 0;
				for (size_t i = 0; i < start.size() && i < tc.sculptHeights.size(); ++i)
				{
					const float d = std::fabs(tc.sculptHeights[i] - start[i]);
					if (d > 0.0f) ++differ;
					worstDiff = std::max(worstDiff, d);
				}
				char db[240];
				std::snprintf(db, sizeof db, "; dragged %d frames (%u x %u vertices), frame %.2f ms mean, %.2f ms worst; "
				              "against the ground before the drag: %u vertices differ, by %.4f m at most",
				              frames, tc.resolution, tc.resolution, frames ? sumMs / frames : 0.0, worstMs, differ, worstDiff);
				note += db;
			}
			if (playIt)
			{
				const float groundBefore = terrainHeightAt(tc, 36.0f, 0.0f);
				setPlayMode(true);
				const bool played = m_isPlaying && m_physicsWorld;
				char pb[600];
				int n = std::snprintf(pb, sizeof pb, "; play %s", played ? "started" : "did NOT start");
				if (played)
				{
					// Down onto (36,0) from well above it: what the player would stand on.
					auto colliderAt = [&](float x, float z)
					{
						const auto hit = m_physicsWorld->raycast(glm::vec3(x, 400.0f, z), glm::vec3(0.0f, -1.0f, 0.0f), 200.0f);
						return hit.hit ? hit.point.y - 300.0f : 9999.0f;
					};
					auto tick = [&]
					{
						SceneSystems::tickWorld(*m_editorWorld, contentManager(), r, m_editorCamera.position(),
						                        1.0f / 60.0f, m_physicsWorld.get(), false);
					};
					tick();   // a plain play frame first: nothing moved yet
					const float colliderStart = colliderAt(36.0f, 0.0f);
					reg.get<SplineComponent>(spline).controlPoints[5].x = 40.0f;
					tick();   // the frame of the drag: water, bed and chunks follow; the collider is queued
					const float groundPlay = terrainHeightAt(tc, 36.0f, 0.0f);
					const float colliderDrag = colliderAt(36.0f, 0.0f);
					tick();   // the next frame with the point at rest: the collider catches up
					const float colliderRest = colliderAt(36.0f, 0.0f);
					n += std::snprintf(pb + n, sizeof pb - n,
					                   ", ground (36,0) %.2f -> %.2f m while playing, collider %.2f -> %.2f on the drag frame "
					                   "-> %.2f the frame after",
					                   groundBefore, groundPlay, colliderStart, colliderDrag, colliderRest);
					setPlayMode(false);
					// The restore replaced every entity: find the landscape and the spline again.
					auto tv = reg.view<TerrainComponent>();
					auto sv = reg.view<SplineComponent>();
					if (tv.begin() != tv.end() && sv.begin() != sv.end())
					{
						const Entity land2 = *tv.begin();
						const Entity spline2 = *sv.begin();
						TerrainComponent& tc2 = reg.get<TerrainComponent>(land2);
						TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);   // the first edit-mode frame
						const HE::water::Body* b2 = tc2.water.findBody(body);
						const float groundStop = terrainHeightAt(tc2, 36.0f, 0.0f);
						reg.get<SplineComponent>(spline2).controlPoints[5].x = 40.0f;
						TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
						n += std::snprintf(pb + n, sizeof pb - n,
						                   "; stopped %s: ground (36,0) %.2f m, lake digs %d, bed patch %s; "
						                   "the same pull in edit mode -> %.2f m",
						                   m_isPlaying ? "NOT" : "ok", groundStop, b2 && b2->digsBed ? 1 : 0,
						                   b2 && !b2->groundPatch.empty() ? "kept" : "EMPTY",
						                   terrainHeightAt(tc2, 36.0f, 0.0f));
						shown = spline2;
					}
					else
					{
						n += std::snprintf(pb + n, sizeof pb - n, "; the restore lost the landscape or the spline");
						shown = entt::null;
					}
				}
				note += pb;
			}
			if (undoIt)
			{
				// m_undo.undo()/redo() restore a full snapshot, replacing every
				// entity (same as the WATERBRUSH witness above) — land/spline/tc
				// no longer name anything afterwards, find them again by component.
				auto findTerrain = [&]() -> TerrainComponent& {
					auto view = reg.view<TerrainComponent>();
					return reg.get<TerrainComponent>(*view.begin());
				};
				auto findSpline = [&]() -> Entity {
					auto view = reg.view<SplineComponent>();
					return view.begin() != view.end() ? *view.begin() : entt::null;
				};
				const uint32_t beforeUndo = tc.water.wetCells(body);
				const bool undone = m_undo.undo();
				TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
				const uint32_t afterUndo = findTerrain().water.wetCells(body);
				bool redone = false;
				uint32_t afterRedo = afterUndo;
				if (redoIt)
				{
					redone = m_undo.redo();
					TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
					afterRedo = findTerrain().water.wetCells(body);
				}
				shown = findSpline();
				char ub[200];
				std::snprintf(ub, sizeof ub, "; undo %s: %u -> %u cells",
				              undone ? "ok" : "FAILED", beforeUndo, afterUndo);
				note += ub;
				if (redoIt)
				{
					char rb[120];
					std::snprintf(rb, sizeof rb, "; redo %s: -> %u cells",
					              redone ? "ok" : "FAILED", afterRedo);
					note += rb;
				}
			}
		}
		m_selection.clear();
		if (shown != entt::null) m_selection.add(shown);
		DebugDrawBuffer guides;
		HE::Ed::ViewportOverlays::appendSplineGuides(*m_editorWorld, m_selection, SplineEdit::GuideState{},
		                                             m_editorCamera.position(), guides);
		r->SetDebugLines(guides.lines());
		if (const char* hg = std::getenv("HE_DUMP_WATERHIDEGROUND"); hg && std::atoi(hg) != 0)
			for (auto [ce, cc, mc] : reg.view<TerrainChunkComponent, MeshComponent>().each())
				mc.visible = false;
		// The bed alone (Thema 188 Schritt 3): with the water drawn, a bed left
		// behind under a moved outline looks exactly like one that followed.
		if (const char* hs = std::getenv("HE_DUMP_WATERHIDESHEET"); hs && std::atoi(hs) != 0)
			for (auto [we, wsc, mc] : reg.view<WaterSurfaceComponent, MeshComponent>().each())
				mc.visible = false;
		const WaterSurface::Stats& ws = WaterSurface::lastStats();
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_LAKEEDIT witness (mode %s): %s | surfaces %u, triangles %u, guide lines %zu",
		            le, note.c_str(), ws.terrains, ws.triangles, guides.lines().size());
	}

	// ── Mountain witness (HE_DUMP_MOUNTAINTEST=before|after): a gently rolling
	// 240 m landscape at y=300; "after" grows one TerrainGenerate::mountain in a
	// circle around its centre. The before/after pair is the oracle: the frames
	// may differ only over the footprint (and its shadow), the base relief must
	// show through the formation (additive), and the flank must run out into the
	// untouched ground without a step. Area/params via HE_DUMP_MTRADIUS,
	// MTHEIGHT, MTFALLOFF, MTROUGH, MTSEED. The log line carries the Result and
	// the height the op ADDED along +X — centre, half radius, mid-falloff, one
	// metre inside the rim, two metres outside — as a numeric twin to the image.
	if (const char* mt = std::getenv("HE_DUMP_MOUNTAINTEST"); mt && *mt && m_editorWorld)
	{
		auto envF = [](const char* k, float d){ const char* v = std::getenv(k); return v && *v ? static_cast<float>(std::atof(v)) : d; };
		auto& reg = m_editorWorld->registry();
		auto land = m_editorWorld->createEntity("MountainLandscape");
		TransformComponent ltf;
		// HE_DUMP_LANDY moves the witness landscape off y=300 (Thema 159: the GI
		// G-buffer stores world positions as half floats, quantised by height).
		const char* landY = std::getenv("HE_DUMP_LANDY");
		ltf.position = glm::vec3(0.0f, landY && *landY ? static_cast<float>(std::atof(landY)) : 300.0f, 0.0f); // clear of any loaded scene
		reg.emplace<TransformComponent>(land, ltf);
		TerrainComponent ltc;
		ltc.sizeX = ltc.sizeZ = 240.0f;
		ltc.resolution  = 257;   // already 2ⁿ+1 → no resample
		ltc.heightScale = 4.0f;  // low rolling base the formation must sit ON
		ltc.seed        = 7;
		ltc.dirty       = true;
		if (std::string_view(mt) == "after")
		{
			TerrainSculpt::ensureHeights(ltc);
			const std::vector<float> base = ltc.sculptHeights;
			TerrainGenerate::Area area;
			area.radiusX = area.radiusZ = envF("HE_DUMP_MTRADIUS", 60.0f);
			TerrainGenerate::Params p;
			p.maxHeight = envF("HE_DUMP_MTHEIGHT", 40.0f);
			p.falloff   = envF("HE_DUMP_MTFALLOFF", 30.0f);
			p.roughness = envF("HE_DUMP_MTROUGH", 0.5f);
			p.seed      = static_cast<int>(envF("HE_DUMP_MTSEED", 1.0f));
			const TerrainGenerate::Result res = TerrainGenerate::mountain(ltc, area, p);
			const uint32_t n    = ltc.resolution;
			const float    step = ltc.sizeX / static_cast<float>(n - 1);
			auto addedAt = [&](float x) {
				const uint32_t xi = static_cast<uint32_t>(std::lround((x + ltc.sizeX * 0.5f) / step));
				const size_t   i  = static_cast<size_t>(n / 2) * n + std::min(xi, n - 1);
				return ltc.sculptHeights[i] - base[i];
			};
			const float rad = area.radiusX;
			char line[320];
			std::snprintf(line, sizeof line,
				"EditorApplication: HE_DUMP_MOUNTAINTEST ok=%d changed=%u peakAdded=%.2f "
				"min=%.2f max=%.2f | added along +X: centre=%.2f r/2=%.2f "
				"mid-falloff=%.2f rim-1m=%.3f rim+2m=%.3f",
				res.ok ? 1 : 0, res.changed, res.peakAdded, res.minHeight, res.maxHeight,
				addedAt(0.0f), addedAt(rad * 0.5f), addedAt(rad - p.falloff * 0.5f),
				addedAt(rad - 1.0f), addedAt(rad + 2.0f));
			HE_LOG_INFO(Editor, "%s", line);
		}
		reg.emplace<TerrainComponent>(land, ltc);
		// The headless dump renders from OnInit, BEFORE the main loop's
		// SceneSystems::tickWorld — without this there are no chunks to draw.
		TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
		HE_LOG_INFO(Editor, "%s",
			(std::string("EditorApplication: HE_DUMP_MOUNTAINTEST landscape added (") + mt + ")").c_str());
	}

	// ── Terrain LOD tick (HE_DUMP_TERRAINTICK=1, Thema 190) ──────────────────
	// The dump renders straight from OnInit and never ticks the world, so every
	// chunk stays at LOD0 and no tessellated level is built: a seam between two
	// chunks at DIFFERENT detail never exists here. This runs the two systems
	// that pick a chunk's level, from the dump camera, a few times (the refined
	// level is built a few chunks per tick). HE_DUMP_LODSCALE sets every
	// landscape's lodDistanceScale (0.1 = LOD steps every ~0.6 chunk widths),
	// HE_DUMP_TESS its tessellationFactor (2 | 4). The log line counts the
	// chunks per level — the witness that the seam under test is a mixed one.
	if (const char* tt = std::getenv("HE_DUMP_TERRAINTICK"); tt && *tt && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		const char* ls = std::getenv("HE_DUMP_LODSCALE");
		const char* ts = std::getenv("HE_DUMP_TESS");
		for (auto [e, tc] : reg.view<TerrainComponent>().each())
		{
			if (ls && *ls) tc.lodDistanceScale   = static_cast<float>(std::atof(ls));
			if (ts && *ts) tc.tessellationFactor = std::atoi(ts);
			tc.dirty = true;
		}
		TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
		const glm::vec3 camPos = m_editorCamera.position();
		for (int i = 0; i < std::max(1, std::atoi(tt)) * 8; ++i)
		{
			TerrainSystem::updateTessellation(*m_editorWorld, contentManager(), r, camPos);
			LODSystem::update(*m_editorWorld, camPos);
			// HE_DUMP_NOSTITCH=1: the unstitched seams, for the A/B against the fix.
			if (const char* ns = std::getenv("HE_DUMP_NOSTITCH"); !(ns && *ns == '1'))
				TerrainSystem::stitchSeams(*m_editorWorld, contentManager(), r);
		}
		int perLevel[5] = {};   // LOD0..3, refined
		int stitched = 0;
		for (auto [e, lod, cc] : reg.view<LODComponent, TerrainChunkComponent>().each())
		{
			++perLevel[lod.current == LODComponent::kRefined ? 4 : std::min<int>(lod.current, 3)];
			if (lod.stitchedMeshId != HE::UUID{}) ++stitched;
		}
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_TERRAINTICK chunks LOD0=%d LOD1=%d LOD2=%d "
			"LOD3=%d refined=%d stitched=%d (camera %.1f %.1f %.1f)", perLevel[0], perLevel[1],
			perLevel[2], perLevel[3], perLevel[4], stitched, camPos.x, camPos.y, camPos.z);
	}
}

void EditorApplication::dumpFrameHeadless()
{
	if (m_dumpPath.empty() || m_dumpDone) return;
	IRenderer* r = renderer();
	if (!r)
	{
		HE_LOG_ERROR(Editor, "%s", "EditorApplication: no renderer for frame dump");
		m_dumpDone = true;
		return;
	}

	// Render the scene into a fixed offscreen target a few times, bypassing the
	// ImGui overlay and the window swap. Doing this here (before the paced main
	// loop) means it works even when the window is occluded / App-Napped on
	// macOS — where the normal loop throttles to a near-frozen frame rate and a
	// loop-driven capture never fires.
	r->SetOverlayCallback(nullptr);
	{
		// HE_DUMP_QUALITYPRESET=Low|Medium|High|Ultra: the quality preset for this
		// capture only, taken the way a script's Set Quality Level takes it while
		// the preview plays — into the play-local copy that syncGraphicsSource and
		// projectShadowSettings follow, so the project's file is never touched. It
		// comes first: every override below (HE_DUMP_AA, HE_DUMP_GI, …) still wins
		// over the preset's value.
		if (const char* v = std::getenv("HE_DUMP_QUALITYPRESET"); v && *v)
		{
			HE::QualityPreset preset = HE::QualityPreset::Custom;
			if (!HE::qualityPresetFromName(v, preset) || preset == HE::QualityPreset::Custom)
				HE_LOG_WARN(Editor, "EditorApplication: HE_DUMP_QUALITYPRESET '%s' is not a preset "
				                    "(Low, Medium, High, Ultra) — ignored", v);
			else
			{
				m_playGraphics = m_projectLoaded ? m_projectManager.currentProject().settings.graphics
				                                 : HE::ProjectGraphics{};
				m_playShadows  = m_projectLoaded ? m_projectManager.currentProject().settings.shadows
				                                 : HE::ProjectShadowSettings{};
				if (!m_playGraphics.enabled) EditorGraphics::capture(m_editorConfig, m_playGraphics);
				HE::applyQualityPreset(preset, m_playGraphics, m_playShadows);
				m_playQualityActive = true;
				syncGraphicsSource();   // m_editorConfig now holds the preset's values
				HE_LOG_INFO(Editor, "EditorApplication: frame dump at quality preset %s",
				            HE::qualityPresetName(preset));
			}
		}
	}
	{
		// HE_DUMP_BLOOM=0|1: the bloom toggle for this capture only — the control
		// shot that proves a bloom A/B has any bloom in it to compare.
		IRenderer::BloomSettings bloom{
			m_editorConfig.BloomEnabled, m_editorConfig.BloomThreshold, m_editorConfig.BloomIntensity};
		if (const char* v = std::getenv("HE_DUMP_BLOOM"); v && *v) bloom.enabled = std::atof(v) > 0.5;
		r->SetBloomSettings(bloom);
	}
	{
		// HE_DUMP_SSAO: override the persisted SSAO toggle for this capture only
		// (the GI / SSR twins below do the same), so an SSAO pre-pass A/B does
		// not depend on the Preferences state of whoever ran the editor last.
		const bool dumpSSAO = [&]{
			const char* v = std::getenv("HE_DUMP_SSAO");
			return v && *v ? std::atof(v) > 0.5 : m_editorConfig.SSAOEnabled;
		}();
		r->SetSSAOSettings(IRenderer::SSAOSettings{
			dumpSSAO, m_editorConfig.SSAORadius, m_editorConfig.SSAOIntensity,
			m_editorConfig.SSAOMethod});
	}
	{
		// HE_DUMP_DOF (+ DOFFOCUS / DOFRANGE / DOFAPERTURE): override the
		// depth-of-field settings for this capture only, so he_shot.py can A/B
		// the pass and move the focus plane without touching config.json.
		IRenderer::DepthOfFieldSettings dof{
			m_editorConfig.DoFEnabled, m_editorConfig.DoFFocusDistance,
			m_editorConfig.DoFFocusRange, m_editorConfig.DoFAperture};
		if (const char* v = std::getenv("HE_DUMP_DOF"); v && *v)         dof.enabled       = std::atof(v) > 0.5;
		if (const char* v = std::getenv("HE_DUMP_DOFFOCUS"); v && *v)    dof.focusDistance = static_cast<float>(std::atof(v));
		if (const char* v = std::getenv("HE_DUMP_DOFRANGE"); v && *v)    dof.focusRange    = static_cast<float>(std::atof(v));
		if (const char* v = std::getenv("HE_DUMP_DOFAPERTURE"); v && *v) dof.aperture      = static_cast<float>(std::atof(v));
		r->SetDepthOfFieldSettings(dof);
	}
	{
		// HE_DUMP_MOTIONBLUR (+ MBINTENSITY / MBMAX): override the motion-blur
		// settings for this capture only. The camera motion itself comes from
		// HE_DUMP_MBYAWSTEP / MBPITCHSTEP at the capture loop below.
		IRenderer::MotionBlurSettings mb{
			m_editorConfig.MotionBlurEnabled, m_editorConfig.MotionBlurIntensity,
			m_editorConfig.MotionBlurMax};
		if (const char* v = std::getenv("HE_DUMP_MOTIONBLUR"); v && *v)  mb.enabled   = std::atof(v) > 0.5;
		if (const char* v = std::getenv("HE_DUMP_MBINTENSITY"); v && *v) mb.intensity = static_cast<float>(std::atof(v));
		if (const char* v = std::getenv("HE_DUMP_MBMAX"); v && *v)       mb.maxBlur   = static_cast<float>(std::atof(v));
		r->SetMotionBlurSettings(mb);
	}
	r->SetShadowSettings(projectShadowSettings());
	{
		// HE_DUMP_AA / HE_DUMP_RENDERSCALE / HE_DUMP_SPECAA: override the AA mode,
		// the render scale and the specular-AA toggle for this capture only, so
		// he_shot.py can A/B the modes without touching config.json.
		IRenderer::AntiAliasingSettings aa;
		aa.method             = m_editorConfig.AntiAliasing;
		aa.sharpness          = m_editorConfig.AASharpness;
		aa.renderScale        = m_editorConfig.RenderScale;
		aa.specularAA         = m_editorConfig.SpecularAA;
		aa.specularAAStrength = m_editorConfig.SpecularAAStrength;
		if (const char* v = std::getenv("HE_DUMP_AA");          v && *v) aa.method      = std::atoi(v);
		if (const char* v = std::getenv("HE_DUMP_RENDERSCALE"); v && *v) aa.renderScale = static_cast<float>(std::atof(v));
		// HE_DUMP_SPECAA doubles as the STRENGTH: 0 = off, otherwise that value.
		// The effect is a fraction of a roughness unit at normal strength, so an
		// A/B that can only toggle it proves nothing headless — being able to
		// exaggerate is what makes "does this reach the shader at all?" answerable.
		if (const char* v = std::getenv("HE_DUMP_SPECAA"); v && *v)
		{
			const float s = static_cast<float>(std::atof(v));
			aa.specularAA         = s > 0.0f;
			aa.specularAAStrength = s > 0.0f ? s : aa.specularAAStrength;
		}
		r->SetAntiAliasingSettings(aa);
		// HE_DUMP_TEXQUALITY=<0|1|2>: texture quality for this capture only, the
		// A/B knob for he_shot.py (0 Low = two mip levels off, 2 High = all).
		IRenderer::QualitySettings qs{ m_editorConfig.TextureQuality, m_editorConfig.MaterialQuality };
		if (const char* v = std::getenv("HE_DUMP_TEXQUALITY"); v && *v) qs.textureQuality = std::atoi(v);
		// HE_DUMP_MATQUALITY=<0|1|2>: the same for the material quality lane.
		if (const char* v = std::getenv("HE_DUMP_MATQUALITY"); v && *v) qs.materialQuality = std::atoi(v);
		r->SetQualitySettings(qs);
	}
	{
		// HE_DUMP_GI: override the persisted GI toggle for this capture only (does
		// not touch config.json), so he_shot.py can compare GI-on vs GI-off without
		// the editor's Preferences state leaking between captures.
		const bool dumpGI = [&]{
			const char* v = std::getenv("HE_DUMP_GI");
			return v && *v ? std::atof(v) > 0.5 : m_editorConfig.GlobalIlluminationEnabled;
		}();
		IRenderer::GISettings gi{ dumpGI, m_editorConfig.GIIndirectIntensity, m_editorConfig.GILightRadius };
		gi.shadowRays = IRenderer::GISettings::shadowRaysForQuality(m_editorConfig.GIShadowQuality);
		// HE_DUMP_GISHADOWRAYS=n / HE_DUMP_GISHADOWFILTER=0|1: A/B the shadow
		// mask's rays per pixel and its edge-aware filter on any backend.
		if (const char* v = std::getenv("HE_DUMP_GISHADOWRAYS"); v && *v)   gi.shadowRays   = std::atoi(v);
		if (const char* v = std::getenv("HE_DUMP_GISHADOWFILTER"); v && *v) gi.shadowFilter = std::atof(v) > 0.5;
		// HE_GI_REFERENCE=1: the converged shadow mask the others are measured
		// against (Thema 134, scripts/gi-shadow-repro/ana134.py) — 256 rays,
		// history 0.98, no spatial filter. Every backend renders its own.
		if (const char* v = std::getenv("HE_GI_REFERENCE"); v && *v && std::atof(v) > 0.5)
		{
			gi.shadowRays    = 256;
			gi.shadowHistory = 0.98f;
			gi.shadowFilter  = false;
		}
		r->SetGISettings(gi);
	}
	{
		// HE_DUMP_OCCLUSION: override the persisted occlusion-culling toggle for
		// this capture only, so he_shot.py can A/B the culler: the two captures
		// must be pixel-identical, only "dump counters" (visible=, occluded=)
		// may differ.
		const bool dumpOcc = [&]{
			const char* v = std::getenv("HE_DUMP_OCCLUSION");
			return v && *v ? std::atof(v) > 0.5 : m_editorConfig.OcclusionCulling;
		}();
		r->SetOcclusionCullingSettings(IRenderer::OcclusionCullingSettings{ dumpOcc });
	}
	{
		// HE_DUMP_SSR: override the persisted SSR toggle for this capture only.
		// HE_DUMP_SSRQUALITY: override the quality tier (0 = raw trace without
		// the P4 blur, 1/2 = blurred) for headless A/B of the blur passes.
		const bool dumpSSR = [&]{
			const char* v = std::getenv("HE_DUMP_SSR");
			return v && *v ? std::atof(v) > 0.5 : m_editorConfig.SSREnabled;
		}();
		IRenderer::SSRSettings ssr{
			dumpSSR, m_editorConfig.SSRIntensity, m_editorConfig.SSRMaxRoughness};
		ssr.quality = m_editorConfig.SSRQuality;
		if (const char* q = std::getenv("HE_DUMP_SSRQUALITY"); q && *q)
			ssr.quality = std::atoi(q);
		r->SetSSRSettings(ssr);
	}
	{
		// HE_DUMP_GIREFL: override the persisted GI-reflections toggle for this
		// capture only (ray-traced-reflections A/B without touching config.json).
		// HE_DUMP_GIREFLQUALITY: override the tier (0 raw / 1 blur / 2 glossy).
		const bool dumpGR = [&]{
			const char* v = std::getenv("HE_DUMP_GIREFL");
			return v && *v ? std::atof(v) > 0.5 : m_editorConfig.GIReflectionsEnabled;
		}();
		IRenderer::GIReflectionSettings gr;
		gr.enabled      = dumpGR;
		gr.intensity    = m_editorConfig.GIReflIntensity;
		gr.maxRoughness = m_editorConfig.GIReflMaxRoughness;
		// HE_DUMP_GIREFLBLUR: headless A/B of the blur without touching config.
		gr.blur         = m_editorConfig.GIReflBlur;
		if (const char* b = std::getenv("HE_DUMP_GIREFLBLUR"); b && *b)
			gr.blur = std::atof(b) > 0.5;
		gr.quality      = m_editorConfig.GIReflQuality;
		gr.bounces      = m_editorConfig.GIReflBounces;
		if (const char* q = std::getenv("HE_DUMP_GIREFLQUALITY"); q && *q)
			gr.quality = std::atoi(q);
		// HE_DUMP_GIREFLBOUNCES: bounce-count A/B (mirror seen in a mirror).
		if (const char* bc = std::getenv("HE_DUMP_GIREFLBOUNCES"); bc && *bc)
			gr.bounces = std::atoi(bc);
		gr.enabled = gr.enabled && r->GetCapabilities().supportsGIReflections;
		r->SetGIReflectionSettings(gr);
	}
	{
		// HE_DUMP_RENDERPATH: override the persisted render path for this capture
		// only (he_shot Forward/Deferred A/B without touching config.json).
		int path = m_editorConfig.RenderPath;
		if (const char* v = std::getenv("HE_DUMP_RENDERPATH"); v && *v)
			path = (std::string(v) == "1" || std::string(v) == "deferred") ? 1 : 0;
		r->SetRenderPath((path == 1 && r->GetCapabilities().supportsDeferredRendering)
			? HE::RenderPath::Deferred : HE::RenderPath::Forward);
	}
	{
		// HE_DUMP_VIEWMODE=unlit|wireframe|basecolor|… (or HE_DUMP_GBUFFER=1..4):
		// the viewport's view mode for this capture. Explicitly Lit otherwise —
		// the backend seeded its own from HE_DUMP_GBUFFER at Initialize, which
		// is the same answer, but a capture should not depend on that.
		r->SetViewMode(HE::Ed::viewModeOverrideFromEnv(HE::ViewMode::Lit));
	}

	// The witness scenes (HE_DUMP_SKYTEST … HE_DUMP_TERRAINTICK): what this
	// capture shows, built before the environment push and the warmup below.
	HE::UUID s_matTestId{}; // material-test id, reused by the preview-path witness below
	HE::UUID s_layerMatId{}; // landscape layer material, re-authored after the warmup

	// HE_DUMP_AUTOLANDARRIVE=<dir> (Thema 210): the auto material's three texture
	// arrays arrive LATE, the way an EngineContent download lands them in the
	// per-user cache while the editor runs. The three T_Landscape_*_Array.hasset
	// are copied from <dir> into GlobalState::engineContentCacheDir() and loaded,
	// either before the scene is built (HE_DUMP_AUTOLANDARRIVEAT=early) or halfway
	// through the settle frames (=mid, the default), after the backend has
	// already resolved the material's array slots once. Same files, same binary,
	// only the moment differs: early is the first-load picture, mid is the
	// "after the arrays were (re)loaded" one. Needs a private HOME whose cache
	// lacks them and a deploy without them in EngineContent; it never overwrites
	// a file that is already there.
	const char* arriveDir = std::getenv("HE_DUMP_AUTOLANDARRIVE");
	const char* arriveAt  = std::getenv("HE_DUMP_AUTOLANDARRIVEAT");
	const bool  arriveWitness = arriveDir && *arriveDir;
	const bool  arriveEarly   = arriveWitness && arriveAt && std::string_view(arriveAt) == "early";
	auto arriveArrays = [&](const char* when)
	{
		namespace fs = std::filesystem;
		// The arrays of the texture group HE_DUMP_AUTOLANDGROUP names (default Mountains), Thema 233.
		const HE::AutoLandscapeGroup* arriveGroup = &HE::autoLandscapeGroup(HE::AutoLandscapeGroupId::Mountains);
		if (const char* gn = std::getenv("HE_DUMP_AUTOLANDGROUP"); gn && *gn)
			for (const HE::AutoLandscapeGroup& g : HE::kAutoLandscapeGroups)
				if (std::string_view(gn) == g.name) arriveGroup = &g;
		for (const char* rel : arriveGroup->arrayPaths)
		{
			const std::string relPath(rel);
			const std::string leaf = fs::path(relPath).filename().string();
			const fs::path dst = GlobalState::engineContentCacheDir()
			                   / fs::path(relPath.substr(std::strlen("Engine/")));
			std::error_code ec;
			const bool before = fs::exists(contentManager().resolveAbsolutePath(relPath), ec);
			if (!before)
			{
				fs::create_directories(dst.parent_path(), ec);
				fs::copy_file(fs::path(arriveDir) / leaf, dst, fs::copy_options::skip_existing, ec);
			}
			const TextureAsset* t = contentManager().getTexture(contentManager().loadAsset(relPath));
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_AUTOLANDARRIVE (%s) %s: %s, loaded %s "
				"(%ux%u, %u layers, %u mips)", when, leaf.c_str(),
				before ? "WAS ALREADY THERE" : (ec ? "copy FAILED" : "copied"),
				t ? "yes" : "NO", t ? t->width : 0u, t ? t->height : 0u,
				t ? t->layers : 0u, t ? t->mipLevels : 0u);
		}
		contentManager().noteContentChanged();
	};
	if (arriveEarly) arriveArrays("early, before the scene");

	buildDumpWitnessScenes(r, s_matTestId, s_layerMatId);

	pushEnvironment(0.0f); // scene environment from the World entity (no auto-advance)
	r->SetViewportSize(1280, 720);
	// Warm the material pipelines before rendering (mirrors openScene) so the dump
	// exercises the warmed path — the draw loop then hits the cache instead of
	// cross-compiling mid-encoder.
	if (m_editorWorld) r->WarmupMaterials(SceneSystems::collectAssetRefs(*m_editorWorld));

	// ── Re-author the landscape layers AFTER the warmup (HE_DUMP_LAYEREDIT) ──
	// The reported bug is "the layer blend works exactly once — edit the layers
	// afterwards and the landscape is white". In the editor that edit lands on an
	// ALREADY-WARMED scene, so the mutation has to happen after WarmupMaterials
	// or the witness would exercise the warm path instead of the lazy one.
	// Mirrors MaterialEditorPanel::applyGraph: reload the graph from the asset's
	// own JSON, change it, regenerate, write the results back in place.
	//   recolor — repaint layer 0 (smallest possible edit)
	//   add     — append a fourth layer with its own colour
	//   remove  — drop the middle layer, dropping its link like the node UI does
	if (const char* le = std::getenv("HE_DUMP_LAYEREDIT");
	    le && *le && s_layerMatId != HE::UUID{})
	{
		MaterialAsset* mat = contentManager().getMaterialMutable(s_layerMatId);
		HE::MaterialGraph g;
		if (mat && HE::materialGraphFromJson(mat->nodeGraphJson, g))
		{
			HE::MatGraphNode* lb = nullptr;
			for (auto& n : g.nodes)
				if (n.type == HE::MatNodeType::LandscapeLayerBlend) { lb = &n; break; }
			const std::string mode(le);
			if (lb && mode == "recolor")
			{
				// The colour feeding pin 0 goes red → yellow.
				for (const auto& l : g.links)
					if (l.dstNode == lb->id && l.dstPin == 0)
						if (HE::MatGraphNode* c = g.findNode(l.srcNode))
						{ c->p[0] = 0.95f; c->p[1] = 0.85f; c->p[2] = 0.10f; }
			}
			else if (lb && mode == "add")
			{
				lb->s += "\nYellow";
				const int c = g.addNode(HE::MatNodeType::ConstColor);
				g.findNode(c)->p[0] = 0.95f; g.findNode(c)->p[1] = 0.85f; g.findNode(c)->p[2] = 0.10f;
				g.connect(c, 0, lb->id, 3);
			}
			else if (lb && mode == "remove")
			{
				lb->s = "Red\nGreen";                 // drop the third layer…
				g.disconnectInput(lb->id, 2);         // …and the link on its pin
			}
			if (mode == "noshader")
			{
				// Control: what a landscape looks like when the material's custom
				// shader is GONE and the renderer falls back to built-in PBR. That
				// fallback shades MaterialAsset::baseColor, which defaults to white
				// — the signature to compare any "the landscape went white" report
				// against.
				mat->customShaderFragGlsl.clear();
				mat->customShaderGBufGlsl.clear();
			}
			else
			{
				const HE::MatShaderGen gen = HE::generateFragment(g);
				mat->nodeGraphJson        = HE::materialGraphToJson(g);
				mat->customShaderFragGlsl = gen.glsl;
				mat->customShaderGBufGlsl = gen.glslGBuffer;
				mat->customShaderVertGlsl = gen.vertexBody;
				mat->customShaderDispGlsl = gen.displacementBody;
				mat->blendMode            = gen.blendMode;
				mat->domain               = gen.domain;
				mat->graphLayerNames      = gen.layerNames;
				mat->foliageSetId         = gen.foliageSetId;
			}
			HE_LOG_INFO(Editor, "%s",
				("EditorApplication: HE_DUMP_LAYEREDIT re-authored the layers (" + mode + ")").c_str());
		}
	}

	// ── Paint again after the edit (HE_DUMP_LAYERREPAINT) ────────────────────
	// The FIRST paint always goes through registerTexture — the witness paints
	// before the terrain's first updateTerrains. Every later paint takes the
	// other branch: replaceTexture + a DEFERRED InvalidateTexture. This exercises
	// that second branch, which is the only "runs once" asymmetry in the
	// weightmap path. Works with or without HE_DUMP_LAYEREDIT.
	// HE_DUMP_LAYERREPAINT=mid paints halfway through the settle frames instead
	// (below), once the backend has already resolved and cached the weightmap.
	if (const char* rp = std::getenv("HE_DUMP_LAYERREPAINT"); rp && *rp && std::string(rp) != "mid" && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		for (auto [te, tc] : reg.view<TerrainComponent>().each())
		{
			TerrainPaint::paint(tc, 30.0f, -25.0f, /*layer*/1, 14.0f, 5.0f, 1.0f);
			HE_LOG_INFO(Editor, "%s",
				"EditorApplication: HE_DUMP_LAYERREPAINT painted again after the edit");
		}
		TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
	}

	// Witness the material-preview offscreen path (HE_DUMP_PREVIEW + HE_PREVIEW_DUMP):
	// render the test material's preview sphere and let the backend dump it.
	// HE_DUMP_PREVIEWMAT=<content-relative .hasset> previews THAT material instead
	// (e.g. "Engine/Materials/Water.hasset"), and HE_DUMP_PREVIEWTIME=<seconds> hands
	// the preview the engine clock the Material Editor hands it every frame — two runs
	// at different times must differ for a material that reads Time, and match for one
	// that does not (the noise floor). Without it the preview is the frozen still the
	// Content Browser thumbnails use.
	HE::UUID pvMat = s_matTestId;
	if (const char* pmat = std::getenv("HE_DUMP_PREVIEWMAT"); pmat && *pmat && std::getenv("HE_DUMP_PREVIEW"))
	{
		pvMat = contentManager().loadAsset(pmat);
		HE_LOG_INFO(Editor, "%s", (std::string("EditorApplication: preview material '") + pmat
			+ (pvMat != HE::UUID{} ? "' loaded" : "' NOT FOUND")).c_str());
	}
	if (const char* pv = std::getenv("HE_DUMP_PREVIEW"); pv && *pv && pvMat != HE::UUID{})
	{
		// HE_DUMP_PREVIEW=1 → sphere (default); =2 cube, =3 plane (the editor's primitives).
		const int shape = std::clamp(std::atoi(pv) - 1, 0, 2);
		float pvTime = -1.0f;
		if (const char* pt = std::getenv("HE_DUMP_PREVIEWTIME"); pt && *pt)
			pvTime = static_cast<float>(std::atof(pt));
		// HE_DUMP_PREVIEWMESH=<content-relative path> witnesses the OTHER preview
		// subject: any static mesh the Material Editor's picker can choose (e.g.
		// "Engine/Meshes/Torus.hasset"), auto-framed on its bounds.
		HE::UUID pvMesh{};
		if (const char* pm = std::getenv("HE_DUMP_PREVIEWMESH"); pm && *pm)
		{
			pvMesh = contentManager().loadAsset(pm);
			HE_LOG_INFO(Editor, "%s", (std::string("EditorApplication: preview mesh '") + pm
				+ (pvMesh != HE::UUID{} ? "' loaded" : "' NOT FOUND")).c_str());
		}
		r->RenderMaterialPreview(contentManager(), pvMat, 512, 0.6f, 0.35f, 3.1f, shape, pvMesh, pvTime);
		// Stress the property-change→re-preview path (repro for the side-panel crash):
		// mutate the material's shader source + params like an editor edit would, then
		// re-preview. HE_DUMP_PREVIEW_STRESS=N repeats N times.
		if (const char* sp = std::getenv("HE_DUMP_PREVIEW_STRESS"); sp && *sp && pvMat == s_matTestId)
		{
			const int reps = std::max(1, std::atoi(sp));
			for (int k = 0; k < reps; ++k)
			{
				if (MaterialAsset* m = contentManager().getMaterialMutable(s_matTestId))
				{
					// Rebuild the graph's shader with a changed constant → new source hash
					// (forces a program/pipeline rebuild), and resize the preview target.
					HE::MaterialGraph g;
					if (!m->nodeGraphJson.empty()) HE::materialGraphFromJson(m->nodeGraphJson, g);
					const HE::MatShaderGen gen = HE::generateFragment(g);
					m->customShaderFragGlsl = gen.glsl + "\n// v" + std::to_string(k);
					m->shaderParamData.clear();
					for (const auto& slot : gen.params)
						m->shaderParamData.insert(m->shaderParamData.end(), slot.value, slot.value + 4);
				}
				r->InvalidateMaterial(s_matTestId);
				r->RenderMaterialPreview(contentManager(), s_matTestId, 200 + k * 16, 0.6f + k * 0.1f, 0.35f, 3.1f);
			}
			HE_LOG_INFO(Editor, "%s", "EditorApplication: preview stress loop done");
		}
	}
	// Witness a secondary scene viewport (HE_DUMP_SECONDARY=1 + HE_WORLD_PREVIEW_DUMP
	// =<file.ppm>): the same RenderWorldPreview call SecondaryViewportPanel makes,
	// over the editor world from the dump camera — which HE_DUMP_VIEW / HE_DUMP_ORTHO
	// above already put into an axis view — into slot 1, with the sky at the scene's
	// hour. The backend writes the LDR result. Pairs with DOFTEST: from Top in ortho
	// the five cubes must come out the same size, and the box-projection rule the
	// panel shares with the extractor is what puts them in the frame at all.
	if (const char* sv = std::getenv("HE_DUMP_SECONDARY"); sv && *sv && m_editorWorld)
	{
		WorldPreviewEnv env;
		env.sky           = r->GetEnvironment().skyEnabled && !m_editorCamera.orthographic();
		env.timeOfDay     = r->GetEnvironment().timeOfDay;
		env.cloudCoverage = r->GetEnvironment().cloudCoverage;
		env.grid          = true;
		glm::mat4 vp(1.0f);
		void* tex = r->RenderWorldPreview(contentManager(), *m_editorWorld, 640, 360,
		                                  m_editorCamera.makeOverride(), glm::vec3(0.0f), env, &vp,
		                                  /*slot=*/1);
		HE_LOG_INFO(Editor, "%s", tex ? "EditorApplication: secondary-viewport witness rendered (slot 1)"
		                              : "EditorApplication: secondary-viewport witness: backend has no world preview");
	}
	// Witness the Content-Browser thumbnail path (HE_DUMP_THUMB=<dir>): render the
	// material and static-mesh thumbnails through IRenderer::RenderAssetThumbnail —
	// the same call the asset grid makes — and write each as a PPM. Written from the
	// returned PIXELS, not from a GPU handle, so it proves the whole render →
	// readback → "what the tile will contain" chain, alpha included: the transparent
	// background is composited over a checkerboard, so an opaque-background
	// regression is visible rather than invisible.
	if (const char* tb = std::getenv("HE_DUMP_THUMB"); tb && *tb)
	{
		const std::filesystem::path dir(tb);
		std::error_code tec;
		std::filesystem::create_directories(dir, tec);
		auto dumpThumb = [&](const char* name, ThumbnailKind kind, const HE::UUID& id)
		{
			if (id == HE::UUID{}) return;
			std::vector<uint8_t> px;
			if (!r->RenderAssetThumbnail(contentManager(), kind, id, 128, px))
			{
				HE_LOG_WARN(Editor, "%s",
					(std::string("EditorApplication: thumbnail witness '") + name + "' produced nothing").c_str());
				return;
			}
			const int S = 128;
			std::ofstream f((dir / (std::string(name) + ".ppm")).string(), std::ios::binary);
			if (!f) return;
			f << "P6\n" << S << " " << S << "\n255\n";
			for (int y = 0; y < S; ++y)
				for (int x = 0; x < S; ++x)
				{
					const uint8_t* p = &px[(static_cast<size_t>(y) * S + x) * 4];
					const float a = p[3] / 255.0f;
					const uint8_t bg = ((x / 16 + y / 16) & 1) ? 90 : 150; // checkerboard
					for (int c = 0; c < 3; ++c)
					{
						const uint8_t v = static_cast<uint8_t>(p[c] * a + bg * (1.0f - a));
						f.write(reinterpret_cast<const char*>(&v), 1);
					}
				}
			HE_LOG_INFO(Editor, "%s",
				(std::string("EditorApplication: thumbnail witness wrote ") + name + ".ppm").c_str());
		};
		dumpThumb("material", ThumbnailKind::Material,   s_matTestId);
		dumpThumb("mesh",     ThumbnailKind::StaticMesh, HE::kDefaultCubeMeshId);
		// A texture tile is produced on the CPU, so it bypasses dumpThumb's
		// renderer call entirely. Uses the editor's own logo because it has real
		// alpha AND a non-square aspect — the two things the tile has to handle
		// (checkerboard behind transparency, letterbox instead of squash).
		{
			const char* bp = SDL_GetBasePath();
			const std::string logo = std::string(bp ? bp : "") + "Images/HC_Logo.png";
			int tw = 0, th = 0, tch = 0;
			if (unsigned char* px = stbi_load(logo.c_str(), &tw, &th, &tch, 4))
			{
				TextureAsset ta;
				ta.type = HE::AssetType::Texture;
				ta.name = "__thumbWitnessTex";
				ta.width = (uint32_t)tw; ta.height = (uint32_t)th; ta.channels = 4;
				ta.data.assign(px, px + (size_t)tw * th * 4);
				stbi_image_free(px);
				const HE::UUID texId = contentManager().registerTexture(std::move(ta));
				AssetThumbnailCache::setContext(r, &contentManager(), dir.string());
				std::vector<uint8_t> tp;
				if (AssetThumbnailCache::textureThumbnail(texId, tp))
				{
					const int TS = (int)AssetThumbnailCache::thumbnailSize();
					if (std::ofstream f((dir / "texture.ppm").string(), std::ios::binary); f)
					{
						f << "P6\n" << TS << " " << TS << "\n255\n";
						for (int i = 0; i < TS * TS; ++i)
							f.write(reinterpret_cast<const char*>(&tp[(size_t)i * 4]), 3);
					}
					HE_LOG_INFO(Editor, "%s",
						"EditorApplication: thumbnail witness wrote texture.ppm");
				}
				AssetThumbnailCache::setContext(nullptr, nullptr, "");
			}
		}
		// A widget tile lays the tree out and draws it through the UI pass. A
		// freshly created widget is an EMPTY tree, so the witness authors a small
		// one — a panel with a caption — otherwise there would be nothing to see
		// and "no quads" would look the same as "broken".
		{
			HE::UIWidgetTree tree;
			tree.canvasWidth = tree.canvasHeight = 512.0f;
			const int panelId = tree.add(HE::UIWidgetType::Panel);
			if (HE::UIElement* pe = tree.find(panelId))
			{
				pe->posX = 256.0f; pe->posY = 256.0f;
				pe->sizeX = 400.0f; pe->sizeY = 260.0f;
				HE::uiSetAnchorPreset(*pe, 0);
			}
			const int textId = tree.add(HE::UIWidgetType::Text);
			if (HE::UIElement* te = tree.find(textId))
			{
				te->parentId = panelId;
				te->posX = 200.0f; te->posY = 130.0f;
				te->sizeX = 340.0f; te->sizeY = 60.0f;
			}
			UIWidgetAsset wa;
			wa.type = HE::AssetType::Widget;
			wa.name = "__thumbWitnessWidget";
			wa.path = "__thumbWitnessWidget.hasset";
			wa.treeJson = HE::uiWidgetTreeToJson(tree);
			if (contentManager().saveAsset(wa))
			{
				AssetThumbnailCache::setContext(r, &contentManager(), dir.string());
				std::vector<uint8_t> wp;
				if (AssetThumbnailCache::widgetThumbnail(wa.path, wp))
				{
					const int TS = (int)AssetThumbnailCache::thumbnailSize();
					if (std::ofstream f((dir / "widget.ppm").string(), std::ios::binary); f)
					{
						f << "P6\n" << TS << " " << TS << "\n255\n";
						for (int i = 0; i < TS * TS; ++i)
						{
							const float a = wp[(size_t)i * 4 + 3] / 255.0f;
							const uint8_t bg = (((i % TS) / 16 + (i / TS) / 16) & 1) ? 90 : 150;
							for (int c = 0; c < 3; ++c)
							{
								const uint8_t v = (uint8_t)(wp[(size_t)i * 4 + c] * a + bg * (1.0f - a));
								f.write(reinterpret_cast<const char*>(&v), 1);
							}
						}
					}
					HE_LOG_INFO(Editor, "%s",
						"EditorApplication: thumbnail witness wrote widget.ppm");
				}
				else
					HE_LOG_WARN(Editor, "%s",
						"EditorApplication: thumbnail witness produced no widget tile");
				AssetThumbnailCache::setContext(nullptr, nullptr, "");
				std::error_code wrc;
				std::filesystem::remove(
					std::filesystem::path(contentManager().contentRoot()) / wa.path, wrc);
			}
		}
		// A particle tile steps a real pool and renders it through the dedicated
		// particle thumbnail path — worth witnessing because "did the simulation
		// actually produce particles" cannot be seen from the code.
		{
			ParticleGraphAsset pg;
			pg.type = HE::AssetType::ParticleSystem;
			pg.name = "__thumbWitnessParticles";
			pg.path = "__thumbWitnessParticles.hasset";
			pg.nodeGraphJson = HE::particleGraphToJson(HE::ParticleGraph::makeDefault());
			HE::UUID pid{};
			if (contentManager().saveAsset(pg)) pid = contentManager().loadAsset(pg.path);
			AssetThumbnailCache::setContext(r, &contentManager(), dir.string());
			std::vector<uint8_t> pp;
			if (pid != HE::UUID{} && AssetThumbnailCache::particleThumbnail(pid, pp))
			{
				const int TS = (int)AssetThumbnailCache::thumbnailSize();
				if (std::ofstream f((dir / "particles.ppm").string(), std::ios::binary); f)
				{
					f << "P6\n" << TS << " " << TS << "\n255\n";
					for (int i = 0; i < TS * TS; ++i)
					{
						const float a = pp[(size_t)i * 4 + 3] / 255.0f;
						const uint8_t bg = (((i % TS) / 16 + (i / TS) / 16) & 1) ? 90 : 150;
						for (int c = 0; c < 3; ++c)
						{
							const uint8_t v = (uint8_t)(pp[(size_t)i * 4 + c] * a + bg * (1.0f - a));
							f.write(reinterpret_cast<const char*>(&v), 1);
						}
					}
				}
				HE_LOG_INFO(Editor, "%s",
					"EditorApplication: thumbnail witness wrote particles.ppm");
			}
			else
				HE_LOG_WARN(Editor, "%s",
					"EditorApplication: thumbnail witness produced no particle tile");
			AssetThumbnailCache::setContext(nullptr, nullptr, "");
			std::error_code prc;
			std::filesystem::remove(
				std::filesystem::path(contentManager().contentRoot()) / pg.path, prc);
		}
		// A font tile is baked through UIFontCache, so it too skips the renderer.
		{
			const char* bp2 = SDL_GetBasePath();
			const std::string ttf = std::string(bp2 ? bp2 : "") + "Fonts/Roboto_Condensed-Bold.ttf";
			if (std::ifstream tf(ttf, std::ios::binary); tf)
			{
				FontAsset fo;
				fo.type = HE::AssetType::Font;
				fo.name = "__thumbWitnessFont";
				fo.path = "__thumbWitnessFont.hasset";
				fo.fontData.assign(std::istreambuf_iterator<char>(tf), std::istreambuf_iterator<char>());
				HE::UUID fid{};
				if (contentManager().saveAsset(fo)) fid = contentManager().loadAsset(fo.path);
				AssetThumbnailCache::setContext(r, &contentManager(), dir.string());
				std::vector<uint8_t> fp;
				if (AssetThumbnailCache::fontThumbnail(fid, fp))
				{
					const int TS = (int)AssetThumbnailCache::thumbnailSize();
					if (std::ofstream f((dir / "font.ppm").string(), std::ios::binary); f)
					{
						f << "P6\n" << TS << " " << TS << "\n255\n";
						for (int i = 0; i < TS * TS; ++i)
						{
							// Composite the coverage over grey — the glyphs are white on
							// transparent, which a plain RGB dump would render invisible.
							const float a = fp[(size_t)i * 4 + 3] / 255.0f;
							const uint8_t v = (uint8_t)(255 * a + 60 * (1.0f - a));
							for (int c = 0; c < 3; ++c) f.write(reinterpret_cast<const char*>(&v), 1);
						}
					}
					HE_LOG_INFO(Editor, "%s",
						"EditorApplication: thumbnail witness wrote font.ppm");
				}
				AssetThumbnailCache::setContext(nullptr, nullptr, "");
				std::error_code frc;
				std::filesystem::remove(
					std::filesystem::path(contentManager().contentRoot()) / fo.path, frc);
			}
		}
		// The engine's font shelf (Engine/Fonts): one tile per face, side by side
		// in fonts.ppm, in the directory's sorted order.
		{
			std::vector<std::string> shelf;
			std::error_code sec;
			for (const auto& it : std::filesystem::directory_iterator(
			         std::filesystem::path(contentManager().engineContentRoot()) / "Fonts", sec))
				if (it.path().extension() == ".hasset") shelf.push_back("Engine/Fonts/" + it.path().filename().string());
			std::sort(shelf.begin(), shelf.end());
			AssetThumbnailCache::setContext(r, &contentManager(), dir.string());
			const int TS = (int)AssetThumbnailCache::thumbnailSize();
			std::vector<uint8_t> sheet(shelf.size() * (size_t)TS * TS, 60);
			for (size_t n = 0; n < shelf.size(); ++n)
			{
				std::vector<uint8_t> fp;
				if (!AssetThumbnailCache::fontThumbnail(contentManager().loadAsset(shelf[n]), fp))
				{
					HE_LOG_WARN(Editor, "%s", ("EditorApplication: thumbnail witness: no tile for " + shelf[n]).c_str());
					continue;
				}
				for (int y = 0; y < TS; ++y)
					for (int x = 0; x < TS; ++x)
					{
						const float a = fp[((size_t)y * TS + x) * 4 + 3] / 255.0f;
						sheet[(size_t)y * shelf.size() * TS + n * TS + x] = (uint8_t)(255 * a + 60 * (1.0f - a));
					}
			}
			if (std::ofstream f((dir / "fonts.ppm").string(), std::ios::binary); f && !shelf.empty())
			{
				f << "P5\n" << shelf.size() * TS << " " << TS << "\n255\n";
				f.write(reinterpret_cast<const char*>(sheet.data()), (std::streamsize)sheet.size());
			}
			AssetThumbnailCache::setContext(nullptr, nullptr, "");
		}
		// A material with NO node graph exercises the OTHER material branch — the
		// built-in-PBR fallback, which the interactive preview never reaches (it
		// returns "no preview" there) and which is therefore only visible here.
		{
			MaterialAsset flat;
			flat.type = HE::AssetType::Material;
			flat.name = "__thumbWitnessFlat";
			flat.baseColor[0] = 0.85f; flat.baseColor[1] = 0.35f; flat.baseColor[2] = 0.15f;
			flat.metallic = 0.1f; flat.roughness = 0.35f;
			dumpThumb("material_pbr", ThumbnailKind::Material,
			          contentManager().registerMaterial(std::move(flat)));
		}
		// And a material FUNCTION, which is drawn through the scratch material the
		// thumbnail cache wraps it in. Unit tests cover the wrapping; only a real
		// render shows whether the generated shader actually produces a picture.
		{
			MaterialFunctionAsset fn;
			fn.type = HE::AssetType::MaterialFunction;
			fn.name = "__thumbWitnessFn";
			fn.path = "__thumbWitnessFn.hasset";
			fn.nodeGraphJson = HE::materialGraphToJson(HE::MaterialGraph::makeDefaultFunction());
			if (contentManager().saveAsset(fn))
			{
				AssetThumbnailCache::setContext(r, &contentManager(), dir.string());
				dumpThumb("material_function", ThumbnailKind::Material,
				          AssetThumbnailCache::materialFunctionScratch(fn.path));
				AssetThumbnailCache::setContext(nullptr, nullptr, "");
				std::error_code rc;
				std::filesystem::remove(
					std::filesystem::path(contentManager().contentRoot()) / fn.path, rc);
			}
			else
				HE_LOG_WARN(Editor, "%s",
					"EditorApplication: thumbnail witness could not write the function asset");
		}
	}

	// DIAGNOSTIC (HE_DUMP_GIROTATE): sweep the camera through an orbit before the
	// final static settle below, to directly exercise GI's temporal reprojection
	// under camera rotation (disocclusion). The plain 3x static-render capture
	// this harness otherwise does can NEVER trigger this — every he_shot.py call
	// is a fresh process (no accumulated history) and the camera never moves
	// within a single dump. "<deg>" (one value) sweeps start==end, i.e. a STATIC
	// control at that angle for every frame; "<start>,<end>" sweeps between them
	// — comparing the two final captures isolates whether an in-flight rotation
	// (not just the final angle) changes the result.
	if (const char* rot = std::getenv("HE_DUMP_GIROTATE"); rot && *rot && m_editorWorld)
	{
		float startDeg = 0.0f, endDeg = 0.0f;
		if (std::sscanf(rot, "%f,%f", &startDeg, &endDeg) != 2)
		{ endDeg = static_cast<float>(std::atof(rot)); startDeg = endDeg; }
		const int steps = 12;
		const glm::vec3 pivot(0.0f, 1.0f, 0.0f);
		const float dist = 14.0f;
		const float pitchRad = glm::radians(-20.0f);
		const float cp = std::cos(pitchRad), sp = std::sin(pitchRad);
		for (int i = 0; i <= steps; ++i)
		{
			const float t      = static_cast<float>(i) / static_cast<float>(steps);
			const float yawRad = glm::radians(startDeg + (endDeg - startDeg) * t);
			const glm::vec3 camPos = pivot + glm::vec3(std::sin(yawRad) * cp, sp, std::cos(yawRad) * cp) * dist;
			m_editorCamera.setOrientation(camPos, glm::normalize(pivot - camPos));
			r->SetEditorCamera(m_editorCamera.makeOverride());
			r->Render();
		}
		HE_LOG_INFO(Editor, "%s",
			("EditorApplication: GI rotate diagnostic swept yaw " + std::to_string(startDeg)
			 + "° -> " + std::to_string(endDeg) + "°").c_str());
	}

	// HE_DUMP_UITEST: put a sheet of "Schicht 0" samples on screen, so the UI
	// style vocabulary can be LOOKED AT headless instead of only asserted about.
	// Everything here goes through the ordinary path — a widget asset, the
	// widget manager, the extractor, the backend's UI shader — so what the
	// capture shows is what an application would get, not a demo drawn beside it.
	// HE_DUMP_UITEST=materials: twelve tiles, each a widget MATERIAL — plain
	// math, logic, a checker, a texture read with tiling, parameters, the
	// element inputs, and the shipped UI effects (State Tint, Inner Border,
	// Edge Fade, Soft Rounded Mask, Scanlines, Frosted Glass over stripes).
	// The same sheet on Metal, GL and Software is the proof that the CPU
	// interpreter (MatCpuProgram) draws what the GPU draws. Nothing here reads
	// Time: two captures could not agree on the clock.
	// HE_DUMP_UITEST=world: World Widgets as objects of the scene (Thema 342
	// step 23), for PITCH=0 CAMX=0 CAMY=2.6 CAMZ=0. A health bar over a cube
	// 5 m away with a second cube standing in front of its right half, which
	// has to cover it; the same bar over a cube 10 m away, half the size; and a
	// dialogue box that does not face the camera but keeps its entity's turn.
	if (const char* ui = std::getenv("HE_DUMP_UITEST"); ui && std::string_view(ui) == "world" && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		auto cube = [&](const char* name, const glm::vec3& at, float turnY)
		{
			const auto e = m_editorWorld->createEntity(name);
			TransformComponent tc;
			tc.position = at;
			tc.rotation = { 0.0f, turnY, 0.0f };
			reg.emplace_or_replace<TransformComponent>(e, tc);
			reg.emplace<MeshComponent>(e, MeshComponent{ HE::kDefaultCubeMeshId });
			return e;
		};
		for (const glm::vec3 at : { glm::vec3(-0.8f, 2.0f, -5.0f), glm::vec3(-4.5f, 2.0f, -10.0f) })
		{
			WorldWidgetComponent ww;
			ww.widgetAsset = "Engine/Widgets/Game/HealthBar.hasset";
			ww.offset = { 0.0f, 0.7f, 0.0f };   // a little over the cube's top face
			ww.pixelsPerMetre = 128.0f;
			reg.emplace<WorldWidgetComponent>(cube("PlateCube", at, 0.0f), ww);
		}
		cube("Blocker", { -0.1f, 3.1f, -3.8f }, 0.0f);
		{
			WorldWidgetComponent sign;
			sign.widgetAsset    = "Engine/Widgets/Game/DialogueBox.hasset";
			sign.offset         = { 0.0f, 0.6f, 0.0f };
			sign.pixelsPerMetre = 300.0f;
			sign.faceCamera     = false;
			reg.emplace<WorldWidgetComponent>(cube("SignCube", { 2.2f, 1.6f, -4.5f }, -40.0f), sign);
		}
		// HE_DUMP_WORLDLIT=1: every plate lit (WorldWidgetComponent::lit), to see
		// the scene's light, a shadow and the reflections on them.
		if (const char* lit = std::getenv("HE_DUMP_WORLDLIT"); lit && *lit == '1')
			for (auto [e, c] : reg.view<WorldWidgetComponent>().each()) c.lit = true;
		// The editor is not playing, so nothing else makes the instances or draws their
		// plates.
		s_worldPlateWitness = true;
		HE::syncWorldWidgets(*m_editorWorld, contentManager());
		HE::updateWorldWidgetPlates(*m_editorWorld, contentManager(), renderer());
	}
	// HE_DUMP_UITEST=pause | settings: the shipped game block of that name, as
	// a game would show it. =blocks: a page embedding HealthBar, DialogueBox
	// and InventoryGrid (Thema 342 step 24).
	else if (const char* ui = std::getenv("HE_DUMP_UITEST");
	         ui && (std::string_view(ui) == "pause" || std::string_view(ui) == "settings") && m_editorWorld)
	{
		const char* path = std::string_view(ui) == "pause" ? "Engine/Widgets/Game/PauseMenu.hasset"
		                                                    : "Engine/Widgets/Game/SettingsPage.hasset";
		// HE_DUMP_UITHEME=Light | Dark: the mode the blocks' roles resolve in.
		if (const char* mode = std::getenv("HE_DUMP_UITHEME"))
			m_editorWorld->widgets().setThemePreference(HE::uiThemePreferenceFromName(mode));
		if (const int inst = m_editorWorld->widgets().createWidget(contentManager(), path))
			m_editorWorld->widgets().showWidget(inst);
	}
	// HE_DUMP_UITEST=look with HE_DUMP_UILOOK=<name>: one of the example looks
	// (Engine/Widgets/Examples), as a game would show it.
	else if (const char* ui = std::getenv("HE_DUMP_UITEST"); ui && std::string_view(ui) == "look" && m_editorWorld)
	{
		const char* look = std::getenv("HE_DUMP_UILOOK");
		const std::string path = std::string("Engine/Widgets/Examples/") + (look && *look ? look : "Modern") + ".hasset";
		if (const int inst = m_editorWorld->widgets().createWidget(contentManager(), path.c_str()))
			m_editorWorld->widgets().showWidget(inst);
	}
	else if (const char* ui = std::getenv("HE_DUMP_UITEST"); ui && std::string_view(ui) == "blocks" && m_editorWorld)
	{
		HE::UIWidgetTree t;
		t.canvasWidth = 1280.0f; t.canvasHeight = 720.0f;
		t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
		auto embed = [&](const char* asset, float x, float y, float w, float h)
		{
			HE::UIElement& e = *t.find(t.add(HE::UIWidgetType::WidgetRef));
			HE::uiSetAnchorPreset(e, 0);
			e.pivotX = e.pivotY = 0.0f;
			e.posX = x; e.posY = y; e.sizeX = w; e.sizeY = h;
			e.setProp("Widget", HE::UIPropValue::ofString(asset));
		};
		embed("Engine/Widgets/Game/HealthBar.hasset",     60.0f,  60.0f, 220.0f,  26.0f);
		embed("Engine/Widgets/Game/DialogueBox.hasset",   60.0f, 470.0f, 720.0f, 190.0f);
		embed("Engine/Widgets/Game/InventoryGrid.hasset", 810.0f, 60.0f, 412.0f, 388.0f);
		UIWidgetAsset wa;
		wa.type = HE::AssetType::Widget;
		wa.name = "__uiBlocksWitness";
		wa.path = "__uiBlocksWitness.hasset";
		wa.treeJson = HE::uiWidgetTreeToJson(t);
		if (contentManager().registerWidget(std::move(wa)) != HE::UUID{})
			if (const int inst = m_editorWorld->widgets().createWidget(contentManager(), "__uiBlocksWitness.hasset"))
				m_editorWorld->widgets().showWidget(inst);
	}
	else if (const char* ui = std::getenv("HE_DUMP_UITEST"); ui && std::string_view(ui) == "materials" && m_editorWorld)
	{
		using MT = HE::MatNodeType;
		HE::UIWidgetTree t;
		t.canvasWidth = 1280.0f; t.canvasHeight = 720.0f;
		t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
		auto panel = [&](float x, float y, float w, float h, glm::vec4 c) -> HE::UIElement&
		{
			HE::UIElement& e = *t.find(t.add(HE::UIWidgetType::Panel));
			HE::uiSetAnchorPreset(e, 0);
			e.pivotX = e.pivotY = 0.0f;
			e.posX = x; e.posY = y; e.sizeX = w; e.sizeY = h;
			e.setProp("Color", HE::UIPropValue::ofColor(c));
			return e;
		};
		// An opaque page, so a backdrop reads the UI and not the sky behind it.
		panel(0, 0, 1280, 720, { 0.12f, 0.13f, 0.16f, 1.0f });
		for (float x = 350.0f; x < 610.0f; x += 8.0f)   // stripes under the frosted tile
			panel(x, 410.0f, 4.0f, 130.0f, { 1.0f, 1.0f, 1.0f, 1.0f });

		// An asymmetric 8x4 picture, sRGB like an imported colour texture.
		{
			TextureAsset ta;
			ta.name = "__matWitnessTex"; ta.path = "__matWitnessTex.hasset";
			ta.width = 8; ta.height = 4; ta.channels = 4; ta.srgb = true;
			ta.data.resize(8 * 4 * 4);
			for (uint32_t y = 0; y < 4; ++y)
				for (uint32_t x = 0; x < 8; ++x)
				{
					uint8_t* p = &ta.data[(y * 8 + x) * 4];
					p[0] = static_cast<uint8_t>(30 + 28 * x);
					p[1] = static_cast<uint8_t>(40 + 60 * y);
					p[2] = (x + y) % 3 == 0 ? 220 : 40;
					p[3] = 255;
				}
			contentManager().registerTexture(std::move(ta));
		}

		int idx = 0;
		auto materialTile = [&](HE::MaterialGraph g, int blend)
		{
			for (auto& n : g.nodes)
				if (n.type == MT::Output) { n.p[1] = static_cast<float>(blend); n.p[3] = 1.0f; }
			MaterialAsset ma;
			ma.name = "__matWitness" + std::to_string(idx);
			ma.path = ma.name + ".hasset";
			ma.nodeGraphJson = HE::materialGraphToJson(g);
			const std::string path = ma.path;
			const HE::UUID mid = contentManager().registerMaterial(std::move(ma));
			contentManager().regenerateMaterialFromGraph(mid);
			const int col = idx % 4, row = idx / 4;
			HE::UIElement& e = panel(60.0f + col * 300.0f, 80.0f + row * 170.0f, 240.0f, 110.0f,
			                         { 1.0f, 1.0f, 1.0f, 1.0f });
			e.material = path;
			++idx;
		};
		auto graph = [](int& out) { HE::MaterialGraph g; out = g.addNode(MT::Output); return g; };
		auto fnCall = [](HE::MaterialGraph& g, const char* name)
		{
			const int c = g.addNode(MT::FunctionCall);
			g.findNode(c)->s = std::string("Engine/MaterialFunctions/") + name + ".hasset";
			return c;
		};
		auto constant = [](HE::MaterialGraph& g, MT type, float a, float b = 0, float c = 0)
		{
			const int n = g.addNode(type);
			g.findNode(n)->p[0] = a; g.findNode(n)->p[1] = b; g.findNode(n)->p[2] = c;
			return n;
		};
		const int kBase = HE::kMatOutputBaseColorPin, kOpacity = HE::kMatOutputOpacityPin;
		{   // 0: the element UV as colour
			int o; HE::MaterialGraph g = graph(o);
			g.connect(g.addNode(MT::ElementUV), 0, o, kBase);
			materialTile(g, 0);
		}
		{   // 1: a checker between two colours
			int o; HE::MaterialGraph g = graph(o);
			const int a = constant(g, MT::ConstColor, 0.9f, 0.4f, 0.1f), b = constant(g, MT::ConstColor, 0.1f, 0.3f, 0.8f);
			const int ch = g.addNode(MT::Checker), s = constant(g, MT::ConstFloat, 6.0f), l = g.addNode(MT::Lerp);
			g.connect(s, 0, ch, 1); g.connect(a, 0, l, 0); g.connect(b, 0, l, 1); g.connect(ch, 0, l, 2);
			g.connect(l, 0, o, kBase);
			materialTile(g, 0);
		}
		{   // 2: If (u > 0.5) times a smoothstep over v
			int o; HE::MaterialGraph g = graph(o);
			const int uv = g.addNode(MT::ElementUV), sp = g.addNode(MT::SplitRGBA);
			g.connect(uv, 0, sp, 0);
			const int gt = g.addNode(MT::Greater), half = constant(g, MT::ConstFloat, 0.5f);
			g.connect(sp, 0, gt, 0); g.connect(half, 0, gt, 1);
			const int iff = g.addNode(MT::If);
			g.connect(gt, 0, iff, 0);
			g.connect(constant(g, MT::ConstColor, 0.2f, 0.9f, 0.4f), 0, iff, 1);
			g.connect(constant(g, MT::ConstColor, 0.9f, 0.2f, 0.5f), 0, iff, 2);
			const int ss = g.addNode(MT::Smoothstep);
			g.connect(constant(g, MT::ConstFloat, 0.2f), 0, ss, 0);
			g.connect(constant(g, MT::ConstFloat, 0.8f), 0, ss, 1);
			g.connect(sp, 1, ss, 2);
			const int m = g.addNode(MT::Multiply);
			g.connect(iff, 0, m, 0); g.connect(ss, 0, m, 1);
			g.connect(m, 0, o, kBase);
			materialTile(g, 0);
		}
		{   // 3: a texture read, tiled twice across
			int o; HE::MaterialGraph g = graph(o);
			const int uv = constant(g, MT::UV, 2.0f, 1.0f);
			const int tx = g.addNode(MT::TextureSample);
			g.findNode(tx)->s = "__matWitnessTex.hasset";
			g.connect(uv, 0, tx, 0);
			g.connect(tx, 0, o, kBase);
			materialTile(g, 0);
		}
		{   // 4: State Tint on a colour
			int o; HE::MaterialGraph g = graph(o);
			const int c = fnCall(g, "StateTint");
			g.connect(constant(g, MT::ConstColor, 0.3f, 0.5f, 0.9f), 0, c, 0);
			g.connect(c, 0, o, kBase);
			materialTile(g, 0);
		}
		for (const char* maskFn : { "InnerBorder", "EdgeFade", "SoftRoundedMask" })
		{   // 5-7: a colour, its opacity from the effect's mask
			int o; HE::MaterialGraph g = graph(o);
			g.connect(constant(g, MT::ConstColor, 0.95f, 0.75f, 0.3f), 0, o, kBase);
			g.connect(fnCall(g, maskFn), 0, o, kOpacity);
			materialTile(g, 2);
		}
		{   // 8: Scanlines as a multiplier
			int o; HE::MaterialGraph g = graph(o);
			const int m = g.addNode(MT::Multiply);
			g.connect(constant(g, MT::ConstColor, 0.4f, 0.9f, 0.6f), 0, m, 0);
			g.connect(fnCall(g, "Scanlines"), 0, m, 1);
			g.connect(m, 0, o, kBase);
			materialTile(g, 0);
		}
		{   // 9: Frosted Glass over the stripes
			int o; HE::MaterialGraph g = graph(o);
			g.connect(fnCall(g, "FrostedGlass"), 0, o, kBase);
			materialTile(g, 0);
		}
		{   // 10: the element's own shapes: Rounded Rect mask, border distance
			int o; HE::MaterialGraph g = graph(o);
			const int rr = g.addNode(MT::RoundedRectSDF), bd = g.addNode(MT::BorderDistance);
			const int k = constant(g, MT::ConstFloat, 0.05f), mul = g.addNode(MT::Multiply);
			g.connect(bd, 0, mul, 0); g.connect(k, 0, mul, 1);
			const int sat = g.addNode(MT::Saturate);
			g.connect(mul, 0, sat, 0);
			const int c3 = g.addNode(MT::Combine3), sp = g.addNode(MT::SplitRGBA);
			g.connect(sat, 0, sp, 0);
			g.connect(rr, 1, c3, 0); g.connect(sp, 0, c3, 1);
			g.connect(c3, 0, o, kBase);
			materialTile(g, 0);
		}
		{   // 11: a colour parameter times the element UV
			int o; HE::MaterialGraph g = graph(o);
			const int p = constant(g, MT::ParamColor, 0.2f, 0.7f, 0.9f);
			g.findNode(p)->s = "Tint";
			const int m = g.addNode(MT::Multiply);
			g.connect(p, 0, m, 0); g.connect(g.addNode(MT::ElementUV), 0, m, 1);
			g.connect(m, 0, o, kBase);
			materialTile(g, 0);
		}
		// Row 3: tile 11's material twice more, each element with its own Tint
		// (UIElement::materialParams) — red, green; the tile above keeps the material's.
		for (int k = 0; k < 2; ++k)
		{
			HE::UIElement& e = panel(60.0f + k * 300.0f, 590.0f, 240.0f, 110.0f, { 1.0f, 1.0f, 1.0f, 1.0f });
			e.material = "__matWitness11.hasset";
			e.materialParams = { { "Tint", { k == 0 ? 1.0f : 0.1f, k == 0 ? 0.1f : 1.0f, 0.1f, 1.0f } } };
		}

		UIWidgetAsset wa;
		wa.type = HE::AssetType::Widget;
		wa.name = "__uiMaterialWitness";
		wa.path = "__uiMaterialWitness.hasset";
		wa.treeJson = HE::uiWidgetTreeToJson(t);
		if (contentManager().registerWidget(std::move(wa)) != HE::UUID{})
			if (const int inst = m_editorWorld->widgets().createWidget(contentManager(), "__uiMaterialWitness.hasset"))
				m_editorWorld->widgets().showWidget(inst);
	}
	// HE_DUMP_UITEST=effects: Thema 342 on a real backend. Row 0: a material on
	// a ProgressBar's fill, a Slider's fill and a CheckBox's box, and the shipped
	// UI_Glow. Row 1: UI_Sheen, UI_Pulse, UI_Dissolve, and a button the pointer
	// rests on (Hovered: scale, tint, glow). Row 2: three DISABLED panels, each
	// with one kind of state effect (quad: tint+offset+scale; generated
	// material: desaturate; generated material: glow).
	// HE_DUMP_UITEST=effects-off is the same sheet with no material and no
	// effect set: the negative control every tile has to differ from.
	else if (const char* ui = std::getenv("HE_DUMP_UITEST");
	         ui && (std::string_view(ui) == "effects" || std::string_view(ui) == "effects-off") && m_editorWorld)
	{
		const bool on = std::string_view(ui) == "effects";
		using MT = HE::MatNodeType;
		using FX = HE::UIEffectState;
		HE::UIWidgetTree t;
		t.canvasWidth = 1280.0f; t.canvasHeight = 720.0f;
		t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
		int idx = 0;
		auto tile = [&](HE::UIWidgetType type, float w, float h) -> HE::UIElement&
		{
			HE::UIElement& e = *t.find(t.add(type));
			HE::uiSetAnchorPreset(e, 0);
			e.pivotX = e.pivotY = 0.0f;
			e.posX = 60.0f + static_cast<float>(idx % 4) * 300.0f;
			e.posY = 80.0f + static_cast<float>(idx / 4) * 170.0f;
			e.sizeX = w; e.sizeY = h;
			++idx;
			return e;
		};
		{   // the page
			HE::UIElement& bg = *t.find(t.add(HE::UIWidgetType::Panel));
			HE::uiSetAnchorPreset(bg, 0);
			bg.pivotX = bg.pivotY = 0.0f; bg.sizeX = 1280.0f; bg.sizeY = 720.0f;
			bg.setProp("Color", HE::UIPropValue::ofColor({ 0.12f, 0.13f, 0.16f, 1.0f }));
		}
		std::string checker;
		if (on)
		{   // orange/blue checker, UI domain
			HE::MaterialGraph g;
			const int o = g.addNode(MT::Output);
			g.findNode(o)->p[3] = 1.0f;
			const int a = g.addNode(MT::ConstColor), b = g.addNode(MT::ConstColor);
			g.findNode(a)->p[0] = 0.9f; g.findNode(a)->p[1] = 0.4f; g.findNode(a)->p[2] = 0.1f;
			g.findNode(b)->p[0] = 0.1f; g.findNode(b)->p[1] = 0.3f; g.findNode(b)->p[2] = 0.8f;
			const int ch = g.addNode(MT::Checker), s = g.addNode(MT::ConstFloat), l = g.addNode(MT::Lerp);
			g.findNode(s)->p[0] = 6.0f;
			g.connect(s, 0, ch, 1); g.connect(a, 0, l, 0); g.connect(b, 0, l, 1); g.connect(ch, 0, l, 2);
			g.connect(l, 0, o, HE::kMatOutputBaseColorPin);
			MaterialAsset ma;
			ma.name = "__fxWitnessChecker"; ma.path = checker = "__fxWitnessChecker.hasset";
			ma.nodeGraphJson = HE::materialGraphToJson(g);
			contentManager().regenerateMaterialFromGraph(contentManager().registerMaterial(std::move(ma)));
		}
		const glm::vec4 blue{ 0.25f, 0.45f, 0.85f, 1.0f };
		{ auto& e = tile(HE::UIWidgetType::ProgressBar, 240, 40); e.setProp("Value", HE::UIPropValue::ofFloat(0.7f)); e.material = checker; }
		{ auto& e = tile(HE::UIWidgetType::Slider, 240, 40);      e.setProp("Value", HE::UIPropValue::ofFloat(0.6f)); e.material = checker; }
		{ auto& e = tile(HE::UIWidgetType::CheckBox, 60, 60);     e.setProp("Checked", HE::UIPropValue::ofBool(true)); e.material = checker; }
		for (HE::UIEffectMaterial m : { HE::UIEffectMaterial::Glow, HE::UIEffectMaterial::Sheen,
		                                HE::UIEffectMaterial::Pulse, HE::UIEffectMaterial::Dissolve })
		{
			auto& e = tile(HE::UIWidgetType::Panel, 240, 110);
			e.setProp("Color", HE::UIPropValue::ofColor(blue));
			if (on) e.material = HE::uiEffectMaterialPath(m);
		}
		{   // tile 7: under the pointer
			auto& e = tile(HE::UIWidgetType::Button, 240, 110);
			if (on)
			{
				auto& fx = e.stateEffects[static_cast<int>(FX::Hovered)];
				fx.scale = 1.15f; fx.tint = { 1.0f, 0.2f, 0.2f, 0.6f }; fx.glow = { 1.0f, 1.0f, 0.3f, 1.0f };
			}
		}
		for (int k = 0; k < 3; ++k)
		{   // tiles 8-10: disabled
			auto& e = tile(HE::UIWidgetType::Panel, 240, 110);
			e.setProp("Color", HE::UIPropValue::ofColor(blue));
			e.enabled = false;
			if (!on) continue;
			auto& fx = e.stateEffects[static_cast<int>(FX::Disabled)];
			if (k == 0) { fx.tint = { 0.1f, 0.9f, 0.2f, 0.8f }; fx.offsetY = 30.0f; fx.scale = 0.7f; }
			if (k == 1) { fx.desaturate = 1.0f; fx.sheen = 0.8f; }
			if (k == 2) fx.glow = { 1.0f, 0.3f, 0.9f, 1.0f };
		}
		{   // tile 11: a rounded, bordered, half-transparent panel must keep its
			// shape under the generated material (disabled: desaturate)
			auto& e = tile(HE::UIWidgetType::Panel, 240, 110);
			e.setProp("Color", HE::UIPropValue::ofColor({ 0.9f, 0.5f, 0.1f, 0.5f }));
			e.cornerRadius = glm::vec4(24.0f);
			e.borderWidth = 4.0f; e.borderColor = { 1.0f, 1.0f, 1.0f, 1.0f };
			e.enabled = false;
			if (on)
			{
				e.stateEffects[static_cast<int>(FX::Disabled)].desaturate = 0.5f;
				e.stateEffects[static_cast<int>(FX::Disabled)].glow = { 0.2f, 1.0f, 1.0f, 1.0f };
			}
		}
		{   // tile 12: a textured, gradient-less image keeps its picture under a glow
			TextureAsset ta;
			ta.name = "__fxWitnessTex"; ta.path = "__fxWitnessTex.hasset";
			ta.width = 8; ta.height = 4; ta.channels = 4; ta.srgb = true;
			ta.data.resize(8 * 4 * 4);
			for (uint32_t y = 0; y < 4; ++y)
				for (uint32_t x = 0; x < 8; ++x)
				{
					uint8_t* p = &ta.data[(y * 8 + x) * 4];
					p[0] = static_cast<uint8_t>(30 + 28 * x); p[1] = static_cast<uint8_t>(40 + 60 * y);
					p[2] = (x + y) % 3 == 0 ? 220 : 40; p[3] = 255;
				}
			contentManager().registerTexture(std::move(ta));
			auto& e = tile(HE::UIWidgetType::Image, 240, 110);
			e.texture = "__fxWitnessTex.hasset";
			e.enabled = false;
			if (on) e.stateEffects[static_cast<int>(FX::Disabled)].glow = { 1.0f, 1.0f, 1.0f, 1.0f };
		}
		// tiles 13-15: the radial fill (off = the same bars filled linearly).
		// A translucent third on a circle, 70% from the right on a rounded
		// square, and a 50% bar that is as wide as a bar.
		const auto radial = [&](float w, float h, float value, float start, float radius, float fillA)
		{
			auto& e = tile(HE::UIWidgetType::ProgressBar, w, h);
			e.setProp("Value", HE::UIPropValue::ofFloat(value));
			e.setProp("Fill Color", HE::UIPropValue::ofColor({ 0.2f, 0.9f, 0.5f, fillA }));
			e.cornerRadius = glm::vec4(radius);
			if (on)
			{
				e.setProp("Radial", HE::UIPropValue::ofBool(true));
				e.setProp("Start Angle", HE::UIPropValue::ofFloat(start));
			}
		};
		radial(110, 110, 0.33f, 0.0f, 55.0f, 0.5f);
		radial(110, 110, 0.70f, 90.0f, 16.0f, 1.0f);
		radial(240, 60, 0.50f, 0.0f, 8.0f, 1.0f);
		// tile 16: an input glyph. No players here, so it shows the action's name.
		// Beside the checkbox: a fifth row would be below the sheet.
		{
			auto& e = tile(HE::UIWidgetType::InputGlyph, 60, 40);
			e.setProp("Input Action", HE::UIPropValue::ofString("Input/Jump.hasset"));
			e.posX = 800.0f; e.posY = 95.0f;
		}

		UIWidgetAsset wa;
		wa.type = HE::AssetType::Widget;
		wa.name = "__uiEffectWitness";
		wa.path = "__uiEffectWitness.hasset";
		wa.treeJson = HE::uiWidgetTreeToJson(t);
		if (contentManager().registerWidget(std::move(wa)) != HE::UUID{})
			if (const int inst = m_editorWorld->widgets().createWidget(contentManager(), "__uiEffectWitness.hasset"))
			{
				auto& wm = m_editorWorld->widgets();
				wm.showWidget(inst);
				// Rest the pointer on tile 7 and let every blend arrive.
				wm.processPointer(1280.0f, 720.0f, 60.0f + 3 * 300.0f + 120.0f, 80.0f + 170.0f + 55.0f, false, true);
				wm.tick(5.0f);
			}
	}
	// HE_DUMP_UITEST=effects2: the ready-made materials after the first four
	// (UI_Glass … UI_InnerShadow), one rounded panel each, in enum order, over
	// three bright bars so the glass has something behind it to blur.
	// HE_DUMP_UITEST=effects2-off: the same panels with no material.
	else if (const char* ui = std::getenv("HE_DUMP_UITEST");
	         ui && (std::string_view(ui) == "effects2" || std::string_view(ui) == "effects2-off") && m_editorWorld)
	{
		const bool on = std::string_view(ui) == "effects2";
		HE::UIWidgetTree t;
		t.canvasWidth = 1280.0f; t.canvasHeight = 720.0f;
		t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
		const auto panel = [&](float x, float y, float w, float h, glm::vec4 color) -> HE::UIElement&
		{
			HE::UIElement& e = *t.find(t.add(HE::UIWidgetType::Panel));
			HE::uiSetAnchorPreset(e, 0);
			e.pivotX = e.pivotY = 0.0f;
			e.posX = x; e.posY = y; e.sizeX = w; e.sizeY = h;
			e.setProp("Color", HE::UIPropValue::ofColor(color));
			return e;
		};
		panel(0.0f, 0.0f, 1280.0f, 720.0f, { 0.12f, 0.13f, 0.16f, 1.0f });
		panel(0.0f, 110.0f, 1280.0f, 30.0f, { 0.95f, 0.3f, 0.1f, 1.0f });
		panel(0.0f, 150.0f, 1280.0f, 30.0f, { 0.1f, 0.85f, 0.4f, 1.0f });
		panel(0.0f, 190.0f, 1280.0f, 30.0f, { 0.95f, 0.85f, 0.1f, 1.0f });
		int idx = 0;
		for (int m = static_cast<int>(HE::UIEffectMaterial::Glass); m < static_cast<int>(HE::UIEffectMaterial::COUNT); ++m, ++idx)
		{
			HE::UIElement& e = panel(60.0f + static_cast<float>(idx % 4) * 300.0f,
			                         80.0f + static_cast<float>(idx / 4) * 230.0f, 240.0f, 170.0f,
			                         { 0.25f, 0.45f, 0.85f, 1.0f });
			e.cornerRadius = glm::vec4(24.0f);
			if (on) e.material = HE::uiEffectMaterialPath(static_cast<HE::UIEffectMaterial>(m));
		}
		// Third row: a material where it does NOT cover the element. On a bar it
		// is the fill quad that carries it, on a slider's part the handle — the
		// cut to the outline has to follow that quad, not the element's rect.
		const auto control = [&](HE::UIWidgetType type, float x, float w, float h) -> HE::UIElement&
		{
			HE::UIElement& e = *t.find(t.add(type));
			HE::uiSetAnchorPreset(e, 0);
			e.pivotX = e.pivotY = 0.0f;
			e.posX = x; e.posY = 560.0f; e.sizeX = w; e.sizeY = h;
			e.setProp("Value", HE::UIPropValue::ofFloat(0.6f));
			return e;
		};
		{
			HE::UIElement& bar = control(HE::UIWidgetType::ProgressBar, 60.0f, 240.0f, 40.0f);
			bar.cornerRadius = glm::vec4(20.0f);
			if (on) bar.material = HE::uiEffectMaterialPath(HE::UIEffectMaterial::Stripes);
			HE::UIElement& slider = control(HE::UIWidgetType::Slider, 360.0f, 240.0f, 40.0f);
			if (on)
			{
				slider.material = HE::uiEffectMaterialPath(HE::UIEffectMaterial::Stripes);
				slider.partMaterials.push_back({ "Handle", HE::uiEffectMaterialPath(HE::UIEffectMaterial::Ripple), {} });
			}
		}
		UIWidgetAsset wa;
		wa.type = HE::AssetType::Widget;
		wa.name = "__uiEffect2Witness";
		wa.path = "__uiEffect2Witness.hasset";
		wa.treeJson = HE::uiWidgetTreeToJson(t);
		if (contentManager().registerWidget(std::move(wa)) != HE::UUID{})
			if (const int inst = m_editorWorld->widgets().createWidget(contentManager(), "__uiEffect2Witness.hasset"))
				m_editorWorld->widgets().showWidget(inst);
	}
	// HE_DUMP_UITEST=text: one line of text at 9, 10, 12, 14, 18 and 24 px, light
	// on dark and dark on light — what small text looks like on each backend,
	// for comparing the software rasterizer's glyphs with the GPU's.
	else if (const char* ui = std::getenv("HE_DUMP_UITEST"); ui && std::string_view(ui) == "text" && m_editorWorld)
	{
		HE::UIWidgetTree t;
		t.canvasWidth = 1280.0f; t.canvasHeight = 720.0f;
		t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
		auto add = [&](HE::UIWidgetType type, float x, float y, float w, float h) -> HE::UIElement&
		{
			HE::UIElement& e = *t.find(t.add(type));
			HE::uiSetAnchorPreset(e, 0);
			e.pivotX = e.pivotY = 0.0f;
			e.posX = x; e.posY = y; e.sizeX = w; e.sizeY = h;
			return e;
		};
		add(HE::UIWidgetType::Panel, 0, 0, 1280, 720)
			.setProp("Color", HE::UIPropValue::ofColor({ 0.10f, 0.11f, 0.13f, 1.0f }));
		add(HE::UIWidgetType::Panel, 640, 0, 640, 720)
			.setProp("Color", HE::UIPropValue::ofColor({ 0.95f, 0.95f, 0.93f, 1.0f }));
		float y = 40.0f;
		for (const float size : { 9.0f, 10.0f, 12.0f, 14.0f, 18.0f, 24.0f })
		{
			for (int side = 0; side < 2; ++side)
			{
				HE::UIElement& e = add(HE::UIWidgetType::Text, 40.0f + side * 640.0f, y, 580.0f, size * 2.0f);
				e.setProp("Text", HE::UIPropValue::ofString("Settings: Volume 75% - Quick brown fox 0123"));
				e.setProp("FontSize", HE::UIPropValue::ofFloat(size));
				e.setProp("Color", HE::UIPropValue::ofColor(side ? glm::vec4(0.1f, 0.1f, 0.12f, 1.0f)
				                                                 : glm::vec4(0.92f, 0.92f, 0.95f, 1.0f)));
			}
			y += size * 2.0f + 30.0f;
		}
		UIWidgetAsset wa;
		wa.type = HE::AssetType::Widget;
		wa.name = "__uiTextWitness";
		wa.path = "__uiTextWitness.hasset";
		wa.treeJson = HE::uiWidgetTreeToJson(t);
		if (contentManager().registerWidget(std::move(wa)) != HE::UUID{})
			if (const int inst = m_editorWorld->widgets().createWidget(contentManager(), "__uiTextWitness.hasset"))
				m_editorWorld->widgets().showWidget(inst);
	}
	else if (const char* ui = std::getenv("HE_DUMP_UITEST"); ui && *ui && m_editorWorld)
	{
		HE::UIWidgetTree t;
		t.canvasWidth = 1280.0f; t.canvasHeight = 720.0f;
		t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
		// One tile per feature, laid out by hand: 4 across, each 260x110.
		int col = 0, row = 0;
		auto tile = [&](const std::function<void(HE::UIElement&)>& style)
		{
			const int id = t.add(HE::UIWidgetType::Panel);
			HE::UIElement& e = *t.find(id);
			HE::uiSetAnchorPreset(e, 0);
			e.pivotX = e.pivotY = 0.0f;
			e.posX = 60.0f + static_cast<float>(col) * 300.0f;
			e.posY = 80.0f + static_cast<float>(row) * 170.0f;
			e.sizeX = 240.0f; e.sizeY = 110.0f;
			e.setProp("Color", HE::UIPropValue::ofColor({ 0.26f, 0.30f, 0.38f, 1.0f }));
			style(e);
			if (++col == 4) { col = 0; ++row; }
		};
		tile([](HE::UIElement&){});                                        // plain
		tile([](HE::UIElement& e){ e.cornerRadius = glm::vec4(24.0f); });   // all round
		tile([](HE::UIElement& e){ e.cornerRadius = { 28.0f, 28.0f, 0.0f, 0.0f }; });  // a tab
		tile([](HE::UIElement& e){ e.cornerRadius = { 30.0f, 0.0f, 30.0f, 0.0f }; });  // a leaf
		tile([](HE::UIElement& e){ e.cornerRadius = glm::vec4(16.0f);
		                           e.borderWidth = 4.0f;
		                           e.borderColor = glm::vec4(1.0f, 0.72f, 0.20f, 1.0f); });
		tile([](HE::UIElement& e){ e.cornerRadius = glm::vec4(16.0f); e.gradient = true;
		                           e.gradientColor = glm::vec4(0.90f, 0.35f, 0.25f, 1.0f); });
		tile([](HE::UIElement& e){ e.cornerRadius = glm::vec4(16.0f); e.gradient = true;
		                           e.gradientShape = 1;
		                           e.gradientColor = glm::vec4(0.10f, 0.10f, 0.14f, 1.0f); });
		tile([](HE::UIElement& e){ e.cornerRadius = glm::vec4(16.0f); e.gradient = true;
		                           e.gradientAngle = 90.0f;
		                           e.gradientColor = glm::vec4(0.25f, 0.70f, 0.45f, 1.0f); });
		tile([](HE::UIElement& e){ e.cornerRadius = glm::vec4(16.0f); e.shadow = true;
		                           e.shadowBlur = 18.0f; e.shadowOffsetY = 8.0f; });
		tile([](HE::UIElement& e){ e.cornerRadius = glm::vec4(16.0f); e.innerShadow = true;
		                           e.innerShadowBlur = 14.0f; });
		tile([](HE::UIElement& e){ e.cornerRadius = { 30.0f, 4.0f, 30.0f, 4.0f };
		                           e.shadow = true; e.shadowBlur = 14.0f;
		                           e.shadowOffsetX = 6.0f; e.shadowOffsetY = 6.0f;
		                           e.borderWidth = 2.0f;
		                           e.borderColor = glm::vec4(1.0f, 1.0f, 1.0f, 0.55f); });
		tile([](HE::UIElement& e){ e.cornerRadius = glm::vec4(55.0f);   // capsule (clamped)
		                           e.gradient = true; e.gradientShape = 1;
		                           e.gradientColor = glm::vec4(0.55f, 0.20f, 0.65f, 1.0f);
		                           e.innerShadow = true; e.innerShadowBlur = 20.0f; });

		// HE_DUMP_UITEST=image adds tile 12: an Image element showing a generated
		// picture, red / green on top, blue / yellow below, white tint (Thema 157).
		// Kept off the plain "=1" sheet so the Thema-133 baselines stay as measured.
		// The widget refers to its picture by path and the manager resolves it
		// again on instantiation, so the texture is registered under that path.
		// HE_DUMP_UITEST=pixelated is the same tile from a 4x4 picture with
		// Pixelated on: the colour seams must be hard steps, not 60 px fades.
		const bool pixelatedTile = std::string_view(ui) == "pixelated";
		if (std::string_view(ui) == "image" || pixelatedTile)
		{
			const uint32_t kSz = pixelatedTile ? 4u : 64u;
			TextureAsset ta;
			ta.name = "__uiImageWitness";
			ta.path = "__uiImageWitness.hasset";
			ta.width = ta.height = kSz;
			ta.channels = 4;
			// Flagged sRGB like every imported colour texture: the UI pass must
			// sample the bytes as they are anyway (Thema 107), an sRGB upload
			// would show here as a darker picture.
			ta.srgb = true;
			ta.data.resize(size_t(kSz) * kSz * 4);
			for (uint32_t y = 0; y < kSz; ++y)
				for (uint32_t x = 0; x < kSz; ++x)
				{
					// Rows are stored bottom-up: y >= kSz/2 is the picture's top half.
					static const uint8_t kQuad[4][4] = {
						{ 230,  30,  30, 255 }, { 30, 200,  60, 255 },    // top: red, green
						{  30,  80, 230, 255 }, { 240, 220,  40, 255 } }; // bottom: blue, yellow
					const uint8_t* c = kQuad[(y >= kSz / 2 ? 0 : 2) + (x >= kSz / 2 ? 1 : 0)];
					std::memcpy(&ta.data[(size_t(y) * kSz + x) * 4], c, 4);
				}
			contentManager().registerTexture(std::move(ta));

			const int id = t.add(HE::UIWidgetType::Image);
			HE::UIElement& e = *t.find(id);
			HE::uiSetAnchorPreset(e, 0);
			e.pivotX = e.pivotY = 0.0f;
			e.posX = 60.0f + static_cast<float>(col) * 300.0f;
			e.posY = 80.0f + static_cast<float>(row) * 170.0f;
			e.sizeX = 240.0f; e.sizeY = 110.0f;
			e.texture = "__uiImageWitness.hasset";
			e.setProp("Tint", HE::UIPropValue::ofColor({ 1.0f, 1.0f, 1.0f, 1.0f }));
			if (pixelatedTile) e.setProp("Pixelated", HE::UIPropValue::ofBool(true));
		}

		UIWidgetAsset wa;
		wa.type = HE::AssetType::Widget;
		wa.name = "__uiStyleWitness";
		wa.path = "__uiStyleWitness.hasset";
		wa.treeJson = HE::uiWidgetTreeToJson(t);
		const HE::UUID wid = contentManager().registerWidget(std::move(wa));
		if (wid != HE::UUID{})
		{
			const int inst = m_editorWorld->widgets().createWidget(
				contentManager(), "__uiStyleWitness.hasset");
			if (inst) m_editorWorld->widgets().showWidget(inst);
			else HE_LOG_WARN(Editor, "%s",
				"EditorApplication: the UI style witness could not be instantiated");
			// HE_UIPREVIEW_DUMP=<file.ppm>: the same sheet once more through
			// RenderUIPreview, the widget designer's path, which the backend
			// writes out (see its implementation) — the headless proof that the
			// designer's target holds the frame's picture.
			if (const char* pv = std::getenv("HE_UIPREVIEW_DUMP"); inst && pv && *pv && renderer())
			{
				std::vector<UIRenderObject> quads;
				m_editorWorld->widgets().extract(1280.0f, 720.0f, quads);
				renderer()->RenderUIPreview(quads, 1280, 720,
					glm::vec4(12.0f / 255.0f, 12.0f / 255.0f, 14.0f / 255.0f, 1.0f), 0);
			}
		}
	}

	// ── Rope & trail witness (HE_DUMP_ROPETEST) ──────────────────────────────
	// Puts a tube rope, a ribbon rope and a motion trail in front of the camera
	// and DRIVES THE REAL SYSTEM over a handful of ticks, because that is the
	// only way either half becomes visible: a rope has no runtime mesh until
	// RopeTrailSystem::update registers one, and a trail has no points at all
	// until the entity has moved. The capture loop below only calls Render(), so
	// without this the whole feature is invisible to a headless dump.
	//
	// The trail's material is a node graph reading uv.v — the AGE channel from
	// docs/rope-trail-plan.md §3.2 — into both the colour and the opacity, so
	// the picture shows not just "a band arrived" but that the band's own
	// parametrisation reached the shader.
	if (const char* rt = std::getenv("HE_DUMP_ROPETEST"); rt && *rt && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		const float cp = std::cos(m_editorCamera.pitch()), sp = std::sin(m_editorCamera.pitch());
		const float cy = std::cos(m_editorCamera.yaw()),   sy = std::sin(m_editorCamera.yaw());
		const glm::vec3 camFwd(cp * sy, sp, -cp * cy);
		const glm::vec3 right = glm::normalize(glm::cross(camFwd, glm::vec3(0.0f, 1.0f, 0.0f)));
		const glm::vec3 origin = m_editorCamera.position() + camFwd * 10.0f;

		auto plainMaterial = [&](const char* name, glm::vec3 rgb) {
			MaterialAsset m;
			m.type = HE::AssetType::Material;
			m.name = name;
			m.baseColor[0] = rgb.r; m.baseColor[1] = rgb.g; m.baseColor[2] = rgb.b;
			m.roughness = 0.6f;
			return contentManager().registerMaterial(std::move(m));
		};

		// Tube: a slack line between two posts, sag on, so the curve, the rings
		// and the arc-length UV all show at once.
		Entity tubeEntity = entt::null;
		{
			auto e = tubeEntity = m_editorWorld->createEntity("RopeTestTube");
			TransformComponent tc; tc.position = origin - right * 3.0f;
			reg.emplace<TransformComponent>(e, tc);
			RopeComponent rope;
			rope.controlPoints = { { -2.5f, 1.5f, 0.0f }, { 0.0f, 1.2f, 0.8f }, { 2.5f, 1.5f, 0.0f } };
			rope.shape           = RopeShape::Tube;
			rope.radius          = 0.12f;
			rope.radialSegments  = 12;
			rope.samplesPerSpan  = 16;
			rope.sag             = 0.8f;
			rope.materialAssetId = plainMaterial("RopeTestTubeMat", { 0.85f, 0.45f, 0.15f });
			reg.emplace<RopeComponent>(e, rope);
		}
		// Ribbon: the same spline as a flat band, frame-aligned so its orientation
		// is the rotation-minimising frame's and not the camera's.
		{
			auto e = m_editorWorld->createEntity("RopeTestRibbon");
			TransformComponent tc; tc.position = origin + right * 3.0f;
			reg.emplace<TransformComponent>(e, tc);
			RopeComponent rope;
			rope.controlPoints = { { -2.5f, 1.5f, 0.0f }, { 0.0f, 2.2f, -0.8f }, { 2.5f, 1.5f, 0.0f } };
			rope.shape           = RopeShape::Ribbon;
			rope.radius          = 0.35f;   // half width
			rope.samplesPerSpan  = 16;
			rope.twoSidedGeometry = true;   // lit from both faces
			rope.materialAssetId = plainMaterial("RopeTestRibbonMat", { 0.20f, 0.75f, 0.35f });
			reg.emplace<RopeComponent>(e, rope);
		}

		// Trail material: uv.v → colour AND opacity, translucent.
		HE::UUID trailMat;
		{
			HE::MaterialGraph g;
			const int out = g.addNode(HE::MatNodeType::Output);
			g.findNode(out)->p[0] = 0.0f;               // unlit: trails are self-lit
			g.findNode(out)->p[1] = 2.0f;               // Translucent
			const int uv  = g.addNode(HE::MatNodeType::UV);
			const int spl = g.addNode(HE::MatNodeType::SplitRGBA);
			g.connect(uv, 0, spl, 0);                   // G = uv.v = age
			const int tip  = g.addNode(HE::MatNodeType::ConstColor);
			g.findNode(tip)->p[0] = 0.10f; g.findNode(tip)->p[1] = 0.75f; g.findNode(tip)->p[2] = 0.95f;
			const int tail = g.addNode(HE::MatNodeType::ConstColor);
			g.findNode(tail)->p[0] = 0.90f; g.findNode(tail)->p[1] = 0.05f; g.findNode(tail)->p[2] = 0.25f;
			const int mix = g.addNode(HE::MatNodeType::Lerp);
			g.connect(tip,  0, mix, 0);
			g.connect(tail, 0, mix, 1);
			g.connect(spl,  1, mix, 2);                 // A→B by age
			g.connect(mix,  0, out, 0);                 // BaseColor
			const int fade = g.addNode(HE::MatNodeType::OneMinus);
			g.connect(spl,  1, fade, 0);
			// Output pin 5 is Opacity — 4 is Emissive, and wiring the fade there
			// ADDS it to the colour instead of fading it (the band comes out white).
			g.connect(fade, 0, out,  5);                // 1 at the tip, 0 at the tail
			MaterialAsset m;
			m.type = HE::AssetType::Material;
			m.name = "TrailTestMat";
			m.nodeGraphJson = HE::materialGraphToJson(g);
			const HE::MatShaderGen gen = HE::generateFragment(g);
			m.customShaderFragGlsl = gen.glsl;
			m.customShaderGBufGlsl = gen.glslGBuffer;
			m.customShaderVertGlsl = gen.vertexBody;
			m.customShaderDispGlsl = gen.displacementBody;
			m.blendMode            = gen.blendMode;
			m.domain               = gen.domain;
			for (const auto& slot : gen.params)
			{
				m.shaderParamData.insert(m.shaderParamData.end(), slot.value, slot.value + 4);
				m.graphParamNames.push_back(slot.name);
				m.graphParamTypes.push_back(static_cast<uint8_t>(slot.kind));
			}
			trailMat = contentManager().registerMaterial(std::move(m));
		}
		auto trailEntity = m_editorWorld->createEntity("TrailTest");
		{
			TransformComponent tc; tc.position = origin + glm::vec3(0.0f, -1.0f, 0.0f);
			reg.emplace<TransformComponent>(trailEntity, tc);
			TrailComponent tr;
			// Matched to the sweep below (48 × 16 ms ≈ 0.77 s). uv.v is age/lifetime,
			// so a lifetime far longer than the sweep pins the whole band at v ≈ 0 —
			// one flat colour, full width, and nothing to see.
			tr.lifetime          = 0.80f;
			tr.minVertexDistance = 0.05f;
			tr.maxPoints         = 64;
			tr.startWidth        = 0.6f;
			tr.endWidth          = 0.05f;
			tr.alignment         = TrailAlignment::Camera;
			tr.materialAssetId   = trailMat;
			reg.emplace<TrailComponent>(trailEntity, tr);
		}

		// Sweep the trail entity along an arc so it actually lays a band down.
		const int kTicks = 48;
		for (int i = 0; i < kTicks; ++i)
		{
			const float t = static_cast<float>(i) / static_cast<float>(kTicks - 1);
			const float a = (t * 2.0f - 1.0f) * 2.6f;
			reg.get<TransformComponent>(trailEntity).position =
				origin + right * (a * 1.6f) + glm::vec3(0.0f, -1.2f + std::sin(a * 1.5f) * 0.9f, 0.0f);
			RopeTrailSystem::update(*m_editorWorld, contentManager(), r,
			                        m_editorCamera.position(), 0.016f);
		}
		// HE_DUMP_ROPETEST=guides: the editor's AUTHORING preview on top of the
		// geometry — the curve through the control points and a handle box on
		// each of them, plus the trail's dropped points. It is pushed by hand
		// here because the guides normally ride the ordinary frame's debug-line
		// channel, and a headless dump never runs that loop: without this the one
		// thing the preview is for cannot be looked at.
		if (std::string(rt).find("guides") != std::string::npos)
		{
			DebugDrawBuffer guides;
			if (const auto* rope = reg.try_get<RopeComponent>(tubeEntity))
				RopeTrailSystem::appendRopeGuides(
					*rope,
					RopeTrailSystem::resolveControlPoints(*m_editorWorld, tubeEntity, *rope),
					HE::worldMatrixOf(*m_editorWorld, tubeEntity), guides);
			if (const auto* trail = reg.try_get<TrailComponent>(trailEntity))
				RopeTrailSystem::appendTrailGuides(*trail, guides);
			r->SetDebugLines(guides.lines());
		}
		HE_LOG_INFO(Editor, "%s",
			"EditorApplication: HE_DUMP_ROPETEST tube + ribbon rope and a swept trail added");
	}

	// ── Entity-cooking witness (HE_DUMP_COOKTEST=1, Thema 343 Schritt 14): the
	// three cases Schritt 13 changed, in one scene — compare a dump with
	// HE_COOK_STATIC=0 against one with =1, the pixels must match. A floor
	// catches their shadows so the shadow pass (fitDirectionalShadow, which
	// reads a cooked row's worldBounds/castsShadow) is exercised too.
	//   • CookTestRopeChild0/1, mesh CHILDREN of a RopeComponent parent: the
	//     parent's Geometry blocker does not pass to the children
	//     (kAncestorIgnored in CookAnalysis.cpp), so they still cook.
	//   • CookTestRig, a mesh entity carrying CameraRigComponent itself: the
	//     Locomotion blocker keeps it OUT of the cooked block (no row at all).
	//   • CookTestSaveState, a mesh entity carrying SaveStateComponent: Regel 7
	//     is gone, so it cooks like any other static mesh.
	// The rope parent's own geometry is not driven through RopeTrailSystem here
	// — it draws through RopeComponent::runtimeMeshId, a path cooking never
	// touches, so it adds nothing to this check and is left out.
	if (const char* ct = std::getenv("HE_DUMP_COOKTEST"); ct && *ct && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		const float cp = std::cos(m_editorCamera.pitch()), sp = std::sin(m_editorCamera.pitch());
		const float cy = std::cos(m_editorCamera.yaw()),   sy = std::sin(m_editorCamera.yaw());
		const glm::vec3 camFwd(cp * sy, sp, -cp * cy);
		const glm::vec3 right = glm::normalize(glm::cross(camFwd, glm::vec3(0.0f, 1.0f, 0.0f)));
		const glm::vec3 origin = m_editorCamera.position() + camFwd * 10.0f;

		auto makeCube = [&](const char* name, const glm::vec3& pos, const glm::vec3& scale = glm::vec3(0.8f)) {
			auto e = m_editorWorld->createEntity(name);
			TransformComponent tc; tc.position = pos; tc.scale = scale;
			reg.emplace<TransformComponent>(e, tc);
			reg.emplace<MeshComponent>(e, MeshComponent{ HE::kDefaultCubeMeshId });
			return e;
		};

		// A floor for the three cubes' shadows to land on (TOD/COVERAGE pick the
		// sun; without a floor the shadow pass has nothing to show a difference on).
		makeCube("CookTestFloor", origin + glm::vec3(0.0f, -1.1f, 0.0f), glm::vec3(16.0f, 0.2f, 6.0f));

		auto ropeParent = m_editorWorld->createEntity("CookTestRopeParent");
		TransformComponent rtc; rtc.position = origin - right * 4.0f;
		reg.emplace<TransformComponent>(ropeParent, rtc);
		RopeComponent rope;
		rope.controlPoints = { { 0.0f, 0.0f, 0.0f }, { 1.0f, 0.5f, 0.0f } };
		reg.emplace<RopeComponent>(ropeParent, rope);
		// Two children: "a Trail/Rope parent with mesh children", plural.
		for (int i = 0; i < 2; ++i)
		{
			const glm::vec3 local(static_cast<float>(i) * 1.0f - 0.5f, 1.2f, 0.0f);
			const Entity ropeChild = makeCube(i == 0 ? "CookTestRopeChild0" : "CookTestRopeChild1", local);
			m_editorWorld->reparentEntity(ropeChild, ropeParent);
			reg.get<TransformComponent>(ropeChild).position = local;
		}

		const Entity rig = makeCube("CookTestRig", origin);
		reg.emplace<CameraRigComponent>(rig, CameraRigComponent{});

		const Entity saved = makeCube("CookTestSaveState", origin + right * 4.0f);
		reg.emplace<SaveStateComponent>(saved, SaveStateComponent{});

		HE_LOG_INFO(Editor, "%s",
			"EditorApplication: HE_DUMP_COOKTEST floor / rope+2 children / camera-rig / save-state entities added");
	}

	// ── Selection / collider witness (HE_DUMP_SELBOXTEST=1): entities that sit
	// under a MOVED parent, which is where a local position and a world
	// position part ways.
	//   • a point light with a box collider, child of a parent shifted 3 m to
	//     the right: its icon billboard is drawn at the WORLD position (the
	//     extractor reads the propagated matrix), so the amber selection box and
	//     the cyan collider outline must sit around that icon, not 3 m to the
	//     left of it where the local position would put them;
	//   • a cube with a convex-hull collider, child of a parent scaled ×2: the
	//     outline must be the size the cube is drawn at, around where it is.
	// The lines come from ViewportOverlays, the code OnRender's debug block
	// uses, pushed by hand because the dump never runs that block. The log
	// line counts the box corners that landed at each candidate spot — the
	// numbers to read without looking at the picture.
	if (const char* sb = std::getenv("HE_DUMP_SELBOXTEST"); sb && *sb && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		const float cp = std::cos(m_editorCamera.pitch()), sp = std::sin(m_editorCamera.pitch());
		const float cy = std::cos(m_editorCamera.yaw()),   sy = std::sin(m_editorCamera.yaw());
		const glm::vec3 camFwd(cp * sy, sp, -cp * cy);
		const glm::vec3 camRight = glm::normalize(glm::cross(camFwd, glm::vec3(0, 1, 0)));
		const glm::vec3 up(0.0f, 1.0f, 0.0f);
		const glm::vec3 base = m_editorCamera.position() + camFwd * 8.0f;

		auto floorE = m_editorWorld->createEntity("SelBoxFloor");
		TransformComponent ftc;
		ftc.position = base - glm::vec3(0.0f, 1.5f, 0.0f);
		ftc.scale    = glm::vec3(30.0f, 0.2f, 30.0f);
		reg.emplace<TransformComponent>(floorE, ftc);
		reg.emplace<MeshComponent>(floorE, MeshComponent{ HE::kDefaultCubeMeshId });

		auto makeChild = [&](const char* parentName, const char* childName,
		                     const glm::vec3& parentPos, float parentScale,
		                     const glm::vec3& childLocal) {
			auto p = m_editorWorld->createEntity(parentName);
			TransformComponent ptc;
			ptc.position = parentPos;
			ptc.scale    = glm::vec3(parentScale);
			reg.emplace<TransformComponent>(p, ptc);
			auto c = m_editorWorld->createEntity(childName);
			TransformComponent ctc;
			ctc.position = childLocal;
			reg.emplace<TransformComponent>(c, ctc);
			m_editorWorld->reparentEntity(c, p);
			reg.get<TransformComponent>(c).position = childLocal;
			return c;
		};

		// The light: local position just left of centre, the parent carries it
		// 3 m right, so it STANDS right of centre.
		const glm::vec3 lightLocal = base - camRight * 1.5f;
		const Entity light = makeChild("SelBoxParent", "SelBoxLight",
		                               camRight * 3.0f, 1.0f, lightLocal);
		LightComponent point; point.type = HE::LightType::Point;
		reg.emplace<LightComponent>(light, point);
		ColliderComponent box; box.shape = ColliderShape::Box;
		box.halfExtents = glm::vec3(0.8f);
		reg.emplace<ColliderComponent>(light, box);

		// The cube: world = parentPos + 2 × local. Chosen so it stands above
		// the light and its local position, read as a world point, above the
		// wrong spot — both in frame.
		const glm::vec3 cubeLocal = lightLocal + up * 3.0f;
		const glm::vec3 cubeWorldWanted = base + camRight * 1.5f + up * 3.0f;
		const Entity cube = makeChild("SelBoxScaledParent", "SelBoxCube",
		                              cubeWorldWanted - 2.0f * cubeLocal, 2.0f, cubeLocal);
		reg.emplace<MeshComponent>(cube, MeshComponent{ HE::kDefaultCubeMeshId });
		ColliderComponent hull; hull.shape = ColliderShape::ConvexHull;
		reg.emplace<ColliderComponent>(cube, hull);

		m_selection.set(cube);
		m_selection.add(light);   // the light is the primary

		DebugDrawBuffer selLines, colLines;
		HE::Ed::ViewportOverlays::appendSelectionMarkers(*m_editorWorld, m_selection, selLines);
		HE::Ed::ViewportOverlays::appendColliderWireframes(*m_editorWorld, contentManager(), colLines);

		// Box corners within `radius` of `at`. A box is 12 lines, 24 endpoints.
		auto cornersNear = [](const DebugDrawBuffer& buf, const glm::vec3& at, float radius) {
			int n = 0;
			for (const DebugLine& l : buf.lines())
				for (const glm::vec3& q : { l.start, l.end })
					if (glm::length(q - at) < radius) ++n;
			return n;
		};
		const glm::vec3 lightWorld = HE::worldPositionOf(*m_editorWorld, light);
		const glm::vec3 cubeWorld  = HE::worldPositionOf(*m_editorWorld, cube);
		char line[512];
		std::snprintf(line, sizeof line,
			"EditorApplication: HE_DUMP_SELBOXTEST light world=(%.2f, %.2f, %.2f) "
			"local=(%.2f, %.2f, %.2f) | selection corners near world=%d near local=%d | "
			"box-collider corners near world=%d near local=%d | cube world=(%.2f, %.2f, %.2f) "
			"hull-collider corners near world=%d near local=%d (of 24 each)",
			lightWorld.x, lightWorld.y, lightWorld.z, lightLocal.x, lightLocal.y, lightLocal.z,
			cornersNear(selLines, lightWorld, 1.0f), cornersNear(selLines, lightLocal, 1.0f),
			cornersNear(colLines, lightWorld, 1.5f), cornersNear(colLines, lightLocal, 1.5f),
			cubeWorld.x, cubeWorld.y, cubeWorld.z,
			cornersNear(colLines, cubeWorld, 1.8f), cornersNear(colLines, cubeLocal, 1.8f));
		HE_LOG_INFO(Editor, "%s", line);

		std::vector<DebugLine> all = selLines.lines();
		all.insert(all.end(), colLines.lines().begin(), colLines.lines().end());
		r->SetDebugLines(all);
	}

	// ── Light / camera reach witness (HE_DUMP_LIGHTGIZMOTEST=1): a red point
	// light, a green spot tilted down onto the floor and a camera looking
	// sideways, all three selected. The picture must show the red range
	// sphere, the green cone ending on the floor, the pale frustum, and the
	// two light icons in their lights' colours (the camera's stays white).
	// Lines from ViewportOverlays, pushed by hand like the witness above; the
	// log line gives the counts and the spot's ring distance to read without
	// the picture.
	if (const char* lg = std::getenv("HE_DUMP_LIGHTGIZMOTEST"); lg && *lg && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		const float cp = std::cos(m_editorCamera.pitch()), sp = std::sin(m_editorCamera.pitch());
		const float cy = std::cos(m_editorCamera.yaw()),   sy = std::sin(m_editorCamera.yaw());
		const glm::vec3 camFwd(cp * sy, sp, -cp * cy);
		const glm::vec3 camRight = glm::normalize(glm::cross(camFwd, glm::vec3(0, 1, 0)));
		const glm::vec3 base = m_editorCamera.position() + camFwd * 10.0f;

		auto floorE = m_editorWorld->createEntity("LightGizmoFloor");
		TransformComponent ftc;
		ftc.position = base - glm::vec3(0.0f, 2.0f, 0.0f);
		ftc.scale    = glm::vec3(30.0f, 0.2f, 30.0f);
		reg.emplace<TransformComponent>(floorE, ftc);
		reg.emplace<MeshComponent>(floorE, MeshComponent{ HE::kDefaultCubeMeshId });

		auto place = [&](const char* name, const glm::vec3& pos, const glm::vec3& rotDeg) {
			const Entity e = m_editorWorld->createEntity(name);
			TransformComponent tc;
			tc.position = pos;
			tc.rotation = rotDeg;
			reg.emplace<TransformComponent>(e, tc);
			return e;
		};
		const Entity point = place("LightGizmoPoint", base - camRight * 3.0f, glm::vec3(0.0f));
		LightComponent pl; pl.type = HE::LightType::Point; pl.range = 1.5f;
		pl.color = { 0.6f, 0.05f, 0.05f };   // dim red: the icon still shows full red
		reg.emplace<LightComponent>(point, pl);

		const Entity spot = place("LightGizmoSpot", base + glm::vec3(0.0f, 1.0f, 0.0f),
		                          glm::vec3(-90.0f, 0.0f, 0.0f));   // straight down
		LightComponent sl; sl.type = HE::LightType::Spot; sl.range = 3.2f; sl.spotAngle = 50.0f;
		sl.color = { 0.1f, 1.0f, 0.2f };
		reg.emplace<LightComponent>(spot, sl);

		const Entity camE = place("LightGizmoCamera", base + camRight * 3.0f,
		                          glm::vec3(0.0f, 90.0f, 0.0f));
		reg.emplace<CameraComponent>(camE, CameraComponent{});

		m_selection.set(point);
		m_selection.add(spot);
		m_selection.add(camE);

		DebugDrawBuffer lines;
		HE::Ed::ViewportOverlays::appendSelectionMarkers(*m_editorWorld, m_selection, lines);
		const size_t markerLines = lines.lines().size();
		HE::Ed::ViewportOverlays::appendSelectedLightAndCameraShapes(
			*m_editorWorld, m_selection, m_editorCamera.position(), 16.0f / 9.0f, lines);

		// The spot's cone must end on the sphere of its range: every non-apex
		// endpoint of its lines at `range` from the light.
		const glm::vec3 spotPos = HE::worldPositionOf(*m_editorWorld, spot);
		int onRange = 0, spotEnds = 0;
		for (const DebugLine& l : lines.lines())
		{
			if (l.color != HE::lightDisplayColor(sl.color)) continue;
			for (const glm::vec3& q : { l.start, l.end })
			{
				const float d = glm::length(q - spotPos);
				if (d < 1e-3f) continue;
				++spotEnds;
				if (std::abs(d - sl.range) < 1e-3f) ++onRange;
			}
		}
		char line[320];
		std::snprintf(line, sizeof line,
			"EditorApplication: HE_DUMP_LIGHTGIZMOTEST marker lines=%zu reach lines=%zu "
			"| spot endpoints on its range sphere=%d of %d",
			markerLines, lines.lines().size() - markerLines, onRange, spotEnds);
		HE_LOG_INFO(Editor, "%s", line);
		r->SetDebugLines(lines.lines());
	}

	// ── Spline tool witness (HE_DUMP_SPLINETEST): a line drawn the way the tool
	// draws it. Clicks at pixel positions of the 1280x720 picture go through
	// SplineEdit::Tool::click with this frame's camera — the mouse-to-ground
	// mapping, the undo steps and the lines all run the code of the viewport —
	// onto a floor, and the result is drawn by ViewportOverlays. The value is a
	// list of words: "closed" joins the last point to the first, "undo" takes
	// the last two edits back through EditorUndo and lets the tool find its
	// spline again, "redo" (with "undo") brings one back, "hover" puts the cursor
	// on the line (the insert cross), "hoverpoint" on a handle (its box lights
	// up). The log line carries the numbers to read without the picture.
	if (const char* st = std::getenv("HE_DUMP_SPLINETEST"); st && *st && m_editorWorld)
	{
		const std::string words(st);
		auto has = [&](const char* w) { return words.find(w) != std::string::npos; };
		auto& reg = m_editorWorld->registry();
		const float cp = std::cos(m_editorCamera.pitch()), sp = std::sin(m_editorCamera.pitch());
		const float cy = std::cos(m_editorCamera.yaw()),   sy = std::sin(m_editorCamera.yaw());
		const glm::vec3 camFwd(cp * sy, sp, -cp * cy);
		const glm::vec3 base = m_editorCamera.position() + camFwd * 9.0f;

		// The ground: a wide slab under the line, so the picture has a surface to
		// read it against and the frame is not sky only.
		const float floorTop = base.y - 1.9f;
		auto floorE = m_editorWorld->createEntity("SplineFloor");
		TransformComponent ftc;
		ftc.position = glm::vec3(base.x, floorTop - 0.1f, base.z);
		ftc.scale    = glm::vec3(40.0f, 0.2f, 40.0f);
		reg.emplace<TransformComponent>(floorE, ftc);
		reg.emplace<MeshComponent>(floorE, MeshComponent{ HE::kDefaultCubeMeshId });

		m_undo.setWorld(m_editorWorld.get());
		m_undo.clearHistory();
		SplineEdit::Tool tool;
		SplineEdit::View view;
		{
			const float aspect = 1280.0f / 720.0f;
			view.viewProj = glm::perspective(glm::radians(m_editorCamera.fovDegrees()), aspect,
			                                 m_editorCamera.nearPlane(), m_editorCamera.farPlane())
			              * m_editorCamera.viewMatrix();
			view.rectMin  = { 0.0f, 0.0f };
			view.rectSize = { 1280.0f, 720.0f };
		}
		const SplineEdit::GroundProbe ground = [&](const glm::vec3& o, const glm::vec3& d, glm::vec3& out)
		{
			return SplineEdit::rayHitsPlaneY(o, d, floorTop, out);
		};
		// A bean of seven clicks, left to right then back.
		const glm::vec2 clicks[] = { { 330, 520 }, { 470, 430 }, { 650, 400 }, { 830, 440 },
		                             { 950, 530 }, { 800, 620 }, { 520, 630 } };
		for (const glm::vec2& c : clicks)
			tool.click(*m_editorWorld, m_selection, &m_undo, view, c, ground);
		const size_t editsDone = m_undo.undoDepth();
		if (has("closed"))
			tool.toggleClosed(*m_editorWorld, m_selection, &m_undo);

		auto splineNow = [&]() -> const SplineComponent* {
			const Entity e = tool.activeSpline(*m_editorWorld, m_selection);
			return e != entt::null ? reg.try_get<SplineComponent>(e) : nullptr;
		};
		const size_t pointsBefore = splineNow() ? splineNow()->controlPoints.size() : 0;
		if (has("undo"))
		{
			// What Ctrl+Z does in the editor: the history steps back, the
			// selection is cleared, and the tool picks its spline up again.
			for (int i = 0; i < 2; ++i)
				if (m_undo.undo()) m_selection.clear();
			tool.sync(*m_editorWorld, m_selection, m_undo.revision());
			if (has("redo"))
			{
				if (m_undo.redo()) m_selection.clear();
				tool.sync(*m_editorWorld, m_selection, m_undo.revision());
			}
		}
		if (has("hover") || has("hoverpoint"))
		{
			// "hover": the mouse on the line between the third and fourth point
			// (the insert cross). "hoverpoint": on the third handle itself (its
			// box lights up). One hover state, so one of the two.
			const SplineComponent* s = splineNow();
			if (s && s->controlPoints.size() > 3)
			{
				const Entity e = tool.activeSpline(*m_editorWorld, m_selection);
				const glm::mat4 model = HE::worldMatrixOf(*m_editorWorld, e);
				const HE::spline::Curve curve(*s);
				const glm::vec3 local = has("hoverpoint") ? s->controlPoints[2] : curve.position(2.5f);
				glm::vec2 px;
				if (SplineEdit::project(view, glm::vec3(model * glm::vec4(local, 1.0f)), px))
					tool.hover(*m_editorWorld, m_selection, view, px);
			}
		}

		DebugDrawBuffer lines;
		HE::Ed::ViewportOverlays::appendSplineGuides(
			*m_editorWorld, m_selection, tool.guides(*m_editorWorld, m_selection),
			m_editorCamera.position(), lines);
		const SplineComponent* s = splineNow();
		char line[384];
		std::snprintf(line, sizeof line,
			"EditorApplication: HE_DUMP_SPLINETEST clicks=%zu edits=%zu points %zu -> %zu closed=%d "
			"selected point=%d lines=%zu undo depth=%zu redo depth=%zu",
			sizeof(clicks) / sizeof(clicks[0]), editsDone, pointsBefore, s ? s->controlPoints.size() : 0u,
			s && s->closed ? 1 : 0, tool.selectedPoint(), lines.lines().size(),
			m_undo.undoDepth(), m_undo.redoDepth());
		HE_LOG_INFO(Editor, "%s", line);
		r->SetDebugLines(lines.lines());
	}

	// HE_DUMP_FRAMES: settle frames before the capture (default 3). Temporal
	// features (GI-reflection glossy accumulation, probe convergence) need more
	// frames to settle than the default — headless A/Bs raise this.
	int settleFrames = 3;
	if (const char* sf = std::getenv("HE_DUMP_FRAMES"); sf && *sf)
		settleFrames = std::clamp(std::atoi(sf), 1, 240);
	// HE_DUMP_TILEWORLD: the dump renders without scene ticks, so the tile landscape is started and streamed in here, with the same
	// calls the frame loop makes (the runtime on the world, the provider on the renderer, update around the editor camera).
	if (const char* tw = std::getenv("HE_DUMP_TILEWORLD"); tw && *tw && m_editorWorld && r)
	{
		m_editorWorld->setLandscapeRuntime(&m_landscape);
		if (!m_landscapeBound)
		{
			r->SetLandscapeProvider([this](const glm::dmat4& vp, bool zeroToOne, HE::LandscapeRenderFrame& out) {
				if (m_editorWorld) m_landscape.buildRenderFrame(vp, m_editorWorld->origin(), zeroToOne, out);
			});
			m_landscape.setWindowKeepsAtlas(r->GetCapabilities().landscapeCoarseRevision);
			m_landscapeBound = true;
		}
		const glm::dvec3 eye = glm::dvec3(m_editorCamera.position()) + m_editorWorld->origin();
		// HE_DUMP_STAMP=x,z,size,height: a Landscape Stamp entity at that absolute place, with a generated heightmap (a cone with
		// two rings: a shape no ground has), laid over the tiles by the same sync the frame loop runs.
		if (const char* st = std::getenv("HE_DUMP_STAMP"); st && *st)
		{
			float sx = 0.0f, sz = 0.0f, size = 300.0f, height = 100.0f;
			if (std::sscanf(st, "%f,%f,%f,%f", &sx, &sz, &size, &height) >= 2)
			{
				TextureAsset tex;
				tex.width = tex.height = 128;
				tex.channels = 4;
				tex.data.resize(128 * 128 * 4);
				for (int y = 0; y < 128; ++y)
					for (int x = 0; x < 128; ++x)
					{
						const float d = std::min(1.0f, std::hypot(x - 63.5f, y - 63.5f) / 63.5f);
						const float v = (1.0f - d) * (0.75f + 0.25f * std::cos(d * 18.85f));
						for (int c = 0; c < 4; ++c) tex.data[(static_cast<size_t>(y) * 128 + x) * 4 + c] = static_cast<uint8_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f);
					}
				const Entity se = m_editorWorld->createEntity("Landscape Stamp");
				TransformComponent& stf = m_editorWorld->registry().get_or_emplace<TransformComponent>(se);
				stf.position = glm::vec3(glm::dvec3(sx, 0.0, sz) - m_editorWorld->origin());
				stf.dirty = true;
				LandscapeStampComponent sc;
				sc.textureId = contentManager().registerTexture(std::move(tex));
				sc.sizeM = size;
				sc.heightM = height;
				// HE_DUMP_STAMPBITS=8 / 16: a smooth cone of 1024 x 1024 instead, as a texture asset (8 bits) or written as a .r16
				// file beside the dump and named in the component (16 bits): the same shape, to see the height steps of each.
				if (const char* bits = std::getenv("HE_DUMP_STAMPBITS"); bits && *bits)
				{
					const int n = 1024;
					std::vector<uint16_t> cone(static_cast<size_t>(n) * n);
					for (int y = 0; y < n; ++y)
						for (int x = 0; x < n; ++x)
						{
							const float d = std::min(1.0f, std::hypot(x - (n - 1) * 0.5f, y - (n - 1) * 0.5f) / ((n - 1) * 0.5f));
							cone[static_cast<size_t>(y) * n + x] = static_cast<uint16_t>(std::lround((1.0f - d) * 65535.0f));
						}
					if (std::atoi(bits) == 16)
					{
						const char* dump = std::getenv("HE_DUMP_PATH");
						const std::string file = std::string(dump ? dump : "stamp") + ".stamp.r16";
						std::ofstream out(file, std::ios::binary);
						out.write(reinterpret_cast<const char*>(cone.data()), static_cast<std::streamsize>(cone.size() * 2));
						sc.heightmapFile = file;
						sc.textureId = HE::UUID{};
					}
					else
					{
						TextureAsset t8;
						t8.width = t8.height = static_cast<uint32_t>(n);
						t8.channels = 4;
						t8.data.resize(cone.size() * 4);
						for (size_t i = 0; i < cone.size(); ++i)
							for (int c = 0; c < 4; ++c) t8.data[i * 4 + static_cast<size_t>(c)] = static_cast<uint8_t>(cone[i] >> 8);
						sc.textureId = contentManager().registerTexture(std::move(t8));
					}
				}
				m_editorWorld->registry().emplace<LandscapeStampComponent>(se, sc);
			}
		}
		if (std::getenv("HE_DUMP_TILEWATER")) LandscapeWorldTools::setRuntime(&m_landscape);   // editable before it begins: an overlay to paint into
		bool settled = false;
		size_t stampTiles = 0;
		for (const auto t0 = std::chrono::steady_clock::now(); std::chrono::steady_clock::now() - t0 < std::chrono::seconds(60);)
		{
			m_landscape.update(*m_editorWorld, 0.016f, 5.0, &eye);
			stampTiles += m_landscapeStamps.sync(*m_editorWorld, m_landscape, contentManager());
			if (m_landscape.active() && m_landscape.store()->settled() && m_landscape.atlas()->stats().used == m_landscape.store()->residentKeys().size()
			    && m_landscape.giHeightfield().active())
			{ settled = true; break; }
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_TILEWORLD %s: %zu tile(s) resident, renderer draws the ground with %s, %zu tile(s) read again for stamps",
		            settled ? "streamed in" : "DID NOT SETTLE", m_landscape.active() ? m_landscape.store()->residentKeys().size() : size_t(0),
		            r->GetCapabilities().landscapeMaterial ? "its material" : "the fixed blend", stampTiles);
		// HE_DUMP_TILEWATER=x,z,radius: one stroke of the tile brush's Water tool there, then the frame loop's calls until the water
		// sheet of the new lake is an entity (LandscapeWorldProxies).
		if (const char* twa = std::getenv("HE_DUMP_TILEWATER"); twa && *twa && settled)
		{
			float wx = 0.0f, wz = 0.0f, wr = 60.0f;
			std::sscanf(twa, "%f,%f,%f", &wx, &wz, &wr);
			LandscapeWorldTools::setRuntime(&m_landscape);
			const bool painted = LandscapeWorldTools::paintLake(wx, wz, wr);
			for (int i = 0; i < 3000; ++i)
			{
				m_landscape.update(*m_editorWorld, 0.016f, 5.0, &eye);
				m_landscapeProxies.sync(*m_editorWorld, m_landscape, contentManager(), r);
				if (i > 200 && m_landscape.store()->settled() && m_landscape.atlas()->stats().used == m_landscape.store()->residentKeys().size()) break;
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			const HE::LandscapeWaterTable* table = m_landscape.edits() ? m_landscape.edits()->water() : nullptr;
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_TILEWATER %s: %zu edited tile(s), %zu water bod(ies) in the overlay's table",
			            painted ? "painted" : "NOT PAINTED", m_landscape.edits() ? m_landscape.edits()->editedKeys().size() : size_t(0),
			            table ? table->bodies.size() : size_t(0));
		}
		// What the stamps cost a frame in which nothing moves: the sync alone, a thousand times.
		if (std::getenv("HE_DUMP_STAMP"))
		{
			// The far levels take a stamp once it has rested (LandscapeStampSync): let it, so the picture has them.
			std::this_thread::sleep_for(std::chrono::milliseconds(320));
			m_landscapeStamps.sync(*m_editorWorld, m_landscape, contentManager());
			const auto i0 = std::chrono::steady_clock::now();
			size_t again = 0;
			for (int i = 0; i < 1000; ++i) again += m_landscapeStamps.sync(*m_editorWorld, m_landscape, contentManager());
			const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - i0).count() / 1000.0;
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_STAMP idle: %.3f us a frame for the sync, %zu tile(s) read again in 1000 idle frames", us, again);
			// And what one step of a drag costs on the main thread (HE_DUMP_STAMPMOVE=1): the stamp 40 m further, the sync that takes it.
			if (std::getenv("HE_DUMP_STAMPMOVE"))
				for (auto [se, stf, sc] : m_editorWorld->registry().view<TransformComponent, LandscapeStampComponent>().each())
				{
					stf.position.x += 40.0f;
					stf.dirty = true;
					std::this_thread::sleep_for(std::chrono::milliseconds(120));
					const auto m0 = std::chrono::steady_clock::now();
					const size_t moved = m_landscapeStamps.sync(*m_editorWorld, m_landscape, contentManager());
					const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - m0).count();
					HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_STAMPMOVE: a %.0f m stamp moved by 40 m: %.1f ms on the main thread, %zu tile(s) read again", sc.sizeM, ms, moved);
					stf.position.x -= 40.0f;
					stf.dirty = true;
					break;
				}
		}
	}
	// The dump renders without scene ticks, so the trail clipmap (HE_DUMP_TRAILTEST's footprints) is brought in
	// line with the camera's final pose here, once.
	if (const char* tt = std::getenv("HE_DUMP_TRAILTEST"); tt && *tt && *tt != '0' && m_editorWorld)
	{
		TrailSystem::update(*m_editorWorld, contentManager(), r, m_editorCamera.position(), 0.0f, nullptr);
		// The refined chunks near the camera pick the trails up as geometry (two builds per tick), then LOD and seams.
		const glm::vec3 camPos = m_editorCamera.position();
		for (int i = 0; i < 40; ++i)
		{
			TerrainSystem::updateTessellation(*m_editorWorld, contentManager(), r, camPos);
			LODSystem::update(*m_editorWorld, camPos);
			TerrainSystem::stitchSeams(*m_editorWorld, contentManager(), r);
		}
	}

	// HE_DUMP_TRAILDRAG=<frames> (Thema 328, the cost witness): a snow plough is dragged along the plateau, one
	// segment per frame at HE_DUMP_TRAILDRAGSPEED metres per frame (default 0.25, about 15 m/s at 60 fps), and every
	// frame runs what the scene tick runs for trails (TrailSystem::update, the terrain refinement, LOD, seams) and
	// then renders. HE_DUMP_TRAILDRAGOFF=1 runs the same frames without dragging (the idle baseline). The log line
	// is the per-frame time of each phase in ms (mean / p95 / max) and how many refined chunks were rebuilt.
	if (const char* td = std::getenv("HE_DUMP_TRAILDRAG"); td && *td && *td != '0' && m_editorWorld)
	{
		using Clock = std::chrono::steady_clock;
		const int frames = std::max(1, std::atoi(td));
		const char* sp = std::getenv("HE_DUMP_TRAILDRAGSPEED");
		const float speed = (sp && *sp) ? static_cast<float>(std::atof(sp)) : 0.25f;
		const bool idle = [] { const char* o = std::getenv("HE_DUMP_TRAILDRAGOFF"); return o && *o && *o != '0'; }();
		const glm::vec3 camPos = m_editorCamera.position();
		TrailSystem::Runtime& rt = TrailSystem::runtime(*m_editorWorld);
		const float x0 = 12.0f, z = camPos.z - 6.0f;
		// HE_DUMP_TRAILDRAGPRE=1: the whole track is stamped BEFORE the first frame (so the refined chunks are built once,
		// from the finished field) and the frames run idle: the picture to compare the dragged, updated-in-place one with.
		const bool pre = [] { const char* o = std::getenv("HE_DUMP_TRAILDRAGPRE"); return o && *o && *o != '0'; }();
		if (pre)
			for (int i = 0; i < frames; ++i)
			{
				const float xa = x0 + static_cast<float>(i) * speed;
				rt.field.plowCapsule(xa, z, xa + speed, z, 0.35f, 0.7f, 0.55f, 0.55f, HE::TrailSurface::Snow);
			}
		std::vector<double> tTrail, tTess, tLod, tStitch, tRender;
		const uint32_t builds0 = meshStreamCounters().tessBuilds.load();
		auto ms = [](Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
		for (int i = 0; i < frames; ++i)
		{
			if (!idle && !pre)
			{
				const float xa = x0 + static_cast<float>(i) * speed, xb = xa + speed;
				rt.field.plowCapsule(xa, z, xb, z, 0.35f, 0.7f, 0.55f, 0.55f, HE::TrailSurface::Snow);
			}
			const auto a = Clock::now();
			TrailSystem::update(*m_editorWorld, contentManager(), r, camPos, 1.0f / 60.0f, nullptr);
			const auto b = Clock::now();
			TerrainSystem::updateTessellation(*m_editorWorld, contentManager(), r, camPos);
			const auto b2 = Clock::now();
			LODSystem::update(*m_editorWorld, camPos);
			const auto b3 = Clock::now();
			TerrainSystem::stitchSeams(*m_editorWorld, contentManager(), r);
			const auto c = Clock::now();
			r->Render();
			const auto d = Clock::now();
			if (i >= 8)   // first frames: warm-up
			{
				tTrail.push_back(ms(a, b)); tTess.push_back(ms(b, b2)); tLod.push_back(ms(b2, b3));
				tStitch.push_back(ms(b3, c)); tRender.push_back(ms(c, d));
			}
		}
		// A fingerprint of what the frames ended with (the clipmap's pixels, every refined chunk's mesh and its seam copy):
		// a dragged track updated in place and the same track built at once must give the same numbers.
		{
			auto fnv = [](uint64_t h, const void* d, size_t n) {
				const uint8_t* p = static_cast<const uint8_t*>(d);
				for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ull; }
				return h;
			};
			uint64_t hc = 1469598103934665603ull;
			if (const TextureAsset* ct = contentManager().getTexture(rt.clipmap.textureId()))
				hc = fnv(hc, ct->data.data(), ct->data.size());
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_TRAILDRAG fingerprint clipmap %016llx", static_cast<unsigned long long>(hc));
			for (auto [ce, cc] : m_editorWorld->registry().view<TerrainChunkComponent>().each())
			{
				for (const HE::UUID& id : { cc.tessMeshId, cc.stitchMeshId })
				{
					const StaticMeshAsset* m = id != HE::UUID{} ? contentManager().getStaticMesh(id) : nullptr;
					if (!m || m->vertices.empty()) continue;
					uint64_t h = 1469598103934665603ull;
					h = fnv(h, m->vertices.data(), m->vertices.size() * 4);
					h = fnv(h, m->normals.data(), m->normals.size() * 4);
					HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_TRAILDRAG fingerprint chunk %u,%u %s %016llx (%zu verts)",
						cc.cx, cc.cz, id == cc.tessMeshId ? "refined" : "seams  ", static_cast<unsigned long long>(h), m->vertices.size() / 3);
				}
			}
		}
		auto stat = [](std::vector<double> v) {
			std::sort(v.begin(), v.end());
			double sum = 0.0; for (double x : v) sum += x;
			const double mean = v.empty() ? 0.0 : sum / static_cast<double>(v.size());
			return std::array<double, 3>{ mean, v.empty() ? 0.0 : v[static_cast<size_t>(static_cast<double>(v.size() - 1) * 0.95)], v.empty() ? 0.0 : v.back() };
		};
		const auto st = stat(tTrail), se = stat(tTess), sl = stat(tLod), ss = stat(tStitch), sr = stat(tRender);
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_TRAILDRAG %d frames, %s, %.2f m/frame, factor %d: "
			"trails %.3f/%.3f/%.3f ms, refine %.3f/%.3f/%.3f, lod %.3f/%.3f/%.3f, seams %.3f/%.3f/%.3f ms, render %.3f/%.3f/%.3f ms (mean/p95/max), "
			"%u refined chunk builds, %zu pages",
			frames, idle ? "idle (no drag)" : "dragging", speed,
			[&] { int f = 0; for (auto [e, tc] : m_editorWorld->registry().view<TerrainComponent>().each()) { f = tc.tessellationFactor; break; } return f; }(),
			st[0], st[1], st[2], se[0], se[1], se[2], sl[0], sl[1], sl[2], ss[0], ss[1], ss[2], sr[0], sr[1], sr[2],
			meshStreamCounters().tessBuilds.load() - builds0, rt.field.pageCount());
	}

	// HE_DUMP_MBYAWSTEP / HE_DUMP_MBPITCHSTEP (degrees): the motion-blur
	// witness. A headless dump has no camera history — every settle frame
	// sees the same pose, so the pass measures zero motion and copies the
	// image through. With a step set, the settle frames are rendered from a
	// pose turned back by that much and only the CAPTURED frame stands at the
	// real one: exactly one frame of camera motion, the way a turning camera
	// produces it. The oracle: MOTIONBLUR=0 and MOTIONBLUR=1 without a step
	// are md5-identical to the baseline; a yaw step streaks horizontally, a
	// pitch step vertically, on Metal and GL alike.
	auto mbEnvF = [](const char* k){ const char* v = std::getenv(k); return v && *v ? static_cast<float>(std::atof(v)) : 0.0f; };
	const float mbYawStep   = mbEnvF("HE_DUMP_MBYAWSTEP");
	const float mbPitchStep = mbEnvF("HE_DUMP_MBPITCHSTEP");
	const bool  mbSweep     = (mbYawStep != 0.0f || mbPitchStep != 0.0f);
	if (mbSweep)
	{
		auto poseFwd = [](float yaw, float pitch)
		{
			return glm::vec3(std::sin(yaw) * std::cos(pitch), std::sin(pitch),
			                 -std::cos(yaw) * std::cos(pitch));
		};
		const glm::vec3 eye   = m_editorCamera.position();
		const float     yaw   = m_editorCamera.yaw();
		const float     pitch = m_editorCamera.pitch();
		m_editorCamera.setOrientation(eye, poseFwd(yaw - glm::radians(mbYawStep),
		                                           pitch - glm::radians(mbPitchStep)));
		r->SetEditorCamera(m_editorCamera.makeOverride());
		for (int i = 0; i < settleFrames; ++i)
			r->Render();
		m_editorCamera.setOrientation(eye, poseFwd(yaw, pitch));
		r->SetEditorCamera(m_editorCamera.makeOverride());
		HE_LOG_INFO(Editor, "%s",
			("EditorApplication: HE_DUMP_MBYAWSTEP/MBPITCHSTEP turned the camera by "
			 + std::to_string(mbYawStep) + "/" + std::to_string(mbPitchStep)
			 + " deg for the captured frame").c_str());
		settleFrames = 1;
	}
	// HE_DUMP_PANYAW (degrees per frame) / HE_DUMP_PANMOVE (world units per frame
	// along the camera's right axis): a camera that keeps MOVING through every
	// settle frame, not the single step above — the GI shadow mask's temporal
	// pass has to hold its history over a steady pan, which one step cannot show
	// (Thema 134). Frame i of N stands (N-1-i) steps back, so the captured frame
	// is at the real pose and two captures with N and N+1 frames share the pose
	// and the last N frames of motion: their difference is the flicker of a
	// panning camera, the way f60/f61 is that of a still one.
	const float panYaw  = mbEnvF("HE_DUMP_PANYAW");
	const float panMove = mbEnvF("HE_DUMP_PANMOVE");
	if ((panYaw != 0.0f || panMove != 0.0f) && !mbSweep)
	{
		const glm::vec3 eye   = m_editorCamera.position();
		const float     yaw   = m_editorCamera.yaw();
		const float     pitch = m_editorCamera.pitch();
		const glm::vec3 right(std::cos(yaw), 0.0f, std::sin(yaw)); // fwd = (sin yaw, ·, -cos yaw)
		for (int i = 0; i < settleFrames; ++i)
		{
			const float back = static_cast<float>(settleFrames - 1 - i);
			const float y    = yaw - glm::radians(panYaw * back);
			m_editorCamera.setOrientation(eye - right * (panMove * back),
			                              glm::vec3(std::sin(y) * std::cos(pitch), std::sin(pitch),
			                                        -std::cos(y) * std::cos(pitch)));
			r->SetEditorCamera(m_editorCamera.makeOverride());
			r->Render();
		}
		HE_LOG_INFO(Editor, "%s",
			("EditorApplication: HE_DUMP_PANYAW/PANMOVE panned the camera by " + std::to_string(panYaw)
			 + " deg / " + std::to_string(panMove) + " units per frame over "
			 + std::to_string(settleFrames) + " frames").c_str());
		settleFrames = 0;
	}
	// HE_DUMP_UITEST=world with HE_DUMP_WORLDLIVE=1: the bars drop to a quarter
	// half way through the settle frames. The capture then shows a texture that
	// was replaced under the running renderer (replaceTexture + InvalidateTexture),
	// not the one registered before the first frame.
	if (std::getenv("HE_DUMP_WORLDLIVE") && s_worldPlateWitness && m_editorWorld)
	{
		for (int i = 0; i < settleFrames; ++i)
		{
			if (i == settleFrames / 2)
				for (auto [e, ww] : m_editorWorld->registry().view<WorldWidgetComponent>().each())
				{
					const HE::UIWidgetTree* tree = m_editorWorld->widgets().tree(ww.widgetId);
					if (!tree) continue;
					for (const auto& el : tree->elements)
						if (el->name == "Bar")
							m_editorWorld->widgets().setElementProp(ww.widgetId, el->id, "Value",
							                                        HE::UIPropValue::ofFloat(0.25f));
				}
			m_editorWorld->widgets().tick(1.0f / 60.0f);   // what a running game does between the two
			HE::updateWorldWidgetPlates(*m_editorWorld, contentManager(), r);
			r->Render();
		}
		settleFrames = 0;
	}
	// HE_DUMP_SKINTEST: the column's upper joint bends by the step every settle frame about the joint between its halves
	// (y 1.5), the captured frame at step x (frames - 1). The camera stands still: whatever moves in the velocity target
	// is the skin's own motion.
	if (const float skStep = mbEnvF("HE_DUMP_SKINTEST"); skStep != 0.0f && s_dumpSkinMesh != HE::UUID{} && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		for (int i = 0; i < settleFrames; ++i)
		{
			const glm::vec3 pivot(0.0f, 1.5f, 0.0f);
			const glm::mat4 bend = glm::translate(glm::mat4(1.0f), pivot)
			                     * glm::rotate(glm::mat4(1.0f), glm::radians(skStep * float(i)), glm::vec3(0, 0, 1))
			                     * glm::translate(glm::mat4(1.0f), -pivot);
			for (auto [e, smc] : reg.view<SkeletalMeshComponent>().each())
				if (smc.meshAssetId == s_dumpSkinMesh) { smc.boneMatrices = { glm::mat4(1.0f), bend }; smc.poseKey = 0; }
			r->Render();
		}
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_SKINTEST bent the column by %.2f deg per frame over %d frames",
		            skStep, settleFrames);
		settleFrames = 0;
	}
	// HE_DUMP_TODSTEP (day fraction, with HE_DUMP_SKYTEST): the OCCLUDER-motion
	// witness for the GI shadow mask's temporal clamp (Thema 131). Same shape
	// as the yaw step: the settle frames run with the sun at TOD - step and only
	// the end at the real TOD — one sudden step of sun motion, so every shadow
	// edge moves over a static receiver, the reprojection check passes,
	// and only the neighbourhood clamp keeps the old edge from ghosting.
	// Compare the capture against a static one at the same TOD. TWO frames run
	// at the real TOD by default, not one: until Thema 131 step 6, Vulkan's
	// runGi() extracted the scene before DrawScene() fed the extractor this
	// frame's day-night state, so the GI mask saw a sun change one frame late.
	// Since Thema 146 every Vulkan pass gets the sun from one setDayNight() at
	// the top of Render(); the second frame stays so captures remain comparable
	// with ones taken on older builds.
	// HE_DUMP_TODSTEPFRAMES=1 is the lag witness itself: only the captured frame
	// runs at the real TOD, so a pass that still extracts with the previous
	// frame's sun (CSM cascades with GI off, Thema 146) puts its shadows where
	// a static capture at TOD - step has them.
	if (const float todStep = mbEnvF("HE_DUMP_TODSTEP"); todStep != 0.0f && m_editorWorld)
	{
		const Entity envEntity = m_editorWorld->environmentEntity();
		if (auto* env = envEntity == entt::null
		                    ? nullptr : m_editorWorld->registry().try_get<EnvironmentComponent>(envEntity))
		{
			const float tod = env->timeOfDay;
			env->timeOfDay = tod - todStep;
			pushEnvironment(0.0f);
			for (int i = 0; i < settleFrames; ++i)
				r->Render();
			env->timeOfDay = tod;
			pushEnvironment(0.0f);
			int atTod = 2;
			if (const char* sf = std::getenv("HE_DUMP_TODSTEPFRAMES"); sf && *sf)
				atTod = std::clamp(std::atoi(sf), 1, 240);
			HE_LOG_INFO(Editor, "%s",
				("EditorApplication: HE_DUMP_TODSTEP moved the sun by " + std::to_string(todStep)
				 + " of a day for the last " + std::to_string(atTod) + " frame(s)").c_str());
			settleFrames = atTod;
		}
	}
	// HE_DUMP_QUALITYSWITCH="tex,mat[,shadowResolution]": a quality change DURING a run, the path
	// the automatic-quality governor and a script's Set Quality Level take in a game (a renderer
	// that already has its textures, samplers and shadow array built). The capture's own knobs
	// (HE_DUMP_TEXQUALITY / MATQUALITY / SHADOW) are the START state: the settle frames render
	// there, then the new values are pushed and a few more frames render before the capture. The
	// oracle: the frame must equal a plain run started at the NEW values (same camera, GI off).
	if (const char* sw = std::getenv("HE_DUMP_QUALITYSWITCH"); sw && *sw)
	{
		int tex = 2, mat = 2, res = 0;
		const int got = std::sscanf(sw, "%d,%d,%d", &tex, &mat, &res);
		if (got >= 2)
		{
			for (int i = 0; i < settleFrames; ++i)
				r->Render();
			IRenderer::QualitySettings qs = r->GetQualitySettings();
			qs.textureQuality  = std::clamp(tex, 0, 2);
			qs.materialQuality = std::clamp(mat, 0, 2);
			r->SetQualitySettings(qs);
			if (got >= 3 && res > 0)
			{
				IRenderer::ShadowSettings ss = projectShadowSettings();
				ss.resolution = res;
				r->SetShadowSettings(ss);
			}
			settleFrames = std::max(settleFrames, 4);
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_QUALITYSWITCH to texture %d, material %d%s after the first frames",
			            qs.textureQuality, qs.materialQuality, got >= 3 ? ", shadow resolution changed" : "");
		}
	}
	// HE_DUMP_PLAYCELLS=1 (with HE_DUMP_SKYTEST, e.g. CAMY=90 PITCH=-89): the witness
	// that Play streams a split scene's cells (Thema 164 step 2c). A 13 x 13 grid of
	// cubes, 10 m apart around the origin, is split into 40 m cells written to a temp
	// folder, so the scene keeps none of them; the frame of that base goes to
	// <dump>.edit.bmp. Then Play starts (its cells read from that folder), the play
	// runtime runs until the cells around the play camera are built (load within 30 m,
	// so the four squares at the origin and not the ring around them), and the dump's
	// own capture is the play frame. After it Play stops, and the log says whether
	// the cells went with it. Counts, not only pictures: cubes in the base, cells
	// built, cubes in the play world, cubes after Stop.
	bool playCellsWitness = false;
	if (const char* pc = std::getenv("HE_DUMP_PLAYCELLS"); pc && *pc && m_editorWorld && !m_isPlaying)
	{
		auto& reg = m_editorWorld->registry();
		for (int i = -6; i <= 6; ++i)
			for (int k = -6; k <= 6; ++k)
			{
				auto e = m_editorWorld->createEntity("PlayCellCube");
				TransformComponent tc;
				tc.position = glm::vec3(10.0f * float(i) + 5.0f, 1.0f, 10.0f * float(k) + 5.0f);
				tc.scale    = glm::vec3(3.0f);
				reg.emplace<TransformComponent>(e, tc);
				reg.emplace<MeshComponent>(e, MeshComponent{ HE::kDefaultCubeMeshId });
			}
		auto countCubes = [&] { size_t n = 0; for (auto e : reg.view<MeshComponent>()) { (void)e; ++n; } return n; };
		const size_t authored = countCubes();
		const std::filesystem::path cellRoot = std::filesystem::temp_directory_path() / "he_dump_playcells";
		std::error_code ec;
		std::filesystem::remove_all(cellRoot, ec);
		HE::CellSplitOptions o;
		o.cellSize     = 40.0f;
		o.loadRadius   = 30.0f;
		o.unloadRadius = 40.0f;
		o.lookaheadSec = 0.0f;
		o.dir          = "PlayCells.cells";
		const HE::CellSplitResult split = HE::splitWorldIntoCells(*m_editorWorld, o,
			[&](const std::string& path, const std::string& text)
			{
				std::filesystem::create_directories((cellRoot / path).parent_path(), ec);
				std::ofstream out(cellRoot / path, std::ios::binary | std::ios::trunc);
				out << text;
				return static_cast<bool>(out);
			});
		const size_t inBase = countCubes();
		for (int i = 0; i < settleFrames; ++i) r->Render();
		std::vector<uint8_t> editRgba;
		uint32_t ew = 0, eh = 0;
		const std::string editPath = m_dumpPath + ".edit.bmp";
		const bool editOk = r->CaptureViewport(editRgba, ew, eh) && ew > 0 && eh > 0 &&
		                    writeBMP(editPath, editRgba, ew, eh);

		setPlayMode(true);
		const bool played = m_isPlaying && m_playCells;
		size_t built = 0, wanted = 0;
		double ms = 0.0;
		if (played)
		{
			// The same session, its cells read from the witness folder instead of a project.
			m_playCells->begin([this] { return m_physicsWorld.get(); }, cellRoot);
			glm::dvec3 eye(0.0);
			HE::CellRuntime::cameraAnchor(*m_editorWorld, eye);
			const auto t0 = std::chrono::steady_clock::now();
			const auto until = t0 + std::chrono::seconds(20);
			while (std::chrono::steady_clock::now() < until)
			{
				m_playCells->update(*m_editorWorld, 1.0f / 60.0f);
				contentManager().pollAsyncResults(16, 2.0);
				const HE::CellStreamer& cs = m_playCells->runtime().streamer();
				wanted = 0;
				for (const auto& v : cs.manifest().around(eye, cs.manifest().loadRadius))
					if (v.reach == HE::CellManifest::View::Reach::Load) ++wanted;
				const auto& st = cs.stats();
				if (st.loaded >= wanted && st.inFlight == 0 && st.ready == 0 && st.building == 0) break;
				std::this_thread::sleep_for(std::chrono::milliseconds(2));
			}
			ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
			built = m_playCells->runtime().streamer().stats().loaded;
		}
		playCellsWitness = played;
		char line[512];
		std::snprintf(line, sizeof line,
			"EditorApplication: HE_DUMP_PLAYCELLS %zu cubes authored, split into %zu cells (%s), %zu left in "
			"the base; edit frame %s → %s; play %s, %zu of %zu wanted cells built in %.0f ms, %zu cubes in "
			"the play world",
			authored, split.cells.size(), split.error.empty() ? "ok" : split.error.c_str(), inBase,
			editOk ? "written" : "NOT written", editPath.c_str(), played ? "started" : "did NOT start",
			built, wanted, ms, countCubes());
		HE_LOG_INFO(Editor, "%s", line);
	}
	// HE_DUMP_GIREFIT (with HE_DUMP_LANDSCAPELAYERS + HE_DUMP_GI): the DDGI
	// probe-grid refit witness. Halfway through the settle frames a second
	// landscape appears beside the first, so the scene box leaves the fitted
	// grid and the backend must refit and recreate its probe atlases mid-run
	// (GIProbeGrid.h) — the log shows "GI probe grid" twice, the capture still
	// shows the first landscape lit, and Vulkan validation / the D3D12 debug
	// layer stay quiet.
	const char* giRefit = std::getenv("HE_DUMP_GIREFIT");
	const bool  giRefitWitness = giRefit && *giRefit && s_layerMatId != HE::UUID{};
	// HE_DUMP_LAYERREPAINT=mid: the brush-stroke path on a weightmap the backend
	// has ALREADY drawn with — replaceTexture + InvalidateTexture must make it
	// drop its cached view and resolve the new texels. A green disc appears at
	// (30, -25) in the capture; a stale cache keeps the red field there.
	const char* repaintMid = std::getenv("HE_DUMP_LAYERREPAINT");
	const bool  repaintMidWitness = repaintMid && std::string(repaintMid) == "mid" && m_editorWorld;
	// HE_DUMP_RAWTEST=1 (with HE_DUMP_AUTOLAND=rawconst): the oracle of EditorCameraOverride::rawOutput. The
	// landscape is an unlit constant (0.2, 0.4, 0.6); a raw orthographic capture from above has to give 51 102 153
	// in every pixel, and the ordinary capture of the same view does not (tonemap).
	if (const char* rt = std::getenv("HE_DUMP_RAWTEST"); rt && *rt && *rt != '0' && r)
	{
		for (int pass = 0; pass < 3; ++pass)
		{
			EditorCameraOverride cam;
			cam.active = true; cam.orthographic = true; cam.rawOutput = (pass >= 1); cam.rawSrgb = (pass == 2);
			cam.editorIcons = false;
			cam.orthoHalfHeight = 20.0f;
			cam.position = glm::vec3(-40.0f, 450.0f, 0.0f);
			cam.view = glm::lookAt(cam.position, cam.position + glm::vec3(0, -1, 0), glm::vec3(0, 0, -1));
			cam.farPlane = 300.0f;
			std::vector<uint8_t> img;
			const bool ok = r->RenderSceneImage(cam, 64, 64, img) && img.size() == 64u * 64u * 4u;
			unsigned lo[3] = { 255, 255, 255 }, hi[3] = { 0, 0, 0 };
			for (size_t i = 0; ok && i < 64u * 64u; ++i)
				for (int c = 0; c < 3; ++c)
				{
					lo[c] = std::min<unsigned>(lo[c], img[i * 4 + size_t(c)]);
					hi[c] = std::max<unsigned>(hi[c], img[i * 4 + size_t(c)]);
				}
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RAWTEST %s: %s r %u..%u g %u..%u b %u..%u (expected %s)",
			            pass == 0 ? "ordinary" : pass == 1 ? "raw" : "raw sRGB", ok ? "ok" : "FAILED",
			            lo[0], hi[0], lo[1], hi[1], lo[2], hi[2],
			            pass == 2 ? "124 169 203 (the sRGB curve of 0.2 0.4 0.6)" : "51 102 153 when raw");
		}
	}
	// HE_DUMP_HLODBAKE=<side>[,<cx>,<cz>] (Thema 228): the far-landscape bake on the first landscape of the
	// scene (the HE_DUMP_AUTOLAND witness), one chunk, written as <dump>.hlod_<view>.bmp (albedo, normal,
	// surface). The log has the timing and the mean colour of each picture.
	// HE_DUMP_RVTTEST_LIT (Thema 333 step 3d): what the HLODBAKE block leaves for the live-world comparison after it.
	struct { bool ready = false; HE::UUID consumer; } rvtLive;
	if (const char* hb = std::getenv("HE_DUMP_HLODBAKE"); hb && *hb && m_editorWorld && r)
	{
		unsigned side = 64, bcx = 0, bcz = 0;
		(void)std::sscanf(hb, "%u,%u,%u", &side, &bcx, &bcz);
		entt::entity land = entt::null;
		for (auto [e, tc] : m_editorWorld->registry().view<TerrainComponent>().each())
			if (!m_editorWorld->registry().all_of<TerrainChunkComponent>(e)) { land = e; break; }
		std::string why;
		HE::landscape::HlodBaker baker(*m_editorWorld, contentManager(), *r);
		const auto t0 = std::chrono::steady_clock::now();
		if (land == entt::null || !baker.begin(land, &why))
			HE_LOG_WARN(Editor, "EditorApplication: HE_DUMP_HLODBAKE: begin failed (%s)", why.c_str());
		else
		{
			const auto t1 = std::chrono::steady_clock::now();
			HE::landscape::HlodChunkImages img;
			const bool ok = baker.bake(bcx, bcz, side, 2, img);
			const auto t2 = std::chrono::steady_clock::now();
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_HLODBAKE %s: %ux%u chunks, chunk %u,%u at %u px, begin %.0f ms, bake %.0f ms",
			            ok ? "ok" : "FAILED", baker.chunksPerSide(), baker.chunksPerSide(), bcx, bcz, side,
			            std::chrono::duration<double, std::milli>(t1 - t0).count(),
			            std::chrono::duration<double, std::milli>(t2 - t1).count());
			if (ok)
			{
				const std::vector<uint8_t>* views[3] = { &img.albedo, &img.normal, &img.surface };
				const char* names[3] = { "albedo", "normal", "surface" };
				for (int v = 0; v < 3; ++v)
				{
					double mean[3] = { 0, 0, 0 };
					const size_t n = static_cast<size_t>(img.side) * img.side;
					for (size_t i = 0; i < n; ++i)
						for (int c = 0; c < 3; ++c) mean[c] += (*views[v])[i * 4 + static_cast<size_t>(c)];
					HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_HLODBAKE %s mean rgb %.1f %.1f %.1f", names[v],
					            mean[0] / double(n), mean[1] / double(n), mean[2] / double(n));
					writeBMP(m_dumpPath + ".hlod_" + names[v] + ".bmp", *views[v], img.side, img.side);
				}
			}
			// HE_DUMP_HLODMOSAIC=1: every chunk at `side`, stitched, against the whole landscape in one picture of the
			// same size. The two come from the same renderer and camera maths, so what differs is exactly the
			// placement and orientation of the chunk rectangles and the seams between them.
			if (const char* hm = std::getenv("HE_DUMP_HLODMOSAIC"); hm && *hm && *hm != '0' && ok)
			{
				const uint32_t cps = baker.chunksPerSide();
				const uint32_t full = cps * side;
				HE::landscape::HlodChunkRect first, last, whole;
				baker.chunkRect(0, 0, first);
				baker.chunkRect(cps - 1, cps - 1, last);
				whole.min  = first.min;
				whole.size = glm::vec2(last.min.x + last.size.x - first.min.x, last.min.y + last.size.y - first.min.y);
				HE::landscape::HlodChunkImages ref;
				const bool refOk = baker.bakeRect(whole, full, 2, ref);
				std::vector<uint8_t> mosaic[3];
				for (auto& m : mosaic) m.assign(static_cast<size_t>(full) * full * 4, 0);
				bool allOk = refOk;
				for (uint32_t cz = 0; cz < cps && allOk; ++cz)
					for (uint32_t cx = 0; cx < cps && allOk; ++cx)
					{
						HE::landscape::HlodChunkImages t;
						allOk = baker.bake(cx, cz, side, 2, t);
						if (!allOk) break;
						const std::vector<uint8_t>* src[3] = { &t.albedo, &t.normal, &t.surface };
						for (int v = 0; v < 3; ++v)
							for (uint32_t y = 0; y < side; ++y)
								std::copy_n(&(*src[v])[static_cast<size_t>(y) * side * 4], static_cast<size_t>(side) * 4,
								            &mosaic[v][(static_cast<size_t>(cz * side + y) * full + cx * side) * 4]);
					}
				if (!allOk)
					HE_LOG_WARN(Editor, "EditorApplication: HE_DUMP_HLODMOSAIC: a bake failed");
				else
				{
					const std::vector<uint8_t>* refv[3] = { &ref.albedo, &ref.normal, &ref.surface };
					const char* names[3] = { "albedo", "normal", "surface" };
					for (int v = 0; v < 3; ++v)
					{
						double sum = 0; unsigned mx = 0;
						for (size_t i = 0; i < mosaic[v].size(); ++i)
						{
							if (i % 4 == 3) continue;
							const unsigned d = static_cast<unsigned>(std::abs(int(mosaic[v][i]) - int((*refv[v])[i])));
							sum += d; mx = std::max(mx, d);
						}
						HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_HLODMOSAIC %s %ux%u: mean |mosaic - whole| %.3f /255, max %u",
						            names[v], full, full, sum / double(mosaic[v].size() / 4 * 3), mx);
						writeBMP(m_dumpPath + ".hlod_mosaic_" + names[v] + ".bmp", mosaic[v], full, full);
						writeBMP(m_dumpPath + ".hlod_whole_" + names[v] + ".bmp", *refv[v], full, full);
					}
				}
			}

			// HE_DUMP_RVTTEST=1 (Thema 333, step 2): the page producer against the readback path. Pages around the camera are
			// painted into the renderer's RVT pool; each slice must equal bakeRect() of the same rectangle and size byte for
			// byte (same renderer, same camera maths: what differs is only the GPU copy), a page's border texels must equal the
			// neighbour's payload texels (same world positions, so the texel grid and the Y flip agree), and a second update
			// with the camera where it was must ask for nothing.
			if (const char* rv = std::getenv("HE_DUMP_RVTTEST"); rv && *rv && *rv != '0' && ok)
			{
				using namespace HE::rvt;
				const uint32_t cps = baker.chunksPerSide();
				HE::landscape::HlodChunkRect first, last;
				baker.chunkRect(0, 0, first);
				baker.chunkRect(cps - 1, cps - 1, last);
				VolumeDesc vd;
				vd.origin = first.min;
				vd.sizeM  = last.min.x + last.size.x - first.min.x;
				vd.finestMetersPerTexel = vd.sizeM / (4.0f * float(vd.pageSize));   // 4 x 4 pages at mip 0
				if (const char* tx = std::getenv("HE_DUMP_RVTTEST_TEXEL"); tx && *tx)   // metres per texel at mip 0, e.g. 0.25 (32 m pages)
					vd.finestMetersPerTexel = std::max(0.01f, static_cast<float>(std::atof(tx)));
				RvtManager mgr(64, 64, 2);
				const uint16_t vol = mgr.addVolume(vd);
				const uint32_t px = static_cast<uint32_t>(mgr.layout(vol).physicalPageSize());
				if (!r->CreateRvtPool(512, px))
					HE_LOG_WARN(Editor, "EditorApplication: HE_DUMP_RVTTEST: CreateRvtPool failed on this backend");
				else
				{
					ViewDesc view;
					view.cameraXZ    = vd.origin + glm::vec2(vd.sizeM * 0.5f);
					view.nearRadiusM = mgr.layout(vol).pageMeters(0) * 0.6f;
					mgr.beginFrame();
					const auto pages = mgr.update(vol, view);
					const auto t0r = std::chrono::steady_clock::now();
					const uint32_t painted = paintPages(baker, pages, px);
					const auto t1r = std::chrono::steady_clock::now();
					HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTTEST: %zu pages asked, %u painted, %.1f ms (%.1f ms/page), %u px pages",
					            pages.size(), painted, std::chrono::duration<double, std::milli>(t1r - t0r).count(),
					            pages.empty() ? 0.0 : std::chrono::duration<double, std::milli>(t1r - t0r).count() / double(pages.size()), px);

					// 1) slice == readback path
					unsigned checked = 0, exact = 0, worst = 0;
					for (const PageRender& pr : pages)
					{
						HE::landscape::HlodChunkRect rect; rect.min = pr.rectMin; rect.size = pr.rectMax - pr.rectMin;
						HE::landscape::HlodChunkImages ref;
						if (!baker.bakeRect(rect, px, 1, ref)) continue;
						const std::vector<uint8_t>* want[3] = { &ref.albedo, &ref.normal, &ref.surface };
						for (int layer = 0; layer < 3; ++layer)
						{
							std::vector<uint8_t> got;
							if (!r->ReadbackRvtSlot(layer, pr.slot, got) || got.size() != want[layer]->size()) continue;
							unsigned d = 0;
							const uint32_t keep = r->RvtLayerChannels(layer);   // a packed layer holds fewer channels: compare those
							for (size_t i = 0; i < got.size(); ++i)
								if ((keep >> (i % 4)) & 1u)
									d = std::max(d, static_cast<unsigned>(std::abs(int(got[i]) - int((*want[layer])[i]))));
							++checked; exact += d == 0 ? 1u : 0u; worst = std::max(worst, d);
						}
					}
					HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTTEST slice vs readback: %u of %u slices byte-identical, worst difference %u /255",
					            exact, checked, worst);

					// 1b) the same pages inside an RVT bracket (one page set kept across the calls, the live viewport given back
					// once): byte-identical to the per-call path above. They are painted into slots +100 (empty until now), so a
					// bracket that painted nothing cannot pass by leaving the old pages in place.
					{
						std::vector<std::vector<uint8_t>> before;
						for (const PageRender& pr : pages)
							for (int layer = 0; layer < 3; ++layer)
							{
								std::vector<uint8_t> g;
								r->ReadbackRvtSlot(layer, pr.slot, g);
								before.push_back(std::move(g));
							}
						std::vector<PageRender> moved = pages;
						for (PageRender& pr : moved) pr.slot += 100;
						const auto b0 = std::chrono::steady_clock::now();
						r->BeginRvtPages(px);
						const uint32_t again = paintPages(baker, moved, px);
						r->EndRvtPages();
						const auto b1 = std::chrono::steady_clock::now();
						unsigned n = 0, same = 0, differ = 0, blank = 0;
						for (size_t k = 0; k < pages.size(); ++k)
							for (int layer = 0; layer < 3; ++layer)
							{
								std::vector<uint8_t> g;
								if (!r->ReadbackRvtSlot(layer, moved[k].slot, g)) continue;
								const std::vector<uint8_t>& w = before[k * 3 + size_t(layer)];
								++n;
								if (g == w) ++same; else ++differ;
								if (std::all_of(g.begin(), g.end(), [](uint8_t v) { return v == 0; })) ++blank;
							}
						HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTTEST bracket: %u pages in %.1f ms (%.1f ms/page; per call above %.1f), %u of %u slices byte-identical to the per-call path, %u differ, %u blank",
						            again, std::chrono::duration<double, std::milli>(b1 - b0).count(),
						            moved.empty() ? 0.0 : std::chrono::duration<double, std::milli>(b1 - b0).count() / double(moved.size()),
						            pages.empty() ? 0.0 : std::chrono::duration<double, std::milli>(t1r - t0r).count() / double(pages.size()),
						            same, n, differ, blank);
					}

					// 2) border == neighbour's payload: page (x,y) texel columns 128..135 are page (x+1,y) columns 0..7
					for (const PageRender& a : pages)
					{
						if (a.key.mip != 0) continue;
						for (const PageRender& b : pages)
						{
							if (b.key.mip != 0 || b.key.y != a.key.y || b.key.x != a.key.x + 1) continue;
							const uint32_t ps = static_cast<uint32_t>(vd.pageSize);
							for (int layer = 0; layer < 2; ++layer)
							{
								std::vector<uint8_t> ga, gb;
								if (!r->ReadbackRvtSlot(layer, a.slot, ga) || !r->ReadbackRvtSlot(layer, b.slot, gb)) continue;
								double sum = 0; unsigned mx = 0, n = 0;
								for (uint32_t y = 0; y < px; ++y)
									for (uint32_t i = ps; i < px; ++i)
										for (int c = 0; c < 3; ++c)
										{
											const unsigned d = static_cast<unsigned>(std::abs(
												int(ga[(size_t(y) * px + i) * 4 + size_t(c)]) - int(gb[(size_t(y) * px + (i - ps)) * 4 + size_t(c)])));
											sum += d; mx = std::max(mx, d); ++n;
										}
								HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTTEST border seam page(%u,%u)|(%u,%u) layer %d: mean %.3f /255, max %u",
								            a.key.x, a.key.y, b.key.x, b.key.y, layer, n ? sum / double(n) : 0.0, mx);
							}
							break;
						}
					}

					// 3) nothing changed: nothing to paint
					mgr.beginFrame();
					const size_t again = mgr.update(vol, view).size();
					HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTTEST second update: %zu pages (expected 0)", again);

					// 3b) the page table the landscape shader reads: upload every mip, read it back, compare entry for entry
					{
						std::vector<std::vector<uint32_t>> up, back;
						for (int m = 0; m < mgr.layout(vol).mipCount(); ++m) up.push_back(mgr.pageTable(vol, m));
						const HE::UUID tableKey{ 1, 1 };                 // any key: one table, read back under the same name
						const bool upOk = r->SetRvtPageTable(tableKey, up);
						const bool rbOk = upOk && r->ReadbackRvtPageTable(tableKey, back);
						size_t entries = 0, wrong = 0, valid = 0;
						if (rbOk && back.size() == up.size())
							for (size_t m = 0; m < up.size(); ++m)
								for (size_t i = 0; i < up[m].size() && i < back[m].size(); ++i)
								{
									++entries; wrong += up[m][i] != back[m][i] ? 1u : 0u; valid += up[m][i] != HE::rvt::kPageTableInvalid ? 1u : 0u;
								}
						HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTTEST page table: upload %s, readback %s, %zu mips, %zu entries (%zu valid), %zu differ",
						            upOk ? "ok" : "FAILED", rbOk ? "ok" : "FAILED", up.size(), entries, valid, wrong);
					}
					{
						std::vector<uint8_t> dbg;
						if (!pages.empty() && r->ReadbackRvtSlot(0, pages.front().slot, dbg))
							writeBMP(m_dumpPath + ".rvt_page0.bmp", dbg, px, px);
					}

					// 4) position test (analytic): the three views are replaced by an unlit material whose colour is
					// fract(worldPos * 1/period) and every texel of a page is compared with that value computed on the CPU at
					// the texel's centre, rectMin + (i + 0.5) * texelM, row 0 = the min-Z edge. A flipped axis, the D3D Y flip,
					// a half-texel offset or a misplaced border all show up as errors of many /255 (period 8 m, texel 0.5 m:
					// one texel is 16/255, half a texel 8/255). R holds x, B holds z (G would be the terrain height).
					{
						constexpr float kPeriod = 8.0f;
						HE::MaterialGraph g;
						const int out = g.addNode(HE::MatNodeType::Output);
						const int wp  = g.addNode(HE::MatNodeType::WorldPos);
						const int sc  = g.addNode(HE::MatNodeType::ConstFloat);
						const int mul = g.addNode(HE::MatNodeType::Multiply);
						const int fr  = g.addNode(HE::MatNodeType::Fract);
						g.findNode(out)->p[0] = 0.0f;                    // unlit
						g.findNode(sc)->p[0]  = 1.0f / kPeriod;
						g.connect(wp, 0, mul, 0);
						g.connect(sc, 0, mul, 1);
						g.connect(mul, 0, fr, 0);
						g.connect(fr, 0, out, HE::kMatOutputBaseColorPin);
						MaterialAsset am;
						am.type = HE::AssetType::Material;
						am.name = "RvtPositionWitness";
						am.nodeGraphJson = HE::materialGraphToJson(g);
						const HE::UUID mid = contentManager().registerMaterial(std::move(am));
						contentManager().regenerateMaterialFromGraph(mid);
						HE::UUID saved[3], mats[3] = { mid, mid, mid };
						baker.viewMaterials(saved);
						baker.setViewMaterials(mats);

						RvtManager pm(64, 64, 0);   // every mip of the volume fits one update, mip 0 included
						VolumeDesc pd = vd;
						pd.finestMetersPerTexel = 0.5f;                   // an exact binary fraction: the texel centres are exact in float
						const uint16_t pv = pm.addVolume(pd);
						const uint32_t ppx = static_cast<uint32_t>(pm.layout(pv).physicalPageSize());
						if (ppx != px) r->CreateRvtPool(8, ppx);
						ViewDesc pview;
						pview.cameraXZ = vd.origin + glm::vec2(vd.sizeM * 0.5f);
						pview.nearRadiusM = 1.0f;
						pm.beginFrame();
						std::vector<PageRender> ppages = pm.update(pv, pview);
						ppages.erase(std::remove_if(ppages.begin(), ppages.end(), [](const PageRender& pr) { return pr.key.mip != 0; }), ppages.end());
						paintPages(baker, ppages, ppx);
						const float tm = pm.layout(pv).texelMeters(0);
						const auto srgbEnc = [](float v) { return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f; };
						const std::string fault = [] { const char* f = std::getenv("HE_DUMP_RVTTEST_FAULT"); return f ? std::string(f) : std::string(); }();
						const auto circ = [](float a, float b) { float d = std::fabs(a - b); return std::min(d, 1.0f - d); };
						for (int layer = 0; layer < 3; ++layer)
						{
							unsigned n = 0, bad = 0, worst = 0, skipped = 0;
							for (const PageRender& pr : ppages)
							{
								std::vector<uint8_t> got;
								if (!r->ReadbackRvtSlot(layer, pr.slot, got)) continue;
								// HE_DUMP_RVTTEST_SLICES=<dir>: every position page as a PPM (a look at what a backend drew, when the numbers are wrong).
								if (const char* sd = std::getenv("HE_DUMP_RVTTEST_SLICES"); sd && *sd)
								{
									char name[512];
									std::snprintf(name, sizeof(name), "%s/pos_l%d_slot%u.ppm", sd, layer, pr.slot);
									if (FILE* f = std::fopen(name, "wb"))
									{
										std::fprintf(f, "P6\n%u %u\n255\n", ppx, ppx);
										for (size_t k = 0; k < size_t(ppx) * ppx; ++k) std::fwrite(&got[k * 4], 1, 3, f);
										std::fclose(f);
									}
								}
								for (uint32_t j = 0; j < ppx; ++j)
									for (uint32_t i = 0; i < ppx; ++i)
									{
										// HE_DUMP_RVTTEST_FAULT=half|flipz|swapxz: the negative control, the expectation itself made wrong on purpose
										// (the test must then report errors, or it would not see a real half-texel / flip / swap).
										float wx = pr.rectMin.x + (float(i) + 0.5f) * tm, wz = pr.rectMin.y + (float(j) + 0.5f) * tm;
										if (fault == "half") wx += 0.5f * tm;
										else if (fault == "flipz") wz = pr.rectMin.y + (float(ppx - 1 - j) + 0.5f) * tm;
										else if (fault == "swapxz") std::swap(wx, wz);
										if (wx < vd.origin.x + 0.5f || wz < vd.origin.y + 0.5f ||
										    wx > vd.origin.x + vd.sizeM - 0.5f || wz > vd.origin.y + vd.sizeM - 0.5f) { ++skipped; continue; }   // outside the landscape
										float ex = wx / kPeriod, ez = wz / kPeriod;
										ex -= std::floor(ex); ez -= std::floor(ez);
										if (layer == 0) { ex = srgbEnc(ex); ez = srgbEnc(ez); }
										const uint8_t* px4 = &got[(size_t(j) * ppx + i) * 4];
										// 8 bit of the value; right at the wrap (0 / 1) the neighbouring texel decides, so compare circularly
										const float gx = float(px4[0]) / 255.0f, gz = float(px4[2]) / 255.0f;
										// A layer that keeps no blue (the packed surface: R and G) cannot show z; x still checks the columns.
										const bool hasZ = (r->RvtLayerChannels(layer) & 4u) != 0;
										const unsigned d = static_cast<unsigned>(std::lround((hasZ ? std::max(circ(gx, ex), circ(gz, ez)) : circ(gx, ex)) * 255.0f));
										++n; worst = std::max(worst, d); bad += d > 3 ? 1u : 0u;
									}
							}
							HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTTEST position layer %d: %u texels on %zu pages, %u wrong by > 3/255, worst %u /255 (%u outside the landscape skipped)",
							            layer, n, ppages.size(), bad, worst, skipped);
						}
						baker.setViewMaterials(saved);
					}

					// 6) the consumer (Thema 333 step 3c): the landscape drawn from the page pool through the RvtSample node.
					// Every page of a volume is painted with an analytic ramp, (u, v, 0) = ((x - ox) / ext, (z - oz) / ext, 0), in all
					// three layers. A ramp is linear, so bilinear filtering of it is EXACT at any mip: the consumer must reproduce
					// it at every pixel (within 8-bit rounding), through the page table, the effective-mip page cell, the border
					// and the page seams. Two cases: every page resident (mip 0 is read), and only the top page resident (the
					// table sends every lookup to a coarser page: the effective-mip math is the likeliest bug). Layers: 2 =
					// (AO, roughness) carries u and v; 0 = the sRGB Load path; 1 = the normal, normalize(2 * (u, v, 0) - 1).
					{
						using HE::MatNodeType;
						const std::string cfault = [] { const char* f = std::getenv("HE_DUMP_RVTTEST_FAULT"); return f ? std::string(f) : std::string(); }();
						RvtManager cm(512, 512, 1);
						VolumeDesc cd = vd;
						cd.finestMetersPerTexel = 0.5f;
						const uint16_t cvol = cm.addVolume(cd);
						const VolumeLayout& cl = cm.layout(cvol);
						const uint32_t cpx = static_cast<uint32_t>(cl.physicalPageSize());
						const float ext = cl.extentM();
						if (cpx != px) r->CreateRvtPool(512, cpx);

						// the ramp view material: (u, 0, v) = WorldPos * K + C, then (u, v, 0)
						HE::MaterialGraph rg;
						{
							const int out = rg.addNode(MatNodeType::Output);
							const int wp  = rg.addNode(MatNodeType::WorldPos);
							const int kk  = rg.addNode(MatNodeType::ConstColor);
							const int cc  = rg.addNode(MatNodeType::ConstColor);
							const int mul = rg.addNode(MatNodeType::Multiply);
							const int add = rg.addNode(MatNodeType::Add);
							const int spl = rg.addNode(MatNodeType::SplitRGBA);
							const int zer = rg.addNode(MatNodeType::ConstFloat);
							const int c3  = rg.addNode(MatNodeType::Combine3);
							rg.findNode(out)->p[0] = 0.0f;
							rg.findNode(kk)->p[0] = 1.0f / ext; rg.findNode(kk)->p[1] = 0.0f; rg.findNode(kk)->p[2] = 1.0f / ext;
							rg.findNode(cc)->p[0] = -cd.origin.x / ext; rg.findNode(cc)->p[1] = 0.0f; rg.findNode(cc)->p[2] = -cd.origin.y / ext;
							rg.findNode(zer)->p[0] = 0.0f;
							rg.connect(wp, 0, mul, 0); rg.connect(kk, 0, mul, 1);
							rg.connect(mul, 0, add, 0); rg.connect(cc, 0, add, 1);
							rg.connect(add, 0, spl, 0);
							rg.connect(spl, 0, c3, 0); rg.connect(spl, 2, c3, 1); rg.connect(zer, 0, c3, 2);
							rg.connect(c3, 0, out, HE::kMatOutputBaseColorPin);
						}
						MaterialAsset ram;
						ram.type = HE::AssetType::Material;
						ram.name = "RvtRampWitness";
						ram.nodeGraphJson = HE::materialGraphToJson(rg);
						const HE::UUID rampId = contentManager().registerMaterial(std::move(ram));
						contentManager().regenerateMaterialFromGraph(rampId);

						// the consumers: kind 0 -> (AO, roughness, valid), 1 -> base colour, 2 -> normal * 0.5 + 0.5
						HE::UUID consumer[3];
						for (int kind = 0; kind < 3; ++kind)
						{
							HE::MaterialGraph g;
							const int out = g.addNode(MatNodeType::Output);
							const int pa  = g.addNode(MatNodeType::ParamVec4); g.findNode(pa)->s = "RvtVolumeA";
							const int pb  = g.addNode(MatNodeType::ParamVec4); g.findNode(pb)->s = "RvtVolumeB";
							const int rv  = g.addNode(MatNodeType::RvtSample);
							g.findNode(out)->p[0] = 0.0f;
							g.findNode(pa)->p[0] = cd.origin.x; g.findNode(pa)->p[1] = cd.origin.y;
							g.findNode(pa)->p[2] = ext;         g.findNode(pa)->p[3] = cl.texelMeters(0);
							g.findNode(pb)->p[0] = float(cd.pageSize); g.findNode(pb)->p[1] = float(cd.border);
							g.findNode(pb)->p[2] = float(cl.pagesPerSide(0)); g.findNode(pb)->p[3] = float(cl.mipCount());
							g.connect(pa, 0, rv, 0); g.connect(pb, 0, rv, 1);
							if (kind == 0)
							{
								const int c3 = g.addNode(MatNodeType::Combine3);
								g.connect(rv, 2, c3, 0); g.connect(rv, 3, c3, 1); g.connect(rv, 4, c3, 2);
								g.connect(c3, 0, out, HE::kMatOutputBaseColorPin);
							}
							else if (kind == 1)
								g.connect(rv, 0, out, HE::kMatOutputBaseColorPin);
							else
							{
								const int h = g.addNode(MatNodeType::ConstFloat); g.findNode(h)->p[0] = 0.5f;
								const int m = g.addNode(MatNodeType::Multiply);
								const int a = g.addNode(MatNodeType::Add);
								g.connect(rv, 1, m, 0); g.connect(h, 0, m, 1); g.connect(m, 0, a, 0); g.connect(h, 0, a, 1);
								g.connect(a, 0, out, HE::kMatOutputBaseColorPin);
							}
							MaterialAsset ca;
							ca.type = HE::AssetType::Material;
							ca.name = "RvtConsumerWitness" + std::to_string(kind);
							ca.nodeGraphJson = HE::materialGraphToJson(g);
							consumer[kind] = contentManager().registerMaterial(std::move(ca));
							contentManager().regenerateMaterialFromGraph(consumer[kind]);
						}

						// the fine pattern for the third case: fract(worldPos / 8 m), 16 texels per period at 0.5 m. A ramp is blind to
						// a sub-texel shift (half a texel moves it by < 1/255); this one moves 8/255 for it.
						HE::MaterialGraph fg;
						{
							const int out = fg.addNode(MatNodeType::Output);
							const int wp  = fg.addNode(MatNodeType::WorldPos);
							const int sc  = fg.addNode(MatNodeType::ConstFloat);
							const int mul = fg.addNode(MatNodeType::Multiply);
							const int fr  = fg.addNode(MatNodeType::Fract);
							fg.findNode(out)->p[0] = 0.0f;
							fg.findNode(sc)->p[0] = 1.0f / 8.0f;
							fg.connect(wp, 0, mul, 0); fg.connect(sc, 0, mul, 1); fg.connect(mul, 0, fr, 0);
							fg.connect(fr, 0, out, HE::kMatOutputBaseColorPin);
						}
						MaterialAsset fma;
						fma.type = HE::AssetType::Material;
						fma.name = "RvtFineWitness";
						fma.nodeGraphJson = HE::materialGraphToJson(fg);
						const HE::UUID fineId = contentManager().registerMaterial(std::move(fma));
						contentManager().regenerateMaterialFromGraph(fineId);

						HE::UUID savedC[3], rampMats[3] = { rampId, rampId, rampId }, fineMats[3] = { fineId, fineId, fineId };
						baker.viewMaterials(savedC);

						// the picture: the central part of the landscape, 0.5 m per pixel, at most 1024 px
						const float shotM = std::min(cd.sizeM, 512.0f);
						const uint32_t shotPx = static_cast<uint32_t>(shotM / 0.5f);
						HE::landscape::HlodChunkRect shot;
						shot.size = glm::vec2(shotM);
						shot.min  = cd.origin + glm::vec2((cd.sizeM - shotM) * 0.5f);

						// The consumers' pipelines build in the background on Metal and a draw whose pipeline is not ready is skipped:
						// warm them and wait, or the first scenario would photograph an empty frame.
						r->WarmupMaterials({ consumer[0], consumer[1], consumer[2], rampId, fineId });
						for (int i = 0; i < 4000 && r->PumpShaderBuilds().pending != 0; ++i)
							std::this_thread::sleep_for(std::chrono::milliseconds(5));

						// scenarios: 0 = every page resident, ramp; 1 = only the top page, ramp; 2 = every page, the fine pattern
						for (int scenario = 0; scenario < 3; ++scenario)
						{
							baker.setViewMaterials(scenario == 2 ? fineMats : rampMats);
							RvtManager sm(512, 512, scenario == 1 ? 1 : 0);
							const uint16_t sv = sm.addVolume(cd);
							ViewDesc vw;
							if (scenario != 1) { vw.cameraXZ = cd.origin + glm::vec2(cd.sizeM * 0.5f); vw.nearRadiusM = cd.sizeM; }   // every mip-0 page
							else               { vw.cameraXZ = cd.origin - glm::vec2(1.0e6f); vw.nearRadiusM = 1.0f; }                  // only the pinned top page
							sm.beginFrame();
							const auto pg = sm.update(sv, vw);
							paintPages(baker, pg, cpx);
							std::vector<std::vector<uint32_t>> tbl;
							for (int m = 0; m < sm.layout(sv).mipCount(); ++m) tbl.push_back(sm.pageTable(sv, m));
							bool tblOk = true;
							for (int k = 0; k < 3; ++k) tblOk = r->SetRvtPageTable(consumer[k], tbl) && tblOk;   // one table, read by three materials
							const int topMip = sm.layout(sv).mipCount() - 1;
							const float edge = (scenario != 1 ? 1.5f : 1.5f * sm.layout(sv).texelMeters(topMip));   // the first coarse texel at the volume edge mixes in the unpainted border

							for (int kind = 0; kind < 3; ++kind)
							{
								if (scenario == 2 && kind != 1) continue;   // the fine pattern is read through the sRGB layer only
								std::vector<uint8_t> img;
								const bool imgOk = tblOk && baker.renderMaterialImage(consumer[kind], shot, shotPx, img) && img.size() == size_t(shotPx) * shotPx * 4;
								unsigned n = 0, bad = 0, worst = 0;
								if (imgOk)
									for (uint32_t j = 0; j < shotPx; ++j)
										for (uint32_t i = 0; i < shotPx; ++i)
										{
											float wx = shot.min.x + (float(i) + 0.5f) * (shotM / float(shotPx));
											float wz = shot.min.y + (float(j) + 0.5f) * (shotM / float(shotPx));
											if (cfault == "half") wx += 0.25f;
											else if (cfault == "flipz") wz = shot.min.y + (float(shotPx - 1 - j) + 0.5f) * (shotM / float(shotPx));
											else if (cfault == "swapxz") std::swap(wx, wz);
											if (wx < cd.origin.x + edge || wz < cd.origin.y + edge ||
											    wx > cd.origin.x + cd.sizeM - edge || wz > cd.origin.y + cd.sizeM - edge) continue;
											const float u = (wx - cd.origin.x) / ext, v = (wz - cd.origin.y) / ext;
											float ex[3];
											if (scenario == 2)
											{
												// fract(x / 8), fract(z / 8) in R and B (G is the terrain height); the pixels next to a wrap of the
												// sawtooth are skipped, where a texel pair straddles the jump and bilinear is not the analytic value
												ex[0] = wx / 8.0f - std::floor(wx / 8.0f); ex[1] = 0.0f; ex[2] = wz / 8.0f - std::floor(wz / 8.0f);
												if (ex[0] < 0.1f || ex[0] > 0.9f || ex[2] < 0.1f || ex[2] > 0.9f) continue;
											}
											else if (kind == 0) { ex[0] = u; ex[1] = v; ex[2] = 1.0f; }
											else if (kind == 1) { ex[0] = u; ex[1] = v; ex[2] = 0.0f; }
											else
											{
												const float nx = 2.0f * u - 1.0f, nz = -1.0f;
												// A backend that packs the normal as x and z rebuilds y from the unit length (RvtLookup.h).
												const float ny = r->RvtLayerChannels(1) != 0xFu ? std::sqrt(std::max(0.0f, 1.0f - nx * nx - nz * nz)) : 2.0f * v - 1.0f;
												const float il = 1.0f / std::sqrt(nx * nx + ny * ny + nz * nz);
												ex[0] = nx * il * 0.5f + 0.5f; ex[1] = ny * il * 0.5f + 0.5f; ex[2] = nz * il * 0.5f + 0.5f;
											}
											const uint8_t* px4 = &img[(size_t(j) * shotPx + i) * 4];
											unsigned d = 0;
											for (int c = 0; c < 3; ++c)
											{
												if (scenario == 2 && c == 1) continue;
												d = std::max(d, static_cast<unsigned>(std::lround(std::fabs(float(px4[c]) / 255.0f - ex[c]) * 255.0f)));
											}
											++n; worst = std::max(worst, d); bad += d > 3 ? 1u : 0u;
										}
								HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTTEST consumer %s, view %s: %u pixels, %u wrong by > 3/255, worst %u /255 (%zu pages, table %s, image %s)",
								            scenario == 0 ? "all pages" : scenario == 1 ? "top page only" : "all pages, fine pattern", kind == 0 ? "AO/rough/valid" : kind == 1 ? "base colour" : "normal",
								            n, bad, worst, pg.size(), tblOk ? "ok" : "FAILED", imgOk ? "ok" : "FAILED");
								if (imgOk && scenario == 1 && kind == 1) writeBMP(m_dumpPath + ".rvt_consumer_top.bmp", img, shotPx, shotPx);
								if (imgOk && scenario == 0 && kind == 1) writeBMP(m_dumpPath + ".rvt_consumer_all.bmp", img, shotPx, shotPx);
							}
						}
						baker.setViewMaterials(savedC);
					}

					// 5) HE_DUMP_RVTTEST_PERF=<reps>: the cost of painting a page. The pages of step 1 are painted again `reps`
					// times (a stroke's repaint looks the same: the same slots, new content); CPU = until paintPages returns,
					// total = until the GPU has finished (a readback of the last slice).
					if (const char* pf = std::getenv("HE_DUMP_RVTTEST_PERF"); pf && *pf && !pages.empty())
					{
						const int reps = std::max(1, std::atoi(pf));
						std::vector<uint8_t> sink;
						paintPages(baker, pages, px);
						r->ReadbackRvtSlot(0, pages.back().slot, sink);   // warm-up: pipelines built, GPU idle
						const auto a = std::chrono::steady_clock::now();
						for (int k = 0; k < reps; ++k) paintPages(baker, pages, px);
						const auto b = std::chrono::steady_clock::now();
						r->ReadbackRvtSlot(0, pages.back().slot, sink);
						const auto c = std::chrono::steady_clock::now();
						const double n = double(reps) * double(pages.size());
						HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTTEST perf: %d x %zu pages of %u px: CPU %.3f ms/page, total %.3f ms/page (GPU wait after the CPU: %.2f ms)",
						            reps, pages.size(), px, std::chrono::duration<double, std::milli>(b - a).count() / n,
						            std::chrono::duration<double, std::milli>(c - a).count() / n, std::chrono::duration<double, std::milli>(c - b).count());
					}
					// 7a) HE_DUMP_RVTTEST_LIT=1: the REAL landscape's three views painted into every page of its volume (0.25 m per
					// texel), the table uploaded, and a LIT consumer material (RvtSample -> base colour, normal, AO, roughness) made.
					// The comparison with the direct material happens after baker.end(), in the live world (sun, sky, camera).
					if (const char* lit = std::getenv("HE_DUMP_RVTTEST_LIT"); lit && *lit && *lit != '0')
					{
						RvtManager lm(512, 512, 0);
						VolumeDesc ld = vd;
						ld.finestMetersPerTexel = 0.25f;
						const uint16_t lv = lm.addVolume(ld);
						const VolumeLayout& ll = lm.layout(lv);
						const uint32_t lpx = static_cast<uint32_t>(ll.physicalPageSize());
						if (lpx != px) r->CreateRvtPool(512, lpx);
						ViewDesc lw;
						lw.cameraXZ = ld.origin + glm::vec2(ld.sizeM * 0.5f);
						lw.nearRadiusM = ld.sizeM;
						lm.beginFrame();
						const auto lpg = lm.update(lv, lw);
						const auto l0 = std::chrono::steady_clock::now();
						const uint32_t lpainted = paintPages(baker, lpg, lpx);
						std::vector<uint8_t> lsink;
						r->ReadbackRvtSlot(0, lpg.back().slot, lsink);   // wait for the GPU
						const auto l1 = std::chrono::steady_clock::now();
						std::vector<std::vector<uint32_t>> ltbl;
						for (int m = 0; m < ll.mipCount(); ++m) ltbl.push_back(lm.pageTable(lv, m));
						const bool lpainted_ok = lpainted == lpg.size();

						using HE::MatNodeType;
						HE::MaterialGraph g;
						const int out = g.addNode(MatNodeType::Output);              // lit
						const int pa  = g.addNode(MatNodeType::ParamVec4); g.findNode(pa)->s = "RvtVolumeA";
						const int pb  = g.addNode(MatNodeType::ParamVec4); g.findNode(pb)->s = "RvtVolumeB";
						const int rv  = g.addNode(MatNodeType::RvtSample);
						g.findNode(pa)->p[0] = ld.origin.x; g.findNode(pa)->p[1] = ld.origin.y;
						g.findNode(pa)->p[2] = ll.extentM(); g.findNode(pa)->p[3] = ll.texelMeters(0);
						g.findNode(pb)->p[0] = float(ld.pageSize); g.findNode(pb)->p[1] = float(ld.border);
						g.findNode(pb)->p[2] = float(ll.pagesPerSide(0)); g.findNode(pb)->p[3] = float(ll.mipCount());
						g.connect(pa, 0, rv, 0); g.connect(pb, 0, rv, 1);
						g.connect(rv, 0, out, HE::kMatOutputBaseColorPin);
						g.connect(rv, 1, out, HE::kMatOutputNormalPin);
						g.connect(rv, 2, out, HE::kMatOutputAOPin);
						g.connect(rv, 3, out, HE::kMatOutputRoughnessPin);
						MaterialAsset ca;
						ca.type = HE::AssetType::Material;
						ca.name = "RvtLitConsumer";
						ca.nodeGraphJson = HE::materialGraphToJson(g);
						rvtLive.consumer = contentManager().registerMaterial(std::move(ca));
						contentManager().regenerateMaterialFromGraph(rvtLive.consumer);
						rvtLive.ready = lpainted_ok && r->SetRvtPageTable(rvtLive.consumer, ltbl);
						const bool lok = rvtLive.ready;
						HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTTEST lit: %zu pages of the real landscape painted in %.1f ms (%u painted), table %s",
						            lpg.size(), std::chrono::duration<double, std::milli>(l1 - l0).count(), lpainted, lok ? "ok" : "FAILED");
					}
					if (!rvtLive.ready) r->DestroyRvtPool();
				}
			}
		}
		baker.end();
	}
	// 7b) the live world, back after baker.end(): the landscape drawn lit with its direct material and with the RVT consumer,
	// from one camera above it. Differences are expected (the pages hold the view graphs at 0.25 m, the direct material
	// computes per pixel): the numbers say how big, the pictures where. Then the cost: alternating full-frame captures
	// (each waits for the GPU through its readback, the same in both), median of N.
	if (rvtLive.ready && m_editorWorld && r)
	{
		auto& wreg = m_editorWorld->registry();
		entt::entity land = entt::null;
		for (auto [e, tc] : wreg.view<TerrainComponent>().each())
			if (!wreg.all_of<TerrainChunkComponent>(e)) { land = e; break; }
		if (land != entt::null && wreg.all_of<MaterialComponent>(land))
		{
			const HE::UUID directMat = wreg.get<MaterialComponent>(land).materialAssetId;
			const auto setMaterial = [&](const HE::UUID& id) {
				wreg.get<MaterialComponent>(land).materialAssetId = id;
				for (auto [ce, cc, mc] : wreg.view<TerrainChunkComponent, MaterialComponent>().each()) mc.materialAssetId = id;
				r->InvalidateMaterial(id);
			};
			const glm::vec3 centre = HE::worldPositionOf(*m_editorWorld, land);
			EditorCameraOverride cam;
			cam.active = true;
			cam.editorIcons = false;
			cam.fovDegrees = 60.0f;
			cam.nearPlane = 0.1f;
			cam.farPlane = 2000.0f;
			const glm::vec3 eye = centre + glm::vec3(0.0f, 110.0f, 0.0f);
			cam.position = eye;
			cam.view = glm::lookAt(eye, eye + glm::vec3(0.0f, -1.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
			constexpr uint32_t W = 1280, H = 720;
			std::vector<uint8_t> direct, rvt;
			const auto capture = [&](std::vector<uint8_t>& img) { return r->RenderSceneImage(cam, W, H, img) && img.size() == size_t(W) * H * 4; };
			// A backend that builds material pipelines in the background (Metal) skips a draw whose pipeline is not ready: warm
			// both materials and wait, or both pictures would be the empty frame and the comparison a perfect 0.
			r->WarmupMaterials({ directMat, rvtLive.consumer });
			for (int i = 0; i < 4000 && r->PumpShaderBuilds().pending != 0; ++i)
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
			// A material's instanced twin and its textures arrive a few frames after the first draw (Metal): capture until two
			// pictures in a row are identical (at most 60), and keep pumping the builds in between.
			const auto settle = [&](std::vector<uint8_t>& img)
			{
				std::vector<uint8_t> prev;
				for (int k = 0; k < 60; ++k)
				{
					if (!capture(img)) return false;
					if (k > 0 && img == prev) return true;
					prev = img;
					r->PumpShaderBuilds();
					std::this_thread::sleep_for(std::chrono::milliseconds(20));
				}
				return true;
			};
			bool ok = settle(direct);                       // first: builds the pipelines, uploads the textures
			setMaterial(rvtLive.consumer);
			ok = ok && settle(rvt);
			setMaterial(directMat);
			ok = ok && settle(direct);
			if (!ok) HE_LOG_WARN(Editor, "EditorApplication: HE_DUMP_RVTTEST lit: a capture failed");
			else
			{
				std::vector<uint8_t> diff(direct.size(), 255);
				double sum = 0; size_t big = 0, n = 0; unsigned mx = 0;
				for (size_t i = 0; i < direct.size(); i += 4)
				{
					unsigned d = 0;
					for (size_t c = 0; c < 3; ++c) d = std::max(d, static_cast<unsigned>(std::abs(int(direct[i + c]) - int(rvt[i + c]))));
					sum += d; mx = std::max(mx, d); big += d > 16 ? 1u : 0u; ++n;
					for (size_t c = 0; c < 3; ++c) diff[i + c] = static_cast<uint8_t>(std::min(255u, d * 4u));
				}
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTTEST lit compare %ux%u: mean |direct - rvt| %.2f /255, max %u, %.2f %% of the pixels differ by more than 16",
				            W, H, sum / double(n), mx, 100.0 * double(big) / double(n));
				writeBMP(m_dumpPath + ".rvt_lit_direct.bmp", direct, W, H);
				writeBMP(m_dumpPath + ".rvt_lit_rvt.bmp", rvt, W, H);
				writeBMP(m_dumpPath + ".rvt_lit_diffx4.bmp", diff, W, H);

				// the cost: alternate, median
				const int N = std::max(5, std::atoi(std::getenv("HE_DUMP_RVTTEST_LIT_REPS") ? std::getenv("HE_DUMP_RVTTEST_LIT_REPS") : "15"));
				std::vector<double> td, tr, gd, gr;   // wall ms per capture, and the GPU's own frame ms where the backend measures it
				std::vector<uint8_t> sink;
				for (int k = 0; k < N; ++k)
				{
					setMaterial(directMat);
					const auto a = std::chrono::steady_clock::now(); capture(sink); const auto b = std::chrono::steady_clock::now();
					gd.push_back(r->GetFrameGpuStats().gpuFrameMs);
					setMaterial(rvtLive.consumer);
					capture(sink); const auto c = std::chrono::steady_clock::now();
					gr.push_back(r->GetFrameGpuStats().gpuFrameMs);
					td.push_back(std::chrono::duration<double, std::milli>(b - a).count());
					tr.push_back(std::chrono::duration<double, std::milli>(c - b).count());
				}
				std::sort(td.begin(), td.end()); std::sort(tr.begin(), tr.end());
				std::sort(gd.begin(), gd.end()); std::sort(gr.begin(), gr.end());
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTTEST lit cost (%d alternating full-frame captures, readback included in both): direct median %.2f ms (min %.2f), rvt median %.2f ms (min %.2f)",
				            N, td[td.size() / 2], td.front(), tr[tr.size() / 2], tr.front());
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTTEST lit GPU frame ms (the backend's own timestamps, -1 = not measured): direct median %.2f (min %.2f), rvt median %.2f (min %.2f)",
				            gd[gd.size() / 2], gd.front(), gr[gr.size() / 2], gr.front());
			}
			setMaterial(directMat);
		}
		r->DestroyRvtPool();
	}
	// HE_DUMP_RVTBASE=1 (RVT 2.0 step 6, HorizonScene/RvtBaseBake.h): the export's baked base, end to end on the live AUTOLAND
	// landscape. Drives the landscape from its page graphs (the reference), bakes the base the way the export does
	// (bakeRvtBaseWorld), loads the three textures as the pak mount would, and drives a second driver that must find them: it paints
	// its pages from the pictures (counted: the page graphs are not built) and is compared with the reference and with the whole
	// material. Then a ground edit and a change before the Write node must each end the baked base for good (the same landscape
	// is drawn from the page graphs again and still matches the material).
	if (const char* bv = std::getenv("HE_DUMP_RVTBASE"); bv && *bv && *bv != '0' && m_editorWorld && r && r->GetCapabilities().supportsRvt)
	{
		auto& wreg = m_editorWorld->registry();
		entt::entity land = entt::null;
		for (auto [e, tc] : wreg.view<TerrainComponent>().each())
			if (!wreg.all_of<TerrainChunkComponent>(e)) { land = e; break; }
		if (land == entt::null || !wreg.all_of<MaterialComponent>(land))
			HE_LOG_WARN(Editor, "EditorApplication: HE_DUMP_RVTBASE: no landscape with a material");
		else
		{
			if (m_editorWorld->entityId(land) == HE::UUID{})
				m_editorWorld->setEntityId(land, HE::UUID{ 0x5256544241534500ull, 0x1ull });
			const glm::vec3 centre = HE::worldPositionOf(*m_editorWorld, land);
			const glm::vec3 camPos = centre + glm::vec3(0.0f, 110.0f, 0.0f);
			constexpr uint32_t W = 1280, H = 720;
			HE::landscape::RvtLandscape::Settings cfg;
			cfg.nearRadiusM = wreg.get<TerrainComponent>(land).sizeX > 200.0f ? 48.0f : 160.0f;
			const auto lookDown = [&]() {
				EditorCameraOverride cam;
				cam.active = true; cam.editorIcons = false; cam.fovDegrees = 60.0f; cam.nearPlane = 0.1f; cam.farPlane = 2000.0f;
				cam.position = camPos;
				cam.view = glm::lookAt(cam.position, cam.position + glm::vec3(0.0f, -1.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
				return cam;
			};
			const auto diff = [&](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, double& mean, unsigned& mx) {
				double sum = 0; mx = 0; size_t n = 0;
				for (size_t i = 0; i < a.size() && i < b.size(); i += 4)
				{
					unsigned d = 0;
					for (size_t c = 0; c < 3; ++c) d = std::max(d, static_cast<unsigned>(std::abs(int(a[i + c]) - int(b[i + c]))));
					sum += d; mx = std::max(mx, d); ++n;
				}
				mean = n ? sum / double(n) : 0.0;
			};
			// One driver run: ticks until the landscape is drawn from pages, then captures the pages and the whole material.
			struct Run { bool filled = false; uint32_t painted = 0, bakedAttaches = 0; bool baked = false; uint32_t materials = 0; std::vector<uint8_t> pages, direct; };
			const auto drive = [&](HE::landscape::RvtLandscape& d, Run& out, int maxFrames) {
				for (int i = 0; i < maxFrames && !d.active(); ++i)
				{
					TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
					const auto st = d.tick(*m_editorWorld, camPos);
					out.painted += st.pagesPainted; out.bakedAttaches += st.bakedAttaches;
				}
				out.filled = d.active();
				out.baked = d.bakedBase(land);
				out.materials = d.materialsRegistered();
				const auto cap = [&](std::vector<uint8_t>& img) { return r->RenderSceneImage(lookDown(), W, H, img) && img.size() == size_t(W) * H * 4; };
				cap(out.pages);
				d.pauseSwap(true); cap(out.direct); d.pauseSwap(false);
			};
			Run live;
			{
				HE::landscape::RvtLandscape drv(contentManager(), *r);
				drv.setSettings(cfg);
				drive(drv, live, 300);
				double m = 0; unsigned x = 0; diff(live.direct, live.pages, m, x);
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTBASE reference (page graphs): filled %d, baked %d, %u pages painted, %u view materials; pages vs whole material mean %.2f /255, max %u",
				            live.filled, live.baked, live.painted, live.materials, m, x);
				writeBMP(m_dumpPath + ".rvt_base_live.bmp", live.pages, W, H);
			}   // ~RvtLandscape gives the landscape back
			std::vector<HE::landscape::HlodAssetBlob> blobs;
			std::vector<HE::UUID> seen;
			HE::landscape::RvtBaseOptions bo;
			bo.budgetBytes = 0;
			if (const char* mt = std::getenv("HE_DUMP_RVTBASE_MAXTEXELS"); mt && *mt) bo.maxTexels = std::clamp(std::atoi(mt), 128, 8192);
			const HE::landscape::RvtBaseStats bs = HE::landscape::bakeRvtBaseWorld(
				*m_editorWorld, m_editorWorld.get(), contentManager(), *r, bo, blobs, seen,
				[&](const std::string& s) { HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTBASE export: %s", s.c_str()); });
			size_t blobBytes = 0; for (const auto& b : blobs) blobBytes += b.bytes.size();
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTBASE bake: %u landscape(s), %zu blob(s), %.1f MB raw, %.0f ms", bs.landscapes, blobs.size(), double(blobBytes) / (1024.0 * 1024.0), bs.ms);
			const size_t loaded = HE::landscape::loadHlodAssets(contentManager(), blobs);
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTBASE pak mount: %zu texture(s) resident", loaded);
			if (loaded == 3)
			{
				Run baked;
				HE::landscape::RvtLandscape drv(contentManager(), *r);
				drv.setSettings(cfg);
				drive(drv, baked, 300);
				double mLive = 0, mDirect = 0; unsigned xLive = 0, xDirect = 0;
				diff(live.pages, baked.pages, mLive, xLive); diff(baked.direct, baked.pages, mDirect, xDirect);
				// (the material counters are equal on purpose: three baked texture-sampling views stand where the three page graphs were; the
				// proof that the page graphs are not built is the driver's "baked base" attach line and bakedBase())
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTBASE baked: filled %d, from the baked base %d (%u attach(es)), %u pages painted, %u view materials (reference %u); vs reference pages mean %.2f /255 max %u; vs whole material mean %.2f max %u",
				            baked.filled, baked.baked, baked.bakedAttaches, baked.painted, baked.materials, live.materials,
				            mLive, xLive, mDirect, xDirect);
				writeBMP(m_dumpPath + ".rvt_base_baked.bmp", baked.pages, W, H);

				// A ground edit ends it for good: the journal says the pages' ground changed, the landscape starts over from the graphs.
				TerrainComponent& tc = wreg.get<TerrainComponent>(land);
				tc.rvtJournal.noteRect(0.0f, 0.0f, 10.0f, 10.0f, TerrainComponent::RvtJournal::kHeight);
				HE::landscape::RvtLandscape::FrameStats st;
				bool dropped = false;
				for (int i = 0; i < 300 && !dropped; ++i)
				{
					TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
					st = drv.tick(*m_editorWorld, camPos);
					dropped = st.bakedDropped > 0;
				}
				Run after;
				drive(drv, after, 300);
				double mA = 0; unsigned xA = 0; diff(after.direct, after.pages, mA, xA);
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTBASE ground edit: baked base dropped %d, baked now %d, filled again %d; pages vs whole material mean %.2f max %u (the page graphs are drawn again)",
				            dropped, drv.bakedBase(land), after.filled, mA, xA);
				// A driver that was not running when the ground changed has no memory of an edit; the key is what keeps it honest: with
				// the ground really different (one vertex raised) the pictures are not found, with the ground as exported they are.
				drv.detach();
				{
					Run same;
					HE::landscape::RvtLandscape drv2(contentManager(), *r);
					drv2.setSettings(cfg);
					drive(drv2, same, 300);
					HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTBASE fresh driver, ground as exported: baked %d (expected 1)", same.baked);
				}
				TerrainSculpt::ensureHeights(tc);
				tc.sculptHeights[size_t(tc.resolution) * (tc.resolution / 2) + tc.resolution / 2] += 3.0f;
				TerrainSculpt::markRegionDirty(tc, -2.0f, -2.0f, 2.0f, 2.0f);
				TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
				{
					Run edited;
					HE::landscape::RvtLandscape drv3(contentManager(), *r);
					drv3.setSettings(cfg);
					drive(drv3, edited, 300);
					double mE = 0; unsigned xE = 0; diff(edited.direct, edited.pages, mE, xE);
					HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTBASE fresh driver, one vertex raised: baked %d (expected 0); pages vs whole material mean %.2f max %u", edited.baked, mE, xE);
				}
			}
		}
	}
	// HE_DUMP_RVTDRIVER=1 (Thema 333 step 4): the per-frame driver on the live AUTOLAND landscape, the way the application
	// runs it (terrain update, then RvtLandscape::tick). Checks, in order: the first fill; an idle frame paints nothing and
	// uploads nothing; a sculpt stroke marks exactly the resident pages its bordered rect touches and repaints exactly those;
	// a paint stroke the same; a camera move paints only new pages; a change of the landscape material's parameters re-attaches.
	// After each edit the landscape is drawn lit from the pages and from its own material, and the picture of the pages BEFORE
	// the driver caught up is the control: a stale scratch copy or stale pages passes every counter and fails only there.
	// A backend without Runtime Virtual Textures (Software, Metal until it is ported, a GL context with too few texture units,
	// a Vulkan device at the sampler minimum) has nothing to witness: say so instead of driving a pool that cannot exist.
	if (r && !r->GetCapabilities().supportsRvt)
		for (const char* name : { "HE_DUMP_RVTDRIVER", "HE_DUMP_RVTTILES" })
			if (const char* v = std::getenv(name); v && *v && *v != '0')
				HE_LOG_WARN(Editor, "EditorApplication: %s: this backend has no Runtime Virtual Textures (Capabilities::supportsRvt), witness skipped", name);
	if (const char* dv = std::getenv("HE_DUMP_RVTDRIVER"); dv && *dv && *dv != '0' && m_editorWorld && r && r->GetCapabilities().supportsRvt)
	{
		auto& wreg = m_editorWorld->registry();
		entt::entity land = entt::null;
		for (auto [e, tc] : wreg.view<TerrainComponent>().each())
			if (!wreg.all_of<TerrainChunkComponent>(e)) { land = e; break; }
		if (land == entt::null || !wreg.all_of<MaterialComponent>(land))
			HE_LOG_WARN(Editor, "EditorApplication: HE_DUMP_RVTDRIVER: no landscape with a material");
		else
		{
			HE::landscape::RvtLandscape drv(contentManager(), *r);
			HE::landscape::RvtLandscape::Settings cfg;
			// every mip-0 page of the 128 m landscape is wanted; on a bigger one the ring is a part of it (the camera test needs that)
			cfg.nearRadiusM = wreg.get<TerrainComponent>(land).sizeX > 200.0f ? 48.0f : 160.0f;
			// HE_DUMP_RVTDRIVER_TEXEL=<m>: the finest texel size (default 0.25), e.g. 0.0625 to see a fine volume fill the pool.
			if (const char* tx = std::getenv("HE_DUMP_RVTDRIVER_TEXEL"); tx && *tx) cfg.metersPerTexel = std::clamp(float(std::atof(tx)), 0.01f, 4.0f);
			drv.setSettings(cfg);
			const glm::vec3 centre = HE::worldPositionOf(*m_editorWorld, land);
			glm::vec3 camPos = centre + glm::vec3(0.0f, 110.0f, 0.0f);
			const HE::UUID directMat = wreg.get<MaterialComponent>(land).materialAssetId;
			const auto sceneTick = [&]() {
				TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);       // the world tick's terrain update
				return drv.tick(*m_editorWorld, camPos);
			};
			const auto lookDown = [&]() {
				EditorCameraOverride cam;
				cam.active = true; cam.editorIcons = false; cam.fovDegrees = 60.0f; cam.nearPlane = 0.1f; cam.farPlane = 2000.0f;
				cam.position = centre + glm::vec3(0.0f, 110.0f, 0.0f);
				cam.view = glm::lookAt(cam.position, cam.position + glm::vec3(0.0f, -1.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
				return cam;
			};
			constexpr uint32_t W = 1280, H = 720;
			const auto capture = [&](std::vector<uint8_t>& img) { return r->RenderSceneImage(lookDown(), W, H, img) && img.size() == size_t(W) * H * 4; };
			// the landscape drawn from its own material: the swap off for one capture, then on again
			const auto captureDirect = [&](std::vector<uint8_t>& img) {
				drv.pauseSwap(true);
				const bool ok = capture(img);
				drv.pauseSwap(false);
				return ok;
			};
			// mean |a - b| over the whole picture and over the pixels where the control differs from the reference (the stroke)
			const auto diffStats = [&](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, double& mean, unsigned& mx) {
				double sum = 0; mx = 0; size_t n = 0;
				for (size_t i = 0; i < a.size(); i += 4)
				{
					unsigned d = 0;
					for (size_t c = 0; c < 3; ++c) d = std::max(d, static_cast<unsigned>(std::abs(int(a[i + c]) - int(b[i + c]))));
					sum += d; mx = std::max(mx, d); ++n;
				}
				mean = sum / double(n);
			};
			// the same, only over the box of a stroke (terrain-local centre and radius), where a stale page shows
			const auto regionMean = [&](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, float lx, float lz, float rad) {
				const float mpp = 2.0f * 110.0f * std::tan(glm::radians(30.0f)) / float(H);   // metres per pixel of lookDown()
				const int x0 = std::clamp(int(float(W) * 0.5f + (lx - rad) / mpp), 0, int(W) - 1), x1 = std::clamp(int(float(W) * 0.5f + (lx + rad) / mpp), 0, int(W) - 1);
				const int y0 = std::clamp(int(float(H) * 0.5f + (lz - rad) / mpp), 0, int(H) - 1), y1 = std::clamp(int(float(H) * 0.5f + (lz + rad) / mpp), 0, int(H) - 1);
				double sum = 0; size_t n = 0;
				for (int y = y0; y <= y1; ++y)
					for (int x = x0; x <= x1; ++x)
					{
						const size_t i = (size_t(y) * W + size_t(x)) * 4;
						unsigned d = 0;
						for (size_t c = 0; c < 3; ++c) d = std::max(d, static_cast<unsigned>(std::abs(int(a[i + c]) - int(b[i + c]))));
						sum += d; ++n;
					}
				return n ? sum / double(n) : 0.0;
			};
			// how many resident pages' bordered rect touches a world rect: the independent count the journal path must match
			const auto residentTouching = [&](glm::vec2 mn, glm::vec2 mx) {
				uint32_t n = 0;
				const HE::rvt::RvtManager& m = *drv.manager();
				const HE::rvt::VolumeLayout& L = m.layout(drv.volumeOf(land));
				for (int mip = 0; mip < L.mipCount(); ++mip)
					for (int y = 0; y < L.pagesPerSide(mip); ++y)
						for (int x = 0; x < L.pagesPerSide(mip); ++x)
						{
							glm::vec2 a, b;
							L.pageRect(mip, x, y, a, b, true);
							if (m.isResident(HE::rvt::PageKey{ drv.volumeOf(land), uint8_t(mip), uint16_t(x), uint16_t(y) }) &&
							    !(b.x <= mn.x || a.x >= mx.x || b.y <= mn.y || a.y >= mx.y)) ++n;
						}
				return n;
			};

			// HE_DUMP_RVTDRIVER_FRAMES=<n>: n NORMAL frames (driver tick + Render, 50 ms apart), the live loop the other steps skip:
			// what only real frames do (the idle release of big texture arrays on Metal, the ageing of retired textures) happens here.
			// Run before the sculpt stroke (so the strokes after it repaint pages whose arrays had to be reloaded) and again at the end.
			const auto normalFrames = [&](const char* when) {
				const char* nf = std::getenv("HE_DUMP_RVTDRIVER_FRAMES");
				if (!nf || !*nf) return;
				const int n = std::clamp(std::atoi(nf), 1, 5000);
					// HE_DUMP_RVTDRIVER_DIRECT=1: the frames draw the landscape from its whole material (the RVT-off shader) instead of the
					// pages, so one run per setting gives the cost of the live part against the whole material (RVT 2.0 step 4).
					const char* dd = std::getenv("HE_DUMP_RVTDRIVER_DIRECT");
					const bool direct = dd && *dd && *dd != '0';
					if (direct) drv.pauseSwap(true);
					struct Resume { HE::landscape::RvtLandscape& d; bool on; ~Resume() { if (on) d.pauseSwap(false); } } resume{ drv, direct };
				double worst = 0.0, sum = 0.0, gpuSum = 0.0; int gpuN = 0;
				for (int i = 0; i < n; ++i)
				{
					const auto f0 = std::chrono::steady_clock::now();
					sceneTick();
					r->Render();
					const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - f0).count();
					worst = std::max(worst, ms); sum += ms;
						// the GPU time of the previous frame (published when its command buffer completed, long before this one: 50 ms sleep)
						if (const double g = r->GetFrameGpuStats().gpuFrameMs; g > 0.0) { gpuSum += g; ++gpuN; }
					std::this_thread::sleep_for(std::chrono::milliseconds(50));
				}
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTDRIVER normal frames (%s): %d frames, mean %.2f ms, worst %.2f ms (driver tick + Render), GPU frame mean %.3f ms over %d frames", when, n, sum / n, worst, gpuN ? gpuSum / gpuN : -1.0, gpuN);
			};
			// A) the first fill
			HE::landscape::RvtLandscape::FrameStats st;
			int frames = 0; uint32_t filled = 0;
			for (; frames < 300 && !drv.active(); ++frames) { st = sceneTick(); filled += st.pagesPainted; }
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTDRIVER fill: active after %d frames, %u pages painted (%u at most per frame)", frames, filled, cfg.maxPagesPerFrame);

			// B) idle
			uint32_t idlePainted = 0; int idleUploads = 0;
			for (int i = 0; i < 10; ++i) { st = sceneTick(); idlePainted += st.pagesPainted; idleUploads += st.tablesUploaded; }
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTDRIVER idle: 10 frames, %u pages painted, %d table uploads (expected 0, 0)", idlePainted, idleUploads);

			std::vector<uint8_t> direct, pages, stale, ref;
			bool ok = capture(ref);
			double meanBase = 0; unsigned maxBase = 0;
			ok = ok && captureDirect(direct) && capture(pages);
			if (ok) diffStats(direct, pages, meanBase, maxBase);
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTDRIVER baseline pages vs own material: mean %.2f /255, max %u", meanBase, maxBase);

			// The same comparison on the OTHER render path (the game defaults to deferred): the consumer's G-buffer tail binds the
			// same table and pool, and a draw in the G-buffer pass skips the shader-key fast path.
			{
				const HE::RenderPath livePath = r->GetRenderPath();
				for (const HE::RenderPath rp : { HE::RenderPath::Forward, HE::RenderPath::Deferred })
				{
					r->SetRenderPath(rp);
					std::vector<uint8_t> d2, p2;
					double m2 = 0; unsigned x2 = 0;
					const bool ok2 = captureDirect(d2) && capture(p2) && capture(p2);
					if (ok2) diffStats(d2, p2, m2, x2);
					HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTDRIVER render path %s: pages vs own material mean %.2f /255, max %u (%s)",
					            rp == HE::RenderPath::Forward ? "forward" : "deferred", m2, x2, ok2 ? "ok" : "capture FAILED");
					if (ok2 && rp == HE::RenderPath::Deferred) writeBMP(m_dumpPath + ".rvt_drv_deferred_pages.bmp", p2, W, H);
				}
				r->SetRenderPath(livePath);
			}

			normalFrames("after the idle step");
			// C) a sculpt stroke: a bump of 8 m, 14 m wide, the way a brush edits (heights, then the dirty rect, then the tick)
			{
				TerrainComponent& tc = wreg.get<TerrainComponent>(land);
				TerrainSculpt::ensureHeights(tc);
				const float cx = 20.0f, cz = -15.0f, rad = 14.0f;
				const float step = tc.sizeX / float(tc.resolution - 1);
				for (uint32_t zi = 0; zi < tc.resolution; ++zi)
					for (uint32_t xi = 0; xi < tc.resolution; ++xi)
					{
						const float x = -tc.sizeX * 0.5f + float(xi) * step, z = -tc.sizeZ * 0.5f + float(zi) * step;
						const float d = std::sqrt((x - cx) * (x - cx) + (z - cz) * (z - cz)) / rad;
						if (d < 1.0f) tc.sculptHeights[size_t(zi) * tc.resolution + xi] += 8.0f * 0.5f * (1.0f + std::cos(d * 3.14159265f));
					}
				TerrainSculpt::markRegionDirty(tc, cx - rad - step, cz - rad - step, cx + rad + step, cz + rad + step);
				TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);       // the tool's own immediate update
				const uint32_t expect = residentTouching(glm::vec2(centre.x + cx - rad - step, centre.z + cz - rad - step),
				                                         glm::vec2(centre.x + cx + rad + step, centre.z + cz + rad + step));
				ok = capture(stale);                                                         // the pages BEFORE the driver ran: the control
				st = drv.tick(*m_editorWorld, camPos);                                       // (the tick after the terrain update)
				uint32_t painted = st.pagesPainted;
				for (int i = 0; i < 40 && drv.manager()->stats().dirty > 0; ++i) painted += sceneTick().pagesPainted;
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTDRIVER sculpt stroke: %u pages marked stale (independent count %u), %u repainted, %u still dirty, journal %s",
				            st.pagesStale, expect, painted, drv.manager()->stats().dirty, wreg.get<TerrainComponent>(land).rvtJournal.any ? "NOT drained" : "drained");
				std::vector<uint8_t> after, afterDirect;
				ok = ok && capture(after) && captureDirect(afterDirect);
				double mStale = 0, mFresh = 0; unsigned xs = 0, xf = 0;
				if (ok) { diffStats(afterDirect, stale, mStale, xs); diffStats(afterDirect, after, mFresh, xf); }
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTDRIVER sculpt stroke picture: own material vs stale pages mean %.2f (max %u), vs repainted pages mean %.2f (max %u); inside the stroke: stale %.2f, repainted %.2f  [the control must be clearly worse]",
				            mStale, xs, mFresh, xf, ok ? regionMean(afterDirect, stale, 20.0f, -15.0f, 14.0f) : 0.0, ok ? regionMean(afterDirect, after, 20.0f, -15.0f, 14.0f) : 0.0);
				writeBMP(m_dumpPath + ".rvt_drv_sculpt_stale.bmp", stale, W, H);
				writeBMP(m_dumpPath + ".rvt_drv_sculpt_after.bmp", after, W, H);
			}

			// C2) the viewport's Virtual Texture view mode (RVT 2.0 step 5): the page map of the landscape, then the same after a
			// sculpt stroke with a one-page budget, so the stale pages stay stale for a few frames and show their mark.
			{
				for (int i = 0; i < 40 && drv.manager()->stats().dirty > 0; ++i) sceneTick();
				drv.setDebugView(true);
				r->SetViewMode(HE::ViewMode::RvtDebug);
				sceneTick();                                                                 // the table again, with the marks column
				std::vector<uint8_t> dbgClean, dbgStale, lit;
				bool ok2 = capture(dbgClean);
				auto di = drv.debugInfo();
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTDRIVER debug view: clean state: %u resident, %u stale (grid %d x %d)", di.resident, di.stale, di.gridSide, di.gridSide);
				HE::landscape::RvtLandscape::Settings slow = cfg; slow.maxPagesPerFrame = 1; drv.setSettings(slow);
				TerrainComponent& tc = wreg.get<TerrainComponent>(land);
				TerrainSculpt::ensureHeights(tc);
				const float cx = -30.0f, cz = 25.0f, rad = 14.0f;
				const float step = tc.sizeX / float(tc.resolution - 1);
				for (uint32_t zi = 0; zi < tc.resolution; ++zi)
					for (uint32_t xi = 0; xi < tc.resolution; ++xi)
					{
						const float x = -tc.sizeX * 0.5f + float(xi) * step, z = -tc.sizeZ * 0.5f + float(zi) * step;
						const float d = std::sqrt((x - cx) * (x - cx) + (z - cz) * (z - cz)) / rad;
						if (d < 1.0f) tc.sculptHeights[size_t(zi) * tc.resolution + xi] += 4.0f * 0.5f * (1.0f + std::cos(d * 3.14159265f));
					}
				TerrainSculpt::markRegionDirty(tc, cx - rad - step, cz - rad - step, cx + rad + step, cz + rad + step);
				TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
				drv.tick(*m_editorWorld, camPos);                                            // marks the pages, paints one
				ok2 = ok2 && capture(dbgStale);
				di = drv.debugInfo();
				unsigned grid2 = 0; for (uint8_t c : di.grid) grid2 += c == 2 ? 1u : 0u;
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTDRIVER debug view: after a stroke (1 page per frame): %u stale pages in the manager, %u stale cells in the mip-0 grid", di.stale, grid2);
				double mDbg = 0; unsigned xDbg = 0;
				if (ok2) diffStats(dbgClean, dbgStale, mDbg, xDbg);
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTDRIVER debug view: clean vs stale picture mean %.2f /255 (max %u), inside the stroke %.2f  [stale marks change the picture]",
				            mDbg, xDbg, ok2 ? regionMean(dbgClean, dbgStale, cx, cz, rad) : 0.0);
				if (ok2) { writeBMP(m_dumpPath + ".rvt_drv_debug_clean.bmp", dbgClean, W, H); writeBMP(m_dumpPath + ".rvt_drv_debug_stale.bmp", dbgStale, W, H); }
				// the debug view off again: the same pages, no marks, the picture is the normal one
				for (int i = 0; i < 60 && drv.manager()->stats().dirty > 0; ++i) sceneTick();
				drv.setSettings(cfg);
				drv.setDebugView(false);
				r->SetViewMode(HE::ViewMode::Lit);
				sceneTick();
			}

			// D) a paint stroke on layer 2, 10 m radius
			{
				TerrainComponent& tc = wreg.get<TerrainComponent>(land);
				TerrainPaint::ensureWeightmap(tc);
				for (int i = 0; i < 3; ++i) sceneTick();      // the allocation of a weightmap is itself a change (all): let it settle
				for (int i = 0; i < 60 && drv.manager()->stats().dirty > 0; ++i) sceneTick();
				const float px_ = -25.0f, pz_ = 20.0f, prad = 10.0f, pfall = 4.0f;
				TerrainPaint::paint(tc, px_, pz_, 2, prad, pfall, 1.0f);
				TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
				const float reach = prad + pfall + tc.sizeX / float(tc.weightRes) * 2.0f;
				const uint32_t expect = residentTouching(glm::vec2(centre.x + px_ - reach, centre.z + pz_ - reach), glm::vec2(centre.x + px_ + reach, centre.z + pz_ + reach));
				std::vector<uint8_t> staleP, afterP, afterDirectP;
				bool okP = capture(staleP);
				st = drv.tick(*m_editorWorld, camPos);
				uint32_t painted = st.pagesPainted;
				for (int i = 0; i < 40 && drv.manager()->stats().dirty > 0; ++i) painted += sceneTick().pagesPainted;
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTDRIVER paint stroke: %u pages marked stale (independent count about %u), %u repainted, %u still dirty",
				            st.pagesStale, expect, painted, drv.manager()->stats().dirty);
				okP = okP && capture(afterP) && captureDirect(afterDirectP);
				double mStale = 0, mFresh = 0; unsigned xs = 0, xf = 0;
				if (okP) { diffStats(afterDirectP, staleP, mStale, xs); diffStats(afterDirectP, afterP, mFresh, xf); }
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTDRIVER paint stroke picture: own material vs stale pages mean %.2f (max %u), vs repainted pages mean %.2f (max %u); inside the stroke: stale %.2f, repainted %.2f",
				            mStale, xs, mFresh, xf, okP ? regionMean(afterDirectP, staleP, -25.0f, 20.0f, 14.0f) : 0.0, okP ? regionMean(afterDirectP, afterP, -25.0f, 20.0f, 14.0f) : 0.0);
			}

			// E) the camera moves 30 m with a 40 m near radius: only pages that came into view are painted, none are stale, never more
			// than the budget in one frame
			{
				cfg.nearRadiusM = wreg.get<TerrainComponent>(land).sizeX > 200.0f ? 48.0f : 40.0f;
				drv.setSettings(cfg);
				uint32_t settle = 0;
				for (int i = 0; i < 30; ++i) settle += sceneTick().pagesPainted;      // the ring around the start position
				const uint32_t resident0 = drv.manager()->stats().resident;
				camPos.x += 30.0f;
				uint32_t painted = 0, stale0 = 0, perFrame = 0;
				for (int i = 0; i < 30; ++i) { st = sceneTick(); painted += st.pagesPainted; stale0 += st.pagesStale; perFrame = std::max(perFrame, st.pagesPainted); }
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTDRIVER camera +30 m (near radius 40 m): %u pages to settle the start, then %u painted for the move (at most %u in one frame, budget %u), %u marked stale (expected 0), resident %u -> %u",
				            settle, painted, perFrame, cfg.maxPagesPerFrame, stale0, resident0, drv.manager()->stats().resident);
			}

			// F) a change of the landscape material's parameters: the view graphs cannot be patched, the driver starts over
			{
				// the snow line: the slot of the parameter by NAME (a sync lays the block out like the parent's, slot 0 is not it)
				MaterialAsset* ma = contentManager().getMaterialMutable(directMat);
				size_t snowSlot = ~size_t(0);
				if (ma)
					for (size_t i = 0; i < ma->graphParamNames.size(); ++i)
						if (ma->graphParamNames[i] == HE::kAutoLandscapeParamSnowHeight) snowSlot = i * 4;
				if (ma && snowSlot < ma->shaderParamData.size())
				{
					const float before = ma->shaderParamData[snowSlot];
					ma->shaderParamData[snowSlot] += 15.0f;
					contentManager().syncMaterialInstance(directMat);
					HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTDRIVER material: snow line %.1f -> %.1f, after sync %.1f (slot %zu of %zu floats, parent '%s')", before, before + 15.0f, ma->shaderParamData[snowSlot], snowSlot, ma->shaderParamData.size(), ma->parentMaterialPath.c_str());
					r->InvalidateMaterial(directMat);
					bool rescanned = false; uint32_t painted = 0, liveOnly = 0, rebuilds = 0, staleF = 0, staleL[3] = { 0, 0, 0 }; int refill = 0;
					for (; refill < 300; ++refill)
					{
						st = sceneTick(); rescanned = rescanned || st.rescanned; painted += st.pagesPainted;
							liveOnly += st.liveOnlyChanges; rebuilds += st.pageRebuilds; staleF += st.pagesStale;
							for (int k = 0; k < 3; ++k) staleL[k] += st.layersStale[k];
						if (refill > 2 && drv.active() && drv.manager() && drv.manager()->stats().wantedMissing == 0 && drv.manager()->stats().dirty == 0) break;
					}
					std::vector<uint8_t> a, b;
					bool okF = captureDirect(a) && capture(b);
					double mF = 0; unsigned xF = 0;
					if (okF) diffStats(a, b, mF, xF);
					HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTDRIVER material parameter change (snow line, after the Read; expected: no re-attach, 0 rebuilds, 0 stale, 0 painted, 1+ live-only): re-attached %s, %u page rebuild(s), %u stale (layers colour/normal/AO+rough: %u/%u/%u), %u painted over %d frames, %u live-only change(s), pages vs own material mean %.2f (max %u)",
					            rescanned ? "yes" : "NO", rebuilds, staleF, staleL[0], staleL[1], staleL[2], painted, refill, liveOnly, mF, xF);
				}
				// ... and the rock slope is BEFORE the Write node: the page materials are rebuilt in place (no re-attach) and the
				// resident pages repainted.
				{
					MaterialAsset* ma2 = contentManager().getMaterialMutable(directMat);
					size_t rockSlot = ~size_t(0);
					if (ma2)
						for (size_t i = 0; i < ma2->graphParamNames.size(); ++i)
							if (ma2->graphParamNames[i] == HE::kAutoLandscapeParamRockSlope) rockSlot = i * 4;
					if (ma2 && rockSlot < ma2->shaderParamData.size())
					{
						if (std::find(ma2->instanceOverriddenParams.begin(), ma2->instanceOverriddenParams.end(), HE::kAutoLandscapeParamRockSlope) == ma2->instanceOverriddenParams.end())
							ma2->instanceOverriddenParams.push_back(HE::kAutoLandscapeParamRockSlope);
						ma2->shaderParamData[rockSlot] += 0.08f;
						contentManager().syncMaterialInstance(directMat);
						r->InvalidateMaterial(directMat);
						bool rescanned = false; uint32_t painted = 0, liveOnly = 0, rebuilds = 0, staleF = 0, staleL[3] = { 0, 0, 0 }; int refill = 0;
						for (; refill < 300; ++refill)
						{
							st = sceneTick(); rescanned = rescanned || st.rescanned; painted += st.pagesPainted;
							liveOnly += st.liveOnlyChanges; rebuilds += st.pageRebuilds; staleF += st.pagesStale;
							for (int k = 0; k < 3; ++k) staleL[k] += st.layersStale[k];
							if (refill > 2 && drv.active() && drv.manager() && drv.manager()->stats().wantedMissing == 0 && drv.manager()->stats().dirty == 0) break;
						}
						std::vector<uint8_t> a, b;
						const bool okF = captureDirect(a) && capture(b);
						double mF = 0; unsigned xF = 0;
						if (okF) diffStats(a, b, mF, xF);
						HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTDRIVER material parameter change (rock slope, before the Write; expected: no re-attach, 1 rebuild, only the layers whose Write pins read it stale and painted): re-attached %s, %u page rebuild(s), %u stale (layers colour/normal/AO+rough: %u/%u/%u), %u painted over %d frames, %u live-only change(s), pages vs own material mean %.2f (max %u)",
						            rescanned ? "yes" : "NO", rebuilds, staleF, staleL[0], staleL[1], staleL[2], painted, refill, liveOnly, mF, xF);
					}
				}
				// G) per-layer stale flags (RVT 2.0 step 8): every shipped Auto Landscape parameter feeds the layer blend, which all three
				// layers read, so none of them can show a single layer. A witness parameter can: a "Witness Rough" float is multiplied into
				// the graph in front of the Write node's Roughness pin only. Editing the graph starts the segment over (a graph edit);
				// moving the parameter afterwards must mark the AO/roughness layer of the resident pages and no other layer.
				{
					const MaterialAsset* inst = contentManager().getMaterial(directMat);
					const HE::UUID parentId = inst ? contentManager().loadAsset(inst->parentMaterialPath) : HE::UUID{};
					MaterialAsset* parent = parentId != HE::UUID{} ? contentManager().getMaterialMutable(parentId) : nullptr;
					HE::MaterialGraph g;
					bool edited = false;
					if (parent && materialGraphFromJson(parent->nodeGraphJson, g))
					{
						int writeId = 0, srcNode = 0, srcPin = 0;
						for (const HE::MatGraphNode& n : g.nodes) if (n.type == HE::MatNodeType::RvtWrite) writeId = n.id;
						for (const HE::MatGraphLink& l : g.links)
							if (l.dstNode == writeId && l.dstPin == HE::kRvtWriteRoughnessPin) { srcNode = l.srcNode; srcPin = l.srcPin; }
						if (writeId != 0 && srcNode != 0)
						{
							const int pf = g.addNode(HE::MatNodeType::ParamFloat);
							g.findNode(pf)->s = "Witness Rough";
							g.findNode(pf)->p[0] = 1.0f;
							const int mul = g.addNode(HE::MatNodeType::Multiply);
							g.connect(srcNode, srcPin, mul, 0);
							g.connect(pf, 0, mul, 1);
							g.connect(mul, 0, writeId, HE::kRvtWriteRoughnessPin);
							parent->nodeGraphJson = materialGraphToJson(g);
							contentManager().regenerateMaterialFromGraph(parentId);
							contentManager().syncMaterialInstance(directMat);
							r->InvalidateMaterial(parentId);
							r->InvalidateMaterial(directMat);
							edited = true;
						}
					}
					if (!edited) HE_LOG_WARN(Editor, "EditorApplication: HE_DUMP_RVTDRIVER layers: could not add the witness parameter");
					else
					{
						bool rescanned = false; int refill = 0;
						for (; refill < 300; ++refill)
						{
							st = sceneTick(); rescanned = rescanned || st.rescanned;
							if (refill > 2 && drv.active() && drv.manager() && drv.manager()->stats().wantedMissing == 0 && drv.manager()->stats().dirty == 0) break;
						}
						MaterialAsset* ma3 = contentManager().getMaterialMutable(directMat);
						size_t slot = ~size_t(0);
						if (ma3)
							for (size_t i = 0; i < ma3->graphParamNames.size(); ++i)
								if (ma3->graphParamNames[i] == "Witness Rough") slot = i * 4;
						if (ma3 && slot < ma3->shaderParamData.size())
						{
							if (std::find(ma3->instanceOverriddenParams.begin(), ma3->instanceOverriddenParams.end(), "Witness Rough") == ma3->instanceOverriddenParams.end())
								ma3->instanceOverriddenParams.push_back("Witness Rough");
							ma3->shaderParamData[slot] = 0.35f;
							contentManager().syncMaterialInstance(directMat);
							r->InvalidateMaterial(directMat);
							const HE::rvt::Stats before = drv.manager()->stats();
							bool reattached = false; uint32_t painted = 0, rebuilds = 0, staleF = 0, staleL[3] = { 0, 0, 0 }, maxDirty[3] = { 0, 0, 0 };
							int frames = 0;
							for (; frames < 300; ++frames)
							{
								st = sceneTick(); reattached = reattached || st.rescanned; painted += st.pagesPainted;
								rebuilds += st.pageRebuilds; staleF += st.pagesStale;
								for (int k = 0; k < 3; ++k) { staleL[k] += st.layersStale[k]; maxDirty[k] = std::max(maxDirty[k], drv.manager()->stats().dirtyLayer[k]); }
								if (frames > 2 && drv.active() && drv.manager() && drv.manager()->stats().wantedMissing == 0 && drv.manager()->stats().dirty == 0) break;
							}
							HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTDRIVER layers (Witness Rough, only in front of the Roughness pin; expected: no re-attach, 1 rebuild, stale in the AO+rough layer only, colour/normal 0): re-attached %s, %u page rebuild(s), %u page(s) marked stale, per layer colour/normal/AO+rough marked %u/%u/%u, stale at the start %u/%u/%u and at most at once %u/%u/%u (of %u resident), %u painted over %d frames, 0 still dirty %s",
							            reattached ? "yes" : "NO", rebuilds, staleF, staleL[0], staleL[1], staleL[2], before.dirtyLayer[0], before.dirtyLayer[1], before.dirtyLayer[2], maxDirty[0], maxDirty[1], maxDirty[2],
							            before.resident, painted, frames, drv.manager()->stats().dirty == 0 ? "yes" : "NO");
						}
						else HE_LOG_WARN(Editor, "EditorApplication: HE_DUMP_RVTDRIVER layers: the witness parameter has no slot (re-attached %s)", rescanned ? "yes" : "no");
					}
				}
			}
			// HE_DUMP_RVTDRIVER_MIRRORSHOT=<prefix> (with HE_DUMP_AUTOLANDMIRROR=1 and GI reflections on): the mirrors of the
			// auto-landscape witness from its camera, once with the landscape's own colour in the GI (the swap paused: the
			// per-layer means) and once drawn from the pages (the GI reads the RVT at the hit): <prefix>.own.bmp / .rvt.bmp.
			if (const char* ms = std::getenv("HE_DUMP_RVTDRIVER_MIRRORSHOT"); ms && *ms)
			{
				EditorCameraOverride mc;
				mc.active = true; mc.editorIcons = false; mc.fovDegrees = 60.0f; mc.nearPlane = 0.1f; mc.farPlane = 4000.0f;
				mc.position = glm::vec3(-40.0f, 304.0f, 14.0f);
				const float pitch = glm::radians(-4.0f);
				mc.view = glm::lookAt(mc.position, mc.position + glm::vec3(0.0f, std::sin(pitch), -std::cos(pitch)), glm::vec3(0.0f, 1.0f, 0.0f));
				camPos = mc.position;
				// The pages this view reads: rendered frames from this camera report them (the feedback), ticks paint them.
				std::vector<uint8_t> warm;
				for (int i = 0; i < 120; ++i) { r->RenderSceneImage(mc, W, H, warm); sceneTick(); }
				std::vector<uint8_t> own, pages;
				drv.pauseSwap(true);
				const bool okOwn = r->RenderSceneImage(mc, W, H, own);
				drv.pauseSwap(false);
				const bool okPages = r->RenderSceneImage(mc, W, H, pages);
				if (okOwn)   writeBMP(std::string(ms) + ".own.bmp", own, W, H);
				if (okPages) writeBMP(std::string(ms) + ".rvt.bmp", pages, W, H);
				// (With HE_GI_RVT_MAP=1 the mirrors of .rvt.bmp show the page map instead: the mip each reflection reads.)
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTDRIVER mirror shot: own %s, pages %s (%s.*.bmp)", okOwn ? "ok" : "FAILED",
				            okPages ? "ok" : "FAILED", ms);
			}
			drv.detach();
			normalFrames("end");
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTDRIVER done: %llu pages painted in total, detached", static_cast<unsigned long long>(drv.pagesPaintedTotal()));
		}
	}
	// HE_DUMP_RVTTILES=1 (Thema 333 step 5, with HE_DUMP_AUTOLAND=1 and HE_DUMP_AUTOLANDSIZE=128): four 128 m landscapes side by side
	// (2 x 2, one smooth ground across them) as a STAND-IN for the tiles of a tiled landscape, each its own volume in one pool.
	// (The real tiles of Thema 326, LandscapeStore and kLandscapeFS, are not on this branch.) Checks: all four fill from the
	// one pool, one attach per frame; the lit picture against the landscapes' own material, seam strips against the interior;
	// a stroke inside one tile repaints only that tile's pages, a stroke across a border both tiles'; destroying one tile frees
	// exactly its volume; walking away and back registers no material; a pool that is too small settles instead of thrashing.
	if (const char* tv = std::getenv("HE_DUMP_RVTTILES"); tv && *tv && *tv != '0' && m_editorWorld && r && r->GetCapabilities().supportsRvt)
	{
		auto& wreg = m_editorWorld->registry();
		entt::entity land = entt::null;
		for (auto [e, tc] : wreg.view<TerrainComponent>().each())
			if (!wreg.all_of<TerrainChunkComponent>(e)) { land = e; break; }
		if (land == entt::null || !wreg.all_of<MaterialComponent>(land))
			HE_LOG_WARN(Editor, "EditorApplication: HE_DUMP_RVTTILES: no landscape with a material");
		else
		{
			constexpr float kTile = 128.0f;
			const auto groundAt = [](float x, float z) { return 5.0f * std::sin(x * 0.045f) * std::cos(z * 0.038f) + 3.0f * std::sin(0.11f * x + 0.09f * z); };
			std::vector<entt::entity> tiles{ land };
			for (int k = 1; k < 4; ++k)
			{
				const entt::entity e = m_editorWorld->createEntity("Tile");
				wreg.emplace<TransformComponent>(e, wreg.get<TransformComponent>(land));
				TerrainComponent copy = wreg.get<TerrainComponent>(land);
				copy.builtRes = 0; copy.builtChunksPerSide = 0; copy.weightmapTextureId = HE::UUID{}; copy.rvtJournal.clear();
				wreg.emplace<TerrainComponent>(e, std::move(copy));
				wreg.emplace<MaterialComponent>(e, wreg.get<MaterialComponent>(land));
				tiles.push_back(e);
			}
			const HE::UUID directMat = wreg.get<MaterialComponent>(land).materialAssetId;
			const float baseY = wreg.get<TransformComponent>(land).position.y;
			const auto centreOf = [&](int k) { return glm::vec2((float(k % 2) - 0.5f) * kTile, (float(k / 2) - 0.5f) * kTile); };
			for (int k = 0; k < 4; ++k)
			{
				TransformComponent& tf = wreg.get<TransformComponent>(tiles[size_t(k)]);
				tf.position = glm::vec3(centreOf(k).x, baseY, centreOf(k).y);
				tf.dirty = true;
				TerrainComponent& tc = wreg.get<TerrainComponent>(tiles[size_t(k)]);
				tc.sizeX = tc.sizeZ = kTile;
				tc.resolution = 129;
				tc.heightScale = 0.0f;
				tc.sculptHeights.assign(size_t(129) * 129, 0.0f);
				for (uint32_t zi = 0; zi < 129; ++zi)
					for (uint32_t xi = 0; xi < 129; ++xi)
						tc.sculptHeights[size_t(zi) * 129 + xi] = groundAt(centreOf(k).x - kTile * 0.5f + float(xi), centreOf(k).y - kTile * 0.5f + float(zi));
				tc.dirty = true;
			}
			HE::propagateTransformsFull(*m_editorWorld);
			TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
			TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);

			HE::landscape::RvtLandscape drv(contentManager(), *r);
			HE::landscape::RvtLandscape::Settings cfg;
			cfg.nearRadiusM = 160.0f;
			cfg.activationRadiusM = 400.0f;
			drv.setSettings(cfg);
			glm::vec3 camPos(0.0f, baseY + 225.0f, 0.0f);
			const auto sceneTick = [&]() {
				TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
				return drv.tick(*m_editorWorld, camPos);
			};
			constexpr uint32_t W = 1024, H = 1024;
			const auto lookDown = [&]() {
				EditorCameraOverride cam;
				cam.active = true; cam.editorIcons = false; cam.fovDegrees = 60.0f; cam.nearPlane = 0.1f; cam.farPlane = 3000.0f;
				cam.position = glm::vec3(0.0f, baseY + 225.0f, 0.0f);
				cam.view = glm::lookAt(cam.position, cam.position + glm::vec3(0.0f, -1.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
				return cam;
			};
			const float mpp = 2.0f * 225.0f * std::tan(glm::radians(30.0f)) / float(H);   // metres per pixel of lookDown()
			const auto capture = [&](std::vector<uint8_t>& img) { return r->RenderSceneImage(lookDown(), W, H, img) && img.size() == size_t(W) * H * 4; };
			const auto residentOf = [&](uint16_t vol, glm::vec2 mn, glm::vec2 mx) {
				uint32_t n = 0;
				const HE::rvt::RvtManager& m = *drv.manager();
				if (!m.hasVolume(vol)) return n;
				const HE::rvt::VolumeLayout& L = m.layout(vol);
				for (int mip = 0; mip < L.mipCount(); ++mip)
					for (int y = 0; y < L.pagesPerSide(mip); ++y)
						for (int x = 0; x < L.pagesPerSide(mip); ++x)
						{
							glm::vec2 a, b;
							L.pageRect(mip, x, y, a, b, true);
							if (m.isResident(HE::rvt::PageKey{ vol, uint8_t(mip), uint16_t(x), uint16_t(y) }) &&
							    !(b.x <= mn.x || a.x >= mx.x || b.y <= mn.y || a.y >= mx.y)) ++n;
						}
				return n;
			};
			const glm::vec2 everything(-1.0e6f), everywhere(1.0e6f);

			// A) the fill: one attach per frame, nearest first, one pool
			HE::landscape::RvtLandscape::FrameStats st;
			int frames = 0; uint32_t maxAttach = 0, totalAttach = 0, painted = 0;
			const auto activeCount = [&]() { uint32_t a = 0; for (auto t : tiles) a += drv.active(t) ? 1u : 0u; return a; };
			for (; frames < 600; ++frames)
			{
				if (frames > 0 && activeCount() == 4u) break;
				st = sceneTick();
				maxAttach = std::max(maxAttach, st.attaches); totalAttach += st.attaches; painted += st.pagesPainted;
			}
			uint32_t activeTiles = 0; for (auto t : tiles) activeTiles += drv.active(t) ? 1u : 0u;
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTTILES fill: %u of 4 tiles drawn from pages after %d frames, %u attaches (at most %u in a frame), %u pages painted, %u resident in one pool of %u, %u materials registered",
			            activeTiles, frames, totalAttach, maxAttach, painted, drv.manager()->stats().resident, drv.settings().poolSlots, drv.materialsRegistered());
			for (int k = 0; k < 4; ++k)
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTTILES   tile %d: volume %u, %u pages resident", k, unsigned(drv.volumeOf(tiles[size_t(k)])), residentOf(drv.volumeOf(tiles[size_t(k)]), everything, everywhere));

			// B) the picture, with seam strips: |world x| < 1 or |world z| < 1 is where tiles meet (the ground is continuous there)
			std::vector<uint8_t> direct, pages;
			drv.pauseSwap(true);
			bool ok = capture(direct);
			drv.pauseSwap(false);
			ok = ok && capture(pages) && capture(pages);
			if (ok)
			{
				double sumAll = 0, sumSeam = 0, sumInner = 0; size_t nAll = 0, nSeam = 0, nInner = 0; unsigned mx = 0;
				for (uint32_t py = 0; py < H; ++py)
					for (uint32_t pxl = 0; pxl < W; ++pxl)
					{
						const float wx = (float(pxl) + 0.5f - float(W) * 0.5f) * mpp, wz = (float(py) + 0.5f - float(H) * 0.5f) * mpp;
						if (std::fabs(wx) > kTile - 2.0f || std::fabs(wz) > kTile - 2.0f) continue;     // the outer edge of the 2 x 2 area
						const size_t i = (size_t(py) * W + pxl) * 4;
						unsigned d = 0;
						for (size_t c = 0; c < 3; ++c) d = std::max(d, static_cast<unsigned>(std::abs(int(direct[i + c]) - int(pages[i + c]))));
						sumAll += d; ++nAll; mx = std::max(mx, d);
						if (std::fabs(wx) < 1.0f || std::fabs(wz) < 1.0f) { sumSeam += d; ++nSeam; }
						else if (std::fabs(wx) > 8.0f && std::fabs(wz) > 8.0f) { sumInner += d; ++nInner; }
					}
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTTILES picture %ux%u of the 2 x 2 area (%.2f m per pixel): own material vs pages mean %.2f /255 (max %u); inside the tiles %.2f, in the seam strips (+-1 m at the borders) %.2f",
				            W, H, mpp, sumAll / double(nAll), mx, nInner ? sumInner / double(nInner) : 0.0, nSeam ? sumSeam / double(nSeam) : 0.0);
				writeBMP(m_dumpPath + ".rvt_tiles_pages.bmp", pages, W, H);
				writeBMP(m_dumpPath + ".rvt_tiles_direct.bmp", direct, W, H);
			}

			// C) a stroke: a bump of 8 m, radius 12 m, at a WORLD position; every tile it reaches edits its own heights
			const auto stroke = [&](glm::vec2 c, float rad, std::vector<int>& touched) {
				touched.clear();
				for (int k = 0; k < 4; ++k)
				{
					TerrainComponent& tc = wreg.get<TerrainComponent>(tiles[size_t(k)]);
					const glm::vec2 o = centreOf(k);
					if (c.x + rad < o.x - kTile * 0.5f || c.x - rad > o.x + kTile * 0.5f || c.y + rad < o.y - kTile * 0.5f || c.y - rad > o.y + kTile * 0.5f) continue;
					TerrainSculpt::ensureHeights(tc);
					for (uint32_t zi = 0; zi < tc.resolution; ++zi)
						for (uint32_t xi = 0; xi < tc.resolution; ++xi)
						{
							const float wx = o.x - kTile * 0.5f + float(xi), wz = o.y - kTile * 0.5f + float(zi);
							const float d = std::sqrt((wx - c.x) * (wx - c.x) + (wz - c.y) * (wz - c.y)) / rad;
							if (d < 1.0f) tc.sculptHeights[size_t(zi) * tc.resolution + xi] += 8.0f * 0.5f * (1.0f + std::cos(d * 3.14159265f));
						}
					TerrainSculpt::markRegionDirty(tc, c.x - o.x - rad - 1.0f, c.y - o.y - rad - 1.0f, c.x - o.x + rad + 1.0f, c.y - o.y + rad + 1.0f);
					touched.push_back(k);
				}
				TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
			};
			for (int pass = 0; pass < 2; ++pass)
			{
				const glm::vec2 c = pass == 0 ? glm::vec2(-90.0f, -90.0f) : glm::vec2(0.0f, -60.0f);      // inside tile 0 / across the border of tiles 0 and 1
				std::vector<int> touched;
				for (int i = 0; i < 40 && drv.manager()->stats().dirty > 0; ++i) sceneTick();
				stroke(c, 12.0f, touched);
				uint32_t expect = 0;
				for (int k : touched)
				{
					const glm::vec2 o = centreOf(k);
					(void)o;
					expect += residentOf(drv.volumeOf(tiles[size_t(k)]), c - glm::vec2(12.0f + 1.0f), c + glm::vec2(12.0f + 1.0f));
				}
				st = drv.tick(*m_editorWorld, camPos);
				uint32_t repainted = st.pagesPainted;
				for (int i = 0; i < 40 && drv.manager()->stats().dirty > 0; ++i) repainted += sceneTick().pagesPainted;
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTTILES stroke %s: reached %zu tile(s), %u pages marked stale (independent count over those tiles %u), %u repainted, %u still stale",
				            pass == 0 ? "inside tile 0" : "across the border of tiles 0 and 1", touched.size(), st.pagesStale, expect, repainted, drv.manager()->stats().dirty);
			}

			// D) one tile is destroyed: exactly its volume goes
			{
				const uint16_t vol3 = drv.volumeOf(tiles[3]);
				const uint32_t own = residentOf(vol3, everything, everywhere);
				const uint32_t before = drv.manager()->stats().resident;
				m_editorWorld->destroyEntity(tiles[3]);
				st = sceneTick();
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTTILES tile 3 destroyed: %u pages resident before (tile 3 held %u), %u after (expected %u), %zu segment(s), %u drawn from pages, free slots %u",
				            before, own, drv.manager()->stats().resident, before - own, drv.segmentCount(), st.activeSegments, drv.manager()->freeSlots());
			}

			// E) walking away and back: pages and tables come and go, materials do not
			{
				const uint32_t mats0 = drv.materialsRegistered();
				const glm::vec3 camHome = camPos;
				camPos.x = 5000.0f;                                                       // beyond every activation radius
				for (int i = 0; i < 5; ++i) st = sceneTick();
				const uint32_t resAway = drv.manager()->stats().resident;
				const uint32_t activeAway = st.activeSegments;
				camPos = camHome;
				int back = 0;
				for (; back < 600; ++back)
				{
					st = sceneTick();
					uint32_t a = 0; for (int k = 0; k < 3; ++k) a += drv.active(tiles[size_t(k)]) ? 1u : 0u;
					if (a == 3) break;
				}
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTTILES away and back: %u pages resident and %u tile(s) drawn from pages while away, 3 tiles drawn again after %d frames, materials registered %u -> %u (expected equal)",
				            resAway, activeAway, back, mats0, drv.materialsRegistered());
			}
			drv.detach();

			// F) a pool that is too tinyDrv: it fills, says so, and a static view then paints nothing
			{
				HE::landscape::RvtLandscape tinyDrv(contentManager(), *r);
				HE::landscape::RvtLandscape::Settings sc = cfg;
				sc.poolSlots = 40;
				tinyDrv.setSettings(sc);
				const auto tick2 = [&]() { TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r); return tinyDrv.tick(*m_editorWorld, camPos); };
				for (int i = 0; i < 40; ++i) tick2();
				const HE::rvt::Stats before = tinyDrv.manager() ? tinyDrv.manager()->stats() : HE::rvt::Stats{};
				uint32_t paintedLater = 0;
				for (int i = 0; i < 30; ++i) paintedLater += tick2().pagesPainted;
				const HE::rvt::Stats after = tinyDrv.manager() ? tinyDrv.manager()->stats() : HE::rvt::Stats{};
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RVTTILES pool of 40 pages for 3 tiles: %u resident, %u evictions after the fill, then %u pages painted in 30 static frames and %u more evictions (expected 0 and 0), starved %u",
				            before.resident, before.evictions, paintedLater, after.evictions - before.evictions, after.starved);
				tinyDrv.detach();
			}
		}
	}
	// HE_DUMP_AUTOLANDSAVE=<file.hescene> (Thema 228): the HE_DUMP_AUTOLAND witness world written out as a scene, so a
	// scratch project can hold an Auto Landscape for HE_DUMP_HLODEXPORT and a real export (the water witness has its own
	// HE_DUMP_SAVESCENE).
	if (const char* sv = std::getenv("HE_DUMP_AUTOLANDSAVE"); sv && *sv && m_editorWorld)
	{
		// The witness's material only exists in memory: it goes into the project's Content (same id) or the saved scene
		// would name a material the project does not have.
		for (const auto e : m_editorWorld->registry().view<TerrainComponent, MaterialComponent>())
		{
			const HE::UUID mid = m_editorWorld->registry().get<MaterialComponent>(e).materialAssetId;
			if (const MaterialAsset* ma = contentManager().getMaterial(mid))
			{
				MaterialAsset copy = *ma;
				copy.path = "Materials/AutoLandscapeWitness.hasset";
				const bool wrote = contentManager().saveAsset(copy);
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_AUTOLANDSAVE material %s", wrote ? "saved" : "FAILED to save");
			}
		}
		// A game needs a main camera: one at the witness camera's place (HE_DUMP_CAMX/Y/Z, looking along HE_DUMP_PITCH).
		{
			auto& reg = m_editorWorld->registry();
			const auto envF = [](const char* k, float d) { const char* v = std::getenv(k); return v && *v ? static_cast<float>(std::atof(v)) : d; };
			const auto cam = m_editorWorld->createEntity("AutoLandscapeCamera");
			auto& t = reg.emplace_or_replace<TransformComponent>(cam);
			t.position = glm::vec3(static_cast<float>(envF("HE_DUMP_CAMX", 0.0f)), static_cast<float>(envF("HE_DUMP_CAMY", 2.0f)),
			                       static_cast<float>(envF("HE_DUMP_CAMZ", 0.0f)));
			t.rotation = glm::vec3(static_cast<float>(envF("HE_DUMP_PITCH", 22.0f)), static_cast<float>(envF("HE_DUMP_YAW", 0.0f)), 0.0f);
			CameraComponent cc; cc.isMain = true; cc.farPlane = 5000.0f;
			reg.emplace<CameraComponent>(cam, cc);
		}
		SceneSerializer saver;
		const bool saved = saver.save(*m_editorWorld, sv, SerializeFormat::JSON);
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_AUTOLANDSAVE %s -> %s", saved ? "wrote" : "FAILED to write", sv);
	}
	// HE_DUMP_HLODEXPORT=<dir> (Thema 228): what the export dialog does for the far landscape, on the open project: every
	// scene under Content/ is loaded into a scratch world and its Auto Landscapes are baked (HE_DUMP_HLODBUDGET = MB,
	// default 512). The assets go to <dir>/<their addressed path> and <dir>/index.txt lists them ("<hi> <lo> <type> <path>",
	// ids in hex) for HE_REACH_EXTRA of the export bench; the log has the same lines the export log would have.
	if (const char* hx = std::getenv("HE_DUMP_HLODEXPORT"); hx && *hx && m_editorWorld && r && m_projectLoaded)
	{
		namespace fs = std::filesystem;
		const fs::path outDir(hx);
		std::error_code ec;
		fs::create_directories(outDir, ec);
		const fs::path root = fs::path(m_projectManager.currentProject().path).parent_path();
		HE::landscape::HlodExportOptions o;
		if (const char* hb = std::getenv("HE_DUMP_HLODBUDGET"); hb && *hb)
			o.budgetBytes = static_cast<uint64_t>(std::max(1, std::atoi(hb))) << 20;
		std::vector<HE::landscape::HlodAssetBlob> blobs;
		std::vector<HE::UUID> seen;
		HE::landscape::HlodExportStats total;
		fs::recursive_directory_iterator it(root / "Content", fs::directory_options::skip_permission_denied, ec), end;
		for (; !ec && it != end; it.increment(ec))
		{
			if (!it->is_regular_file(ec) || it->path().extension() != ".hescene") continue;
			HorizonWorld w;
			SceneSerializer ser;
			if (!ser.load(w, it->path(), SerializeFormat::JSON)) continue;
			const std::string label = it->path().filename().string();
			const HE::landscape::HlodExportStats st = HE::landscape::bakeWorldLandscapes(
				w, m_editorWorld.get(), contentManager(), *r, o, blobs, seen,
				[&](const std::string& s) { HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_HLODEXPORT %s: %s", label.c_str(), s.c_str()); });
			total.terrains += st.terrains; total.chunks += st.chunks; total.skipped += st.skipped; total.ms += st.ms;
			total.downscaled += st.downscaled; total.plannedBytes += st.plannedBytes;
		}
		std::ofstream index(outDir / "index.txt");
		uint64_t bytes = 0;
		for (const HE::landscape::HlodAssetBlob& b : blobs)
		{
			const fs::path file = outDir / b.relPath;
			fs::create_directories(file.parent_path(), ec);
			std::ofstream f(file, std::ios::binary);
			f.write(reinterpret_cast<const char*>(b.bytes.data()), static_cast<std::streamsize>(b.bytes.size()));
			bytes += b.bytes.size();
			char line[256];
			std::snprintf(line, sizeof(line), "%016llx %016llx %u ", static_cast<unsigned long long>(b.id.hi),
			              static_cast<unsigned long long>(b.id.lo), static_cast<unsigned>(b.type));
			index << line << b.relPath << "\n";
		}
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_HLODEXPORT %u landscape(s), %u chunk(s) baked, %u skipped, %u below what the screen wants, "
		            "%zu asset file(s), %.1f MiB raw loose, planned cooked %.1f MiB, %.0f ms",
		            total.terrains, total.chunks, total.skipped, total.downscaled, blobs.size(),
		            double(bytes) / (1024.0 * 1024.0), double(total.plannedBytes) / (1024.0 * 1024.0), total.ms);
	}
	// HE_DUMP_HLODFAR=<side> (Thema 228): the baked far landscape against the real one. The landscape's LOD distances are
	// pulled in (HE_DUMP_HLODFARSCALE, default 0.1) so the chunks draw their far levels at the witness camera; the
	// frame with the real material goes to <dump>.far_real.bmp, then every chunk is baked at <side>, the assets are
	// loaded the way a pak mount would give them, the chunks rebuild (they find the baked material by id) and the
	// frame with it goes to <dump>.far_baked.bmp. The log has the difference between the two and how many far levels
	// carried the baked material.
	if (const char* hf = std::getenv("HE_DUMP_HLODFAR"); hf && *hf && m_editorWorld && r)
	{
		const unsigned side = static_cast<unsigned>(std::max(8, std::atoi(hf)));
		const char* hs = std::getenv("HE_DUMP_HLODFARSCALE");
		const float lodScale = (hs && *hs) ? static_cast<float>(std::atof(hs)) : 0.1f;
		auto& wreg = m_editorWorld->registry();
		entt::entity land = entt::null;
		for (auto [e, tc] : wreg.view<TerrainComponent>().each())
			if (!wreg.all_of<TerrainChunkComponent>(e)) { land = e; break; }
		const glm::vec3 camPos = m_editorCamera.position();
		auto settleCapture = [&](std::vector<uint8_t>& px, uint32_t& pw, uint32_t& ph) {
			for (int i = 0; i < 6; ++i)
			{
				r->Render();
				std::this_thread::sleep_for(std::chrono::milliseconds(150));
			}
			return r->CaptureViewport(px, pw, ph);
		};
		if (land == entt::null)
			HE_LOG_WARN(Editor, "EditorApplication: HE_DUMP_HLODFAR: no landscape in the scene");
		else
		{
			wreg.get<TerrainComponent>(land).lodDistanceScale = lodScale;
			wreg.get<TerrainComponent>(land).dirty = true;
			TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
			LODSystem::update(*m_editorWorld, camPos);
			std::vector<uint8_t> realPx, bakedPx;
			uint32_t rw = 0, rh = 0, bw = 0, bh = 0;
			const bool realOk = settleCapture(realPx, rw, rh) && writeBMP(m_dumpPath + ".far_real.bmp", realPx, rw, rh);
			size_t farLevels = 0, baked = 0;
			for (auto [ce, cc, lod] : wreg.view<TerrainChunkComponent, LODComponent>().each())
				if (lod.current > 0) ++farLevels;
			// The bake: every chunk, the assets loaded into the content manager.
			{
				HE::landscape::HlodBaker baker(*m_editorWorld, contentManager(), *r);
				std::string why;
				if (!baker.begin(land, &why))
					HE_LOG_WARN(Editor, "EditorApplication: HE_DUMP_HLODFAR: bake failed (%s)", why.c_str());
				else
				{
					// The witness landscape is made on the fly and has no saved id; a scene's landscape has one.
					if (m_editorWorld->entityId(land) == HE::UUID{})
						m_editorWorld->setEntityId(land, HE::UUID{ 0x48454C4F44ull, 0x1ull });
					const HE::UUID terrainId = m_editorWorld->entityId(land);
					const auto t0 = std::chrono::steady_clock::now();
					for (uint32_t cz = 0; cz < baker.chunksPerSide(); ++cz)
						for (uint32_t cx = 0; cx < baker.chunksPerSide(); ++cx)
						{
							HE::landscape::HlodChunkImages img;
							HE::landscape::HlodChunkRect rect;
							std::vector<HE::landscape::HlodAssetBlob> blobs;
							std::string err;
							if (baker.bake(cx, cz, side, 2, img) && baker.chunkRect(cx, cz, rect)
							    && HE::landscape::buildHlodAssets(img, rect, terrainId, cx, cz, blobs, &err))
							{
								HE::landscape::loadHlodAssets(contentManager(), blobs);
								++baked;
							}
							else
								HE_LOG_WARN(Editor, "EditorApplication: HE_DUMP_HLODFAR: chunk %u,%u failed (%s)", cx, cz, err.c_str());
						}
					HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_HLODFAR baked %zu chunk(s) at %u px in %.0f ms",
					            baked, side, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
				}
			}
			// The chunks rebuild and find the baked material by id.
			wreg.get<TerrainComponent>(land).dirty = true;
			TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
			LODSystem::update(*m_editorWorld, camPos);
			size_t withMat = 0;
			std::vector<HE::UUID> mats;
			for (auto [ce, cc, lod] : wreg.view<TerrainChunkComponent, LODComponent>().each())
				for (const LODLevel& lv : lod.levels)
					if (lv.materialId != HE::UUID{}) { ++withMat; mats.push_back(lv.materialId); }
			r->WarmupMaterials(mats);
			for (int i = 0; i < 4000; ++i)
			{
				if (r->PumpShaderBuilds().pending == 0) break;
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
			}
			const bool bakedOk = settleCapture(bakedPx, bw, bh) && writeBMP(m_dumpPath + ".far_baked.bmp", bakedPx, bw, bh);
			double sum = 0.0; unsigned mx = 0; size_t n = 0;
			if (realOk && bakedOk && realPx.size() == bakedPx.size())
				for (size_t i = 0; i < realPx.size(); ++i)
				{
					if (i % 4 == 3) continue;
					const unsigned d = static_cast<unsigned>(std::abs(int(realPx[i]) - int(bakedPx[i])));
					sum += d; mx = std::max(mx, d); ++n;
				}
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_HLODFAR chunks on a far level %zu, far levels with the baked material %zu, "
			            "frame difference real vs baked: mean %.3f /255, max %u (%zu samples)",
			            farLevels, withMat, n ? sum / double(n) : -1.0, mx, n);
		}
	}
	// The Runtime Virtual Texture in a dump: the settle frames render without scene ticks, so the landscape's pages were never
	// painted and its ground read an empty table (a white ground, which measures as "no noise"). The driver runs here as in the
	// frame loop: filled before the settle frames, then one tick ahead of each (the feedback of a frame asks for the next pages).
	// Not beside the RVT witnesses above, which drive a pool of their own.
	bool dumpRvt = m_editorWorld && r && HE::matRvtEnabled() && r->GetCapabilities().supportsRvt;
	for (const char* name : { "HE_DUMP_RVTDRIVER", "HE_DUMP_RVTTILES", "HE_DUMP_RVTTEST" })
		if (const char* v = std::getenv(name); v && *v && *v != '0') dumpRvt = false;
	uint32_t dumpRvtPages = 0;
	const auto dumpRvtTick = [&]() {
		TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
		dumpRvtPages += m_rvtLandscape->tick(*m_editorWorld, m_editorCamera.position()).pagesPainted;
	};
	if (dumpRvt)
	{
		if (!m_rvtLandscape) m_rvtLandscape = std::make_shared<HE::landscape::RvtLandscape>(contentManager(), *r);
		m_rvtLandscape->setSettings(HE::landscape::RvtLandscape::settingsFromProject(m_projectManager.currentProject().settings.rvt));
		int vpW = 0, vpH = 0;
		ViewportPanel::renderSizePx(vpW, vpH);
		m_rvtLandscape->setView(glm::radians(m_editorCamera.fovDegrees()), vpH > 0 ? float(vpH) : 720.0f);
		int fill = 0;
		for (; fill < 300 && !m_rvtLandscape->active(); ++fill) dumpRvtTick();
		HE_LOG_INFO(Editor, "EditorApplication: frame dump with the Runtime Virtual Texture: %s after %d tick(s), %u page(s) painted",
		            m_rvtLandscape->active() ? "active" : "NOT active (no landscape near enough)", fill, dumpRvtPages);
	}
	for (int i = 0; i < settleFrames; ++i)
	{
		if (dumpRvt) dumpRvtTick();
		if (arriveWitness && !arriveEarly && i == settleFrames / 2)
			arriveArrays(("mid, before settle frame " + std::to_string(i)).c_str());
		if (repaintMidWitness && i == settleFrames / 2)
		{
			for (auto [te, tc] : m_editorWorld->registry().view<TerrainComponent>().each())
				TerrainPaint::paint(tc, 30.0f, -25.0f, /*layer*/1, 14.0f, 5.0f, 1.0f);
			TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
			HE_LOG_INFO(Editor, "%s",
				("EditorApplication: HE_DUMP_LAYERREPAINT=mid painted before settle frame "
				 + std::to_string(i)).c_str());
		}
		if (giRefitWitness && i == settleFrames / 2)
		{
			auto& reg  = m_editorWorld->registry();
			auto  land = m_editorWorld->createEntity("RefitLandscape");
			TransformComponent tf;
			tf.position = glm::vec3(170.0f, 300.0f, 0.0f); // beside the first, out of the top-down frame
			reg.emplace<TransformComponent>(land, tf);
			TerrainComponent tc;
			tc.sizeX = tc.sizeZ = 100.0f;
			tc.resolution  = 33;
			tc.heightScale = 0.0f;
			tc.seed  = 0;
			tc.dirty = true;
			reg.emplace<TerrainComponent>(land, tc);
			TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), r);
			HE_LOG_INFO(Editor, "%s",
				("EditorApplication: HE_DUMP_GIREFIT second landscape added before settle frame "
				 + std::to_string(i)).c_str());
		}
		r->Render();
		// HE_DUMP_SETTLEMS: a pause after each settle frame, so material pipelines that build in the
		// background (a freshly registered graph material) are ready for the captured frame.
		if (const char* sm = std::getenv("HE_DUMP_SETTLEMS"); sm && *sm)
			std::this_thread::sleep_for(std::chrono::milliseconds(std::clamp(std::atoi(sm), 0, 5000)));
	}

	// HE_DUMP_COOKTEST row witness: after the settle frames, log what the cooked
	// block actually did with CookTest* — `reg.ctx().find` only LOOKS, it never
	// creates the block (cookedStaticOf would, which'd cook the HE_COOK_STATIC=0
	// run just by asking). No block at all is as meaningful an answer as a row.
	if (const char* ct = std::getenv("HE_DUMP_COOKTEST"); ct && *ct && m_editorWorld)
	{
		auto& reg = m_editorWorld->registry();
		const HE::CookedStatic* cooked = reg.ctx().find<HE::CookedStatic>();
		for (auto [e, name] : reg.view<NameComponent>().each())
		{
			if (name.name.rfind("CookTest", 0) != 0) continue;
			const int32_t row = cooked ? cooked->rowOf(e) : -1;
			const char* state = row < 0 ? "no row"
				: cooked->state[static_cast<size_t>(row)] == HE::CookedStatic::State::Ready   ? "Ready"
				: cooked->state[static_cast<size_t>(row)] == HE::CookedStatic::State::Pending ? "Pending"
				: "Walk";
			HE_LOG_INFO(Editor, "%s",
				("EditorApplication: HE_DUMP_COOKTEST " + name.name + " row=" + std::to_string(row) +
				 " state=" + state).c_str());
		}
	}

	std::vector<uint8_t> rgba;
	uint32_t w = 0, h = 0;
	if (r->CaptureViewport(rgba, w, h) && w > 0 && h > 0 && writeBMP(m_dumpPath, rgba, w, h))
	{
		HE_LOG_INFO(Editor, "%s",
			("EditorApplication: frame dumped (" + std::to_string(w) + "x" +
			 std::to_string(h) + ") → " + m_dumpPath).c_str());
		if (dumpRvt) HE_LOG_INFO(Editor, "EditorApplication: frame dump with the Runtime Virtual Texture: %u page(s) painted in all", dumpRvtPages);
		// The captured frame's draw counters. A picture shows WHAT was drawn, not
		// how many draws it took — and that is the difference an instanced batch
		// makes: same image, fewer draws. Cheap enough to log on every capture.
		const IRenderer::FrameGpuStats st = r->GetFrameGpuStats();
		HE_LOG_INFO(Editor, "%s",
			("EditorApplication: dump counters — draws=" + std::to_string(st.drawCalls) +
			 " tris=" + std::to_string(st.triangles) +
			 " visible=" + std::to_string(st.visibleObjects) +
			 "/" + std::to_string(st.totalObjects) +
			 " occluded=" + std::to_string(st.occlusionCulled)).c_str());
	}
	else
		HE_LOG_ERROR(Editor, "%s",
			("EditorApplication: frame dump failed → " + m_dumpPath).c_str());

	// HE_DUMP_PLAYCELLS, second half: Stop, and what is left of the streamed cells.
	if (playCellsWitness && m_isPlaying)
	{
		setPlayMode(false);
		size_t cubes = 0;
		for (auto e : m_editorWorld->registry().view<MeshComponent>()) { (void)e; ++cubes; }
		HE_LOG_INFO(Editor, "%s",
			("EditorApplication: HE_DUMP_PLAYCELLS after Stop: " + std::to_string(cubes) +
			 " cubes in the edit world, cell runtime " +
			 (m_playCells && m_playCells->runtime().active() ? "STILL ACTIVE" : "idle") +
			 ", manifest " + (m_editorWorld->cellManifestJson().empty() ? "LOST" : "kept")).c_str());
	}

	// HE_DUMP_GPUTIME="frames[,WxH]": the pass-cost witness for backends whose GPU timer
	// has no per-pass rows (D3D11, D3D12 and Vulkan time the whole frame only). AFTER the
	// capture, so the picture is the one the same knobs give without it: the viewport goes
	// to WxH (default the dump's 1280x720), `frames` more frames are rendered from the same
	// camera with the profiler's live GPU timing on (D3D11 and GL only time when asked;
	// D3D12 and Vulkan always do), and the whole-frame GPU times are logged as
	// median/mean/min/max. A pass's cost is the difference between two runs that differ
	// only in that pass (Thema 185 Schritt 5: UWFOG=0 UWCAUSTICS=0 against the defaults).
	// The first frames are dropped: every backend reads its timestamps a few frames late.
	if (const char* gt = std::getenv("HE_DUMP_GPUTIME"); gt && *gt)
	{
		int frames = std::clamp(std::atoi(gt), 30, 5000);
		uint32_t tw = 1280, th = 720;
		if (const char* comma = std::strchr(gt, ','))
			if (unsigned a = 0, b = 0; std::sscanf(comma + 1, "%ux%u", &a, &b) == 2 && a >= 64 && b >= 64)
				tw = a, th = b;
		r->SetViewportSize(tw, th);
		EngineProfiler& prof = EngineProfiler::instance();
		const bool liveBefore = prof.liveEnabled();
		prof.setLiveEnabled(true);
		std::vector<double> ms;
		ms.reserve(static_cast<size_t>(frames));
		const int skip = 16;
		for (int i = 0; i < frames + skip; ++i)
		{
			r->Render();
			const double g = r->GetFrameGpuStats().gpuFrameMs;
			if (i >= skip && g > 0.0)
				ms.push_back(g);
		}
		prof.setLiveEnabled(liveBefore);
		r->SetViewportSize(1280, 720);
		char line[256];
		if (ms.empty())
			std::snprintf(line, sizeof line,
				"EditorApplication: HE_DUMP_GPUTIME %ux%u — no GPU time from this backend", tw, th);
		else
		{
			std::vector<double> s = ms;
			std::sort(s.begin(), s.end());
			double sum = 0.0;
			for (double v : s) sum += v;
			std::snprintf(line, sizeof line,
				"EditorApplication: HE_DUMP_GPUTIME %ux%u frames=%zu gpu ms median=%.4f mean=%.4f "
				"min=%.4f p90=%.4f max=%.4f",
				tw, th, s.size(), s[s.size() / 2], sum / double(s.size()), s.front(),
				s[(s.size() * 9) / 10], s.back());
		}
		HE_LOG_INFO(Editor, "%s", line);
	}

	// Witness the MCP screenshot path (HE_DUMP_SCENEIMAGE=<file.png>): the same
	// IRenderer::RenderSceneImage call scene_screenshot makes, from the dump
	// camera turned 90° about +Y, at a size that is neither the viewport's nor
	// its aspect. Three things are measured and logged, because they are the
	// contract: the still comes back at exactly the size asked; it differs from
	// the live frame (it is another camera's picture); and the live frame
	// rendered AFTER it is the one rendered before (the viewport was not left
	// looking different). A same-camera still is measured too — that one has
	// to match the live frame, which is what says the override path draws the
	// scene and not something else. Percentages are of pixels differing by
	// more than 8/255 in any channel; TAA history is deliberately dropped
	// around a still, so "0.0" is not expected with TAA on — "small" is.
	if (const char* si = std::getenv("HE_DUMP_SCENEIMAGE"); si && *si && w > 0 && h > 0)
	{
		auto diffPercent = [](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
			if (a.size() != b.size() || a.empty()) return 100.0;
			size_t px = 0, bad = 0;
			for (size_t i = 0; i + 3 < a.size(); i += 4, ++px)
				for (int c = 0; c < 3; ++c)
					if (std::abs(int(a[i + c]) - int(b[i + c])) > 8) { ++bad; break; }
			return px ? 100.0 * double(bad) / double(px) : 100.0;
		};
		const std::vector<uint8_t> liveBefore = rgba;
		const EditorCameraOverride live = r->GetEditorCamera();

		// Same camera, same size: must reproduce the live frame.
		std::vector<uint8_t> same;
		const bool sameOk = r->RenderSceneImage(live, w, h, same);
		const double sameDiff = sameOk ? diffPercent(liveBefore, same) : 100.0;

		// Turned camera, foreign size: must be a different picture at that size.
		const uint32_t siW = 640, siH = 400;
		// Turned IN PLACE: V = Rᵀ·T(-p), so V·T(p)·Ryᵀ·T(-p) = (Ry·R)ᵀ·T(-p) — the
		// same eye, the camera's own orientation yawed 90° about world +Y.
		EditorCameraOverride turned = live;
		turned.view = live.view *
		              glm::translate(glm::mat4(1.0f), live.position) *
		              glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(0, 1, 0)) *
		              glm::translate(glm::mat4(1.0f), -live.position);
		turned.editorIcons = false;
		std::vector<uint8_t> still;
		const bool stillOk = r->RenderSceneImage(turned, siW, siH, still) &&
		                     still.size() == size_t(siW) * siH * 4;
		// Compared at the live size is meaningless (different size); the
		// witness for "different picture" is the same-camera still vs this one
		// resampled — kept simple: the mean colour has to move.
		auto meanRgb = [](const std::vector<uint8_t>& v, double out[3]) {
			out[0] = out[1] = out[2] = 0.0;
			size_t n = 0;
			for (size_t i = 0; i + 3 < v.size(); i += 4, ++n)
				for (int c = 0; c < 3; ++c) out[c] += v[i + c];
			for (int c = 0; c < 3; ++c) out[c] = n ? out[c] / double(n) : 0.0;
		};
		double mLive[3] = {}, mStill[3] = {};
		meanRgb(liveBefore, mLive);
		if (stillOk) meanRgb(still, mStill);
		const double meanShift = stillOk
			? (std::fabs(mLive[0] - mStill[0]) + std::fabs(mLive[1] - mStill[1]) +
			   std::fabs(mLive[2] - mStill[2])) / 3.0
			: -1.0;
		const bool wrote = stillOk && HE::hePngWrite(std::filesystem::path(si), still.data(),
		                                             int(siW), int(siH));

		// And the viewport afterwards: one more real frame, captured, compared.
		r->Render();
		std::vector<uint8_t> after;
		uint32_t aw = 0, ah = 0;
		const bool afterOk = r->CaptureViewport(after, aw, ah) && aw == w && ah == h;
		const double afterDiff = afterOk ? diffPercent(liveBefore, after) : 100.0;

		char line[512];
		std::snprintf(line, sizeof line,
			"EditorApplication: sceneimage witness — same-camera still %s (%.2f%% px differ "
			"from live), turned still %s at %ux%u (mean rgb shift %.1f), live-after %s "
			"(%.2f%% px differ from live-before), png %s → %s",
			sameOk ? "ok" : "FAILED", sameDiff,
			stillOk ? "ok" : "FAILED", siW, siH, meanShift,
			afterOk ? "ok" : "FAILED", afterDiff,
			wrote ? "written" : "NOT written", si);
		HE_LOG_INFO(Editor, "%s", line);
	}

	// Witness the MCP camera gizmos (HE_DUMP_MCPGIZMO=<file.png>): two clients'
	// cameras seeded THROUGH THE TOOL (the same scene_screenshot call a client
	// makes, as client 1 and client 2), their frustums appended the way
	// OnRender's debug block does it, and three pictures:
	//   • <file.png> — the dump camera's own frame with both frustums in it,
	//     the thing a human sees in the viewport (minus the ImGui tags);
	//   • client 2's screenshot through the tool, looking straight at client
	//     1's camera — which must NOT contain client 1's frustum (the
	//     renderImage hook strips the gizmo range for the capture);
	//   • the same picture with the strip disabled — the negative control,
	//     which must.
	// Measured against a third render with no debug lines at all: the tool's
	// picture has to be that picture (small diff, TAA noise), the control has
	// to differ by more. Both percentages are logged; the two client pictures
	// are written beside <file.png> for eyeballing.
	if (const char* gz = std::getenv("HE_DUMP_MCPGIZMO"); gz && *gz && m_editorWorld)
	{
		if (!m_mcpToolsRegistered) setupMcpTools();
		m_commands.setWorld(m_editorWorld.get());
		const HE::Ed::McpTool* tool = m_mcp->registry().find("scene_screenshot");

		auto diffPercent = [](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
			if (a.size() != b.size() || a.empty()) return 100.0;
			size_t px = 0, bad = 0;
			for (size_t i = 0; i + 3 < a.size(); i += 4, ++px)
				for (int c = 0; c < 3; ++c)
					if (std::abs(int(a[i + c]) - int(b[i + c])) > 8) { ++bad; break; }
			return px ? 100.0 * double(bad) / double(px) : 100.0;
		};
		// One tool call as `client`, picture read back from the file it wrote.
		auto shoot = [&](HE::Ed::McpClientId client, nlohmann::json args,
		                 std::vector<uint8_t>& outRgba, std::string& outPath) {
			if (!tool) return false;
			args["output"] = "file";
			args["width"]  = 640;
			args["height"] = 360;
			const HE::Ed::ToolResult res = tool->invoke(HE::Ed::McpCallContext{ client }, args);
			if (res.isError || !res.content.contains("path")) return false;
			outPath = res.content["path"].get<std::string>();
			int pw = 0, ph = 0;
			return HE::heLoadPngRGBA(outPath, outRgba, pw, ph) && pw == 640 && ph == 360;
		};

		// Client 1 stands a little in front of the origin looking down -Z,
		// client 2 stands further down -Z looking back at it — so client 1's
		// frustum fills the middle of client 2's picture. Both seeded BEFORE
		// the lines are built: the table is what the frustums are drawn from.
		std::vector<uint8_t> seed; std::string seedPath;
		const bool seeded =
			shoot(1, { { "position", { 0.0, 0.8, 0.0 } }, { "look_at", { 0.0, 0.8, -8.0 } } },
			      seed, seedPath) &&
			shoot(2, { { "position", { 0.0, 0.8, -3.0 } }, { "look_at", { 0.0, 0.8, 0.0 } } },
			      seed, seedPath) &&
			m_mcpCameras.find(1) != nullptr && m_mcpCameras.find(2) != nullptr;

		// The frustums, as OnRender's debug block appends them (and the range it
		// remembers for the strip), on top of whatever lines the frame had.
		DebugDrawBuffer dbg;
		HE::Ed::McpCameraGizmos::appendFrustums(m_mcpCameras, m_editorCamera.position(), dbg);
		m_lastDebugLines    = dbg.lines();
		m_mcpGizmoLineBegin = 0;
		m_mcpGizmoLineEnd   = m_lastDebugLines.size();
		r->SetDebugLines(m_lastDebugLines);

		// The dump camera's frame with the gizmo in it.
		r->Render();
		std::vector<uint8_t> live; uint32_t lw = 0, lh = 0;
		const bool liveOk = r->CaptureViewport(live, lw, lh) && lw > 0 && lh > 0 &&
		                    HE::hePngWrite(std::filesystem::path(gz), live.data(), int(lw), int(lh));

		// Client 2's picture through the tool, from the camera it keeps: strip
		// active.
		std::vector<uint8_t> stripped; std::string strippedPath;
		const bool strippedOk = seeded && shoot(2, nlohmann::json::object(), stripped, strippedPath);

		// The negative control: same call, strip switched off by emptying the
		// range — the renderer keeps the full list, frustums included.
		const std::size_t keepEnd = m_mcpGizmoLineEnd;
		m_mcpGizmoLineEnd = m_mcpGizmoLineBegin;
		std::vector<uint8_t> control; std::string controlPath;
		const bool controlOk = seeded && shoot(2, nlohmann::json::object(), control, controlPath);
		m_mcpGizmoLineEnd = keepEnd;

		// The reference: no debug lines at all.
		const std::vector<DebugLine> keepLines = m_lastDebugLines;
		m_lastDebugLines.clear();
		m_mcpGizmoLineBegin = m_mcpGizmoLineEnd = 0;
		r->SetDebugLines(m_lastDebugLines);
		std::vector<uint8_t> bare; std::string barePath;
		const bool bareOk = seeded && shoot(2, nlohmann::json::object(), bare, barePath);
		m_lastDebugLines    = keepLines;
		m_mcpGizmoLineBegin = 0;
		m_mcpGizmoLineEnd   = keepLines.size();
		r->SetDebugLines(m_lastDebugLines);

		const double strippedDiff = (strippedOk && bareOk) ? diffPercent(stripped, bare) : 100.0;
		const double controlDiff  = (controlOk  && bareOk) ? diffPercent(control,  bare) : 100.0;

		char line[768];
		std::snprintf(line, sizeof line,
			"EditorApplication: mcpgizmo witness — cameras %s (%zu in table, %zu lines), "
			"live frame %s → %s, client-2 still via tool %s (%.2f%% px differ from no-lines), "
			"control without strip %s (%.2f%% px differ from no-lines); stills: %s | %s",
			seeded ? "seeded" : "NOT seeded", m_mcpCameras.size(), keepLines.size(),
			liveOk ? "written" : "NOT written", gz,
			strippedOk ? "ok" : "FAILED", strippedDiff,
			controlOk ? "ok" : "FAILED", controlDiff,
			strippedPath.c_str(), controlPath.c_str());
		HE_LOG_INFO(Editor, "%s", line);
	}

	m_dumpDone = true;
	if (m_dumpQuit)
	{
		// Ask the main loop to exit on its first iteration (before any swap).
		SDL_Event q;
		q.type = SDL_EVENT_QUIT;
		SDL_PushEvent(&q);
	}
}

std::string EditorApplication::projectRoot()
{
	std::filesystem::path p = m_projectManager.currentProject().path;
	if (p.empty()) return {};
	std::error_code ec;
	if (std::filesystem::is_regular_file(p, ec)) p = p.parent_path();
	return p.string();
}

std::string EditorApplication::collabSyncKey(const std::string& tabPath, bool isFolder)
{
	if (tabPath.empty()) return {};

	// The two documents the editor owns rather than a file: their reserved tab
	// path IS the key. There is exactly one of each per session — every peer is
	// in the same scene and the same project — so a fixed string is a complete
	// identity, which is why they need no path mapping at all.
	if (tabPath == LevelScriptPanel::kTabPath ||
	    tabPath == GameInstancePanel::kTabPath)
		return tabPath;

	// A folder is named the same way but judged by neither of the asset gates
	// below: it has no extension for isSyncableAsset to look at (which would
	// reject every folder) and no header to sniff. What matters is only which
	// root it belongs to.
	if (isFolder)
	{
		if (const std::string root = projectRoot(); !root.empty())
		{
			const std::string rel =
				CollabController::projectRelativeAssetPath(tabPath, root + "/Source");
			if (!rel.empty()) return kSourceKeyPrefix + rel;
		}
		return CollabController::projectRelativeAssetPath(
			tabPath, contentManager().contentRoot());
	}

	// C++ classes live under <project>/Source, a sibling of Content, so the
	// content-relative form cannot name them. The prefix also keeps them out of
	// the content key space, where "Source/..." could otherwise be a real folder.
	if (CppClassEditorPanel::isCppSourceAsset(tabPath))
	{
		const std::string root = projectRoot();
		if (root.empty()) return {};
		const std::string rel =
			CollabController::projectRelativeAssetPath(tabPath, root + "/Source");
		return rel.empty() ? std::string() : (kSourceKeyPrefix + rel);
	}

	const std::string rel = CollabController::projectRelativeAssetPath(
		tabPath, contentManager().contentRoot());
	if (rel.empty() || !CollabController::isSyncableAsset(rel)) return {};
	// The extension only says "authored container"; the type inside decides. A
	// `.hasset` is equally the wrapper around a 40 MB mesh.
	if (!CollabController::isSyncableAssetType(EditorAssetTypeCache::assetTypeOf(tabPath)))
		return {};
	return rel;
}

std::string EditorApplication::collabLocalPath(const std::string& key)
{
	if (key.empty()) return {};
	if (key == LevelScriptPanel::kTabPath) return {};   // lives in the world
	if (key == GameInstancePanel::kTabPath) return gameInstancePath();
	// A planner file (CollabController::kConfigKeyPrefix): only Config/Planner/*.json and
	// Config/TaskBoard.json, whatever the key claims; never the project's settings.
	if (key.rfind(CollabController::kConfigKeyPrefix, 0) == 0)
	{
		const std::string root = projectRoot();
		const std::string rel  = key.substr(std::strlen(CollabController::kConfigKeyPrefix));
		if (root.empty() || !CollabController::isConfigSyncKey(key) || !HE::isRelativePathContained(rel))
		{
			HE_LOG_WARN(Editor, "Collab: refusing a planner path: '%s'", key.c_str());
			return {};
		}
		const std::string full = root + "/Config/" + rel;
		if (!HE::isPathWithin(std::filesystem::path(root) / "Config", full)) return {};
		return full;
	}

	// This key can come off the wire, so it is not trusted to stay where it says
	// it is: "Materials/../../../../.ssh/authorized_keys" concatenates as
	// happily as any other name, and the caller writes the bytes wherever this
	// points. Both branches below are plain concatenation, so the check belongs
	// here — one place, before either of them can produce a path.
	const std::string prefix = kSourceKeyPrefix;
	const bool  isSource = key.rfind(prefix, 0) == 0;
	const std::string rel = isSource ? key.substr(prefix.size()) : key;
	if (!HE::isRelativePathContained(rel))
	{
		HE_LOG_WARN(Editor, "Collab: refusing an asset path that leaves the project: '%s'",
		            key.c_str());
		return {};
	}

	if (isSource)
	{
		const std::string root = projectRoot();
		if (root.empty()) return {};
		const std::string full = root + "/Source/" + rel;
		// Belt and braces: the containment check above is about the relative
		// part, this one is about the result. They disagree only if the root
		// itself is odd, and then this one is right.
		if (!HE::isPathWithin(std::filesystem::path(root) / "Source", full)) return {};
		return full;
	}
	return contentManager().resolveSavePath(key);
}

std::string EditorApplication::keyForCollabSubject(std::uint64_t subject)
{
	ContentManager& cm = contentManager();
	const auto lookup = [&]() -> std::string {
		const auto it = m_collabSubjectIndex.find(subject);
		return it == m_collabSubjectIndex.end() ? std::string() : cm.pathForId(it->second);
	};
	const auto rebuild = [&] {
		m_collabSubjectIndex.clear();
		for (const HE::UUID& id : cm.projectAssetIds())
			m_collabSubjectIndex[HE::Net::assetUuidSubject(id.hi, id.lo)] = id;
		m_collabSubjectEpoch   = cm.contentEpoch();
		m_collabSubjectRebuilt = std::chrono::steady_clock::now();
	};
	if (m_collabSubjectEpoch != cm.contentEpoch()) rebuild();
	std::string key = lookup();
	if (!key.empty()) return key;
	// A miss may be an asset that arrived since the index was built without the
	// epoch moving; look again, but not for every frame of a flood of strangers.
	constexpr auto kMinRebuildGap = std::chrono::milliseconds(500);
	if (std::chrono::steady_clock::now() - m_collabSubjectRebuilt >= kMinRebuildGap)
	{
		rebuild();
		key = lookup();
	}
	return key;
}

HE::Net::ProjectFingerprint EditorApplication::collabProjectFingerprint()
{
	std::vector<std::uint64_t> hashes;
	for (const HE::UUID& id : contentManager().projectAssetIds())
		hashes.push_back(HE::Net::ProjectFingerprint::fold(id.hi, id.lo));
	return HE::Net::ProjectFingerprint::fromHashes(std::move(hashes));
}

CollabDocSync::DocBindings EditorApplication::collabDocsForTab(const std::string& tabPath)
{
	// The level script belongs to the scene and the GameInstance graph to the
	// project, so neither is held by an asset panel — the editor owns both and
	// answers for them here. Everything else is a panel's.
	if (tabPath == LevelScriptPanel::kTabPath && m_editorWorld)
	{
		CollabDocSync::DocBindings out;
		out.push_back({ CollabDocSync::Scope::Primary,
		                CollabDocSync::forHorizonCodeGraph(m_editorWorld->levelScript()),
		                &m_levelScriptMirror });
		return out;
	}
	if (tabPath == GameInstancePanel::kTabPath)
	{
		CollabDocSync::DocBindings out;
		out.push_back({ CollabDocSync::Scope::Primary,
		                CollabDocSync::forHorizonCodeGraph(m_gameInstanceGraph),
		                &m_gameInstanceMirror });
		return out;
	}
	return EditorUI::collabDocsFor(tabPath);
}

void EditorApplication::updateAssetCollabSync(std::uint64_t nowMs)
{
	// Two layers, and they do different jobs:
	//
	//   * DOCUMENT DELTAS make the editors LIVE. Every frame, each open tab we
	//     hold is diffed against what the peers have seen and the difference
	//     goes out per node / per element. The receiver patches the document it
	//     is already showing, so its canvas, selection and undo history survive
	//     — which re-reading the file cannot do.
	//   * The whole-file autosave underneath is the BASELINE: it persists the
	//     edits into each peer's project (they have to survive the session) and
	//     it is what a peer opening the tab later reads. It also carries the
	//     asset types that have no item structure at all — scripts, input
	//     assets, scenes — and is the fallback when a delta batch is too big for
	//     the wire.
	//
	// Locks stay LAZY: opening a tab is reading, and reading together is the
	// point of a session. What changed is that "may I edit this" is now answered
	// by the HOST at open time (beginAssetEditSession) rather than guessed from
	// the replicated table, so the first edit confirms a lock instead of racing
	// for one.
	constexpr std::uint64_t kAutosaveIntervalMs = 1000;

	AppContext ctx = makeContext();

	std::unordered_set<std::string> openRel;
	for (const auto& tab : m_tabs)
	{
		const std::string key = collabSyncKey(tab.assetPath);
		if (key.empty()) continue;
		openRel.insert(key);

		// Ask the host about this the first time we see its tab. Idempotent, so
		// this is just "have we asked yet".
		m_collab.beginAssetEditSession(key);

		// The two editor-owned graphs are diffed when something says they were
		// edited (or every quarter second regardless), not on every frame.
		const bool editorOwned =
			key == LevelScriptPanel::kTabPath || key == GameInstancePanel::kTabPath;
		if (editorOwned && !editorDocDiffDue(key, nowMs)) continue;

		// Read before the diff below, which runs while we may not own the lock
		// yet — the content-asset branch further down needs to know whether a
		// claim that lands THIS frame is new, see the comment there.
		const bool ownedBeforeDiff = m_collab.ownsAssetLock(key);

		publishDocDeltas(tab.assetPath, key);

		// The Level Script and the Game Instance graph have no panel dirty flag,
		// so the claim below never fired for them: their edits were made, never
		// locked and therefore never sent (docs/collab-sync-audit-horizoncode-
		// 2026-10-14.md section 3). For them "edited" is "the document differs
		// from what the peers have seen". The diff waits in the mirror until the
		// grant lands, and publishDocDeltas sends it then.
		if (editorOwned)
		{
			if (!m_collab.inSession() || m_collab.ownsAssetLock(key)) continue;
			bool edited = false;
			for (const CollabDocSync::DocBinding& d : collabDocsForTab(tab.assetPath))
				if (d.adapter && d.mirror && CollabDocSync::hasLocalChanges(*d.adapter, *d.mirror))
					edited = true;
			if (edited) m_collab.beginAssetEdit(key);
			continue;   // no whole file to autosave: the scene / commitGameInstance own that
		}

		if (!EditorUI::tabHasUnsavedEdits(tab.assetPath)) continue;
		if (!m_collab.beginAssetEdit(key))
			continue;   // held by someone else, or the host has not answered yet
		if (!m_collab.ownsAssetLock(key))
			continue;   // claim in flight — the grant is one round trip away

		// A HOST's claim above self-grants with no round trip, so it can land in
		// THIS frame, right after the call above ran with ownsAssetLock() still
		// false (and therefore sent nothing). The autosave below is about to
		// clear this tab's dirty flag, and once it does, no later frame's diff
		// will ever see owned and dirty together for this edit again — it would
		// simply be skipped as "nothing of ours to send" forever, not merely
		// delayed. Diffing again now, while dirty is still set, is what makes a
		// fresh claim's own edit go out as a delta instead of only through the
		// 1 s whole-file autosave. A client's grant is always at least one
		// round trip (a frame) later, so ownedBeforeDiff is already true by the
		// time its own diff runs with dirty still set, and this never fires.
		if (!ownedBeforeDiff) publishDocDeltas(tab.assetPath, key);

		auto& last = m_assetLastAutosaveMs[tab.assetPath];
		if (nowMs - last < kAutosaveIntervalMs) continue;
		m_collabAutosaveWrite = true;
		const bool wrote = EditorUI::saveAsset(ctx, tab.assetPath);
		m_collabAutosaveWrite = false;
		if (!wrote) continue;
		last = nowMs;
		// Content assets publish themselves through ContentManager::saveAsset's
		// hook. A C++ class does not go anywhere near the ContentManager — it is
		// raw text I/O — so its whole-file push has to happen here. (It has no
		// item structure to send deltas for either: it is a text buffer.)
		if (key.rfind(kSourceKeyPrefix, 0) == 0)
			m_collab.publishAsset(key, tab.assetPath);
	}

	// The Level Script or the Game Instance graph, edited with its tab closed —
	// an MCP client's hc_ tools, which mark it in hc.endEdit. Nothing above walks
	// a closed tab, so before this the edit stayed on this machine. The same
	// claim as for an open tab, held only until the diff is out: once nothing
	// differs from the mirror any more the key drops out of openRel and the loop
	// below gives the lock back, after the deltas on the same connection.
	for (auto it = m_collabUntabbedEdits.begin(); it != m_collabUntabbedEdits.end(); )
	{
		const std::string key = *it;
		if (!m_collab.inSession() || openRel.count(key)) { it = m_collabUntabbedEdits.erase(it); continue; }
		if (!editorDocDiffDue(key, nowMs))
		{
			// Still ours to send: keep the claim (the release loop below gives
			// back whatever is not in openRel).
			openRel.insert(key);
			++it;
			continue;
		}
		publishDocDeltas(key, key);
		bool edited = false;
		for (const CollabDocSync::DocBinding& d : collabDocsForTab(key))
			if (d.adapter && d.mirror && CollabDocSync::hasLocalChanges(*d.adapter, *d.mirror))
				edited = true;
		if (!edited) { it = m_collabUntabbedEdits.erase(it); continue; }
		// As for a tab: the host's "may I edit" first (idempotent), then the
		// claim, which waits for that answer. A client's grant is a round trip away.
		m_collab.beginAssetEditSession(key);
		m_collab.beginAssetEdit(key);
		openRel.insert(key);
		++it;
	}

	// Locks whose tab is gone are released — holding an asset nobody here is
	// even looking at anymore would block everyone else for no reason.
	const std::vector<std::string> held = m_collab.heldAssetLocks();
	for (const std::string& rel : held)
	{
		if (!openRel.count(rel)) m_collab.releaseAssetLock(rel);
	}

	// Closed tabs forget what the host told them, so reopening asks again rather
	// than trusting an answer from minutes ago, and their mirrors go with the
	// panel state.
	for (auto it = m_docMirrorPaths.begin(); it != m_docMirrorPaths.end(); )
	{
		if (openRel.count(*it)) { ++it; continue; }
		m_collab.forgetAssetEditSession(*it);
		it = m_docMirrorPaths.erase(it);
	}
	for (const std::string& rel : openRel) m_docMirrorPaths.insert(rel);
}

bool EditorApplication::editorDocDiffDue(const std::string& key, std::uint64_t nowMs)
{
	const bool level = key == LevelScriptPanel::kTabPath;
	CollabDocSync::DiffGate& gate = level ? m_levelScriptDiffGate : m_gameInstanceDiffGate;
	const CollabDocSync::DocMirror& mirror = level ? m_levelScriptMirror : m_gameInstanceMirror;
	// Both counters only grow, so their sum moves whenever either does.
	const std::uint64_t signal = m_undo.revision() + m_editorDocEdits;
	const bool owned = m_collab.ownsAssetLock(key);
	if (!gate.due(signal, owned, mirror.seeded, nowMs)) return false;
	gate.ran(signal, owned, nowMs);
	return true;
}

// One tab's outgoing deltas.
//
// A diff serializes every item in the document, so this must NOT run for every
// open tab every frame — a few hundred-node graphs would cost milliseconds of
// pure JSON. Two gates keep it to what is actually needed:
//
//   * we only diff a tab we HOLD and that has unsaved edits. A clean tab has
//     nothing to send by definition, and a tab we do not hold may not send.
//   * a tab we are only watching seeds its mirror ONCE (and again whenever the
//     panel reloads, which resets `seeded`). Without a seeded mirror the moment
//     we took the lock the first diff would announce everything the peer did
//     while we watched as if it were ours.
void EditorApplication::publishDocDeltas(const std::string& absPath,
                                         const std::string& key)
{
	if (!m_collab.inSession()) return;

	const bool owned = m_collab.ownsAssetLock(key);
	// The two editor-owned graphs have no panel dirty flag — the level script is
	// saved with the scene and the GameInstance graph writes itself on every edit
	// — so they are diffed whenever we hold them. The diff is what decides whether
	// anything actually changed, and it returns nothing when nothing did. HOW
	// often that is asked is the per-frame caller's business (editorDocDiffDue):
	// the MCP path calls this directly, before a mutation, and must always run.
	const bool alwaysDiff = (key == LevelScriptPanel::kTabPath ||
	                         key == GameInstancePanel::kTabPath);
	const bool dirty = alwaysDiff || EditorUI::tabHasUnsavedEdits(absPath);
	if (owned && !dirty) return;   // nothing of ours to send

	CollabDocSync::DocBindings docs = collabDocsForTab(absPath);
	if (docs.empty()) return;

	std::vector<HE::Net::CollabSession::DocDelta> batch;
	for (CollabDocSync::DocBinding& d : docs)
	{
		if (!d.adapter || !d.mirror) continue;
		if (owned)                    CollabDocSync::diffInto(*d.adapter, *d.mirror, d.scope, batch);
		else if (!d.mirror->seeded)   CollabDocSync::seed(*d.adapter, *d.mirror, d.scope);
	}
	if (batch.empty()) return;

	if (!m_collab.publishDocDeltas(key, batch))
	{
		// Too large for the wire (or the lock slipped). The whole-file autosave
		// is the fallback — force it on the next pass rather than dropping the
		// edit, because a delta that was not sent is a silent fork.
		m_assetLastAutosaveMs[absPath] = 0;
	}
}

// A peer's item-level edit. Applied to the LIVE document rather than the file,
// so the tab keeps its canvas, selection and undo history.
void EditorApplication::applyRemoteDocDeltas(
	const std::string& key,
	const std::vector<HE::Net::CollabSession::DocDelta>& batch)
{
	// The editor-owned documents are addressed by their key directly; a content
	// asset's tab is its absolute path.
	const bool editorOwned = (key == LevelScriptPanel::kTabPath ||
	                          key == GameInstancePanel::kTabPath);
	const std::string tabPath = editorOwned ? key : collabLocalPath(key);
	if (tabPath.empty()) return;

	CollabDocSync::DocBindings docs = collabDocsForTab(tabPath);
	if (docs.empty()) return;   // nobody has that tab open — the file sync covers it

	bool any = false;
	for (CollabDocSync::DocBinding& d : docs)
	{
		if (!d.adapter || !d.mirror) continue;
		if (CollabDocSync::applyDeltas(*d.adapter, *d.mirror, d.scope, batch)) any = true;
	}

	// The GameInstance graph is a project file that nothing else in the session
	// carries, and the app runtime holds a compiled copy — both have to follow, or
	// the peer's edit exists only in this editor's memory until it is touched.
	if (any && key == GameInstancePanel::kTabPath)
	{
		m_gameInstance.setGraph(HorizonCode::toJson(m_gameInstanceGraph));
		saveGameInstanceGraph();
		// A collaborator's GameInstance edit rebuilds the preview here for the
		// same reason our own does — see commitGameInstance.
		if (m_projectManager.currentProject().appProject)
			m_appPreviewRestartPending = true;
	}
	// Deliberately NOT marked dirty. The holder's whole-file autosave is what
	// writes this into our project a moment later; flagging the tab here would
	// put an unsaveable "*" on a read-only tab and offer it at the quit prompt.
}

// ─── What an external MCP client may ask this editor ─────────────────────────
// Called once, on the first frame. The tools close over `this`, which is safe
// for exactly one reason: the bridge is a member of this object and is pumped
// from this object's frame loop, so a handler can only ever run while the editor
// it reads is alive and on the main thread.
//
// The state the tools report is read through lambdas rather than passed as
// values, because "what is open" changes with every project switch and the
// registry is built once.
void EditorApplication::setupMcpTools()
{
	m_mcpToolsRegistered = true;

	// The endpoint file goes into the per-user data directory, NEVER into the
	// project: a project directory is what ends up in git, and this file carries
	// the token that authorises editing the scene.
	m_mcp->setEndpointFile(GlobalState::userDataDir() / "mcp-endpoint.json");

	HE::Ed::McpEditorHooks hooks;
	hooks.projectName = [this] { return m_projectManager.currentProject().name; };
	hooks.scenePath   = [this] { return m_currentScenePath; };
	// The same expression AppContext uses (see makeContext): the scene is dirty
	// when the undo revision has moved past the one it was saved at.
	hooks.sceneDirty  = [this] { return sceneHasUnsavedChanges(); };
	hooks.isPlaying   = [this] { return m_isPlaying; };
	hooks.inSession   = [this] { return m_collab.inSession(); };
	hooks.entityCount = [this]() -> int {
		// -1, not 0: "no world" and "an empty world" are different answers, and
		// a client that cannot tell them apart would report an open scene with
		// nothing in it when in truth no project is loaded.
		if (!m_editorWorld) return -1;
		int n = 0;
		m_editorWorld->registry().view<entt::entity>().each([&](auto) { ++n; });
		return n;
	};

	HE::Ed::registerCoreTools(m_mcp->registry(), std::move(hooks));

	// A client going hands back the session locks IT took, and only those
	// (plan §20.3) — not when the editor happens to have no client left.
	m_mcp->registry().addClientGoneHook(
		[this](HE::Ed::McpClientId client) { releaseMcpLocksOf(client); });

	// Placing and moving objects. Registered after the gateway is wired, because
	// the tools capture a reference to it and the first `tools/call` may arrive
	// in the same frame.
	setupEditorCommands();
	HE::Ed::registerEntityTools(m_mcp->registry(), m_commands);

	// Authoring HorizonCode. The tools take the documents as hooks rather than
	// a pointer to this object for the same reason the two above do: a graph is
	// a value, so what they do to one is answerable in the test binary.
	HE::Ed::McpHcHooks hc;
	hc.isPlaying = [this] { return m_isPlaying; };

	// What the level script's own add menu refuses (LevelScriptPanel.cpp,
	// kMenus.addExcluded) — the SUBSET that is a real restriction rather than a
	// routing decision. A level script has no self-widget and no elements, so
	// Show/Hide Self and Get/Set Property have nothing to act on there; the rest
	// of that list (Event, Function, Get/Set Variable) is excluded only because
	// the palette offers those through its own sections, and mirroring it here
	// would refuse an MCP client the primary thing it is for.
	static const std::vector<std::string> kLevelScriptExcluded = {
		HorizonCode::nodeDisplayName(HorizonCode::NodeType::GetProperty),
		HorizonCode::nodeDisplayName(HorizonCode::NodeType::SetProperty),
		HorizonCode::nodeDisplayName(HorizonCode::NodeType::ShowSelf),
		HorizonCode::nodeDisplayName(HorizonCode::NodeType::HideSelf),
	};

	hc.documents = [this] {
		std::vector<HE::Ed::McpHcDoc> out;
		if (m_editorWorld)
			out.push_back({ std::string(HE::Ed::kMcpDocLevelScript),
			                "Level Script", "level",
			                sceneHasUnsavedChanges(),
			                {}, kLevelScriptExcluded });
		if (!m_projectManager.currentProject().name.empty())
			out.push_back({ std::string(HE::Ed::kMcpDocGameInstance),
			                "Game Instance", "gameinstance",
			                // The GameInstance graph is committed (and written)
			                // on every edit, so it is never "unsaved".
			                false, {}, {} });
		// Only the class tabs the editor already HOLDS. Loading one behind the
		// class panel's back would make a second copy of the graph, and the
		// human's next Save from that tab would write over everything an MCP
		// client had done to ours.
		std::vector<HorizonCodeClassPanel::Held> held;
		HorizonCodeClassPanel::appendHeld(held);
		for (HorizonCodeClassPanel::Held& h : held)
			out.push_back({ h.contentPath, h.contentPath, "class", h.dirty, {}, {} });
		// apiGroups stays empty everywhere: none of these three frontends
		// restricts the engine registry today (only the Animator sync graph
		// does, and that is not a document a client can address). Only the
		// level script names excluded types — see kLevelScriptExcluded above;
		// the GameInstance graph and a class asset offer everything.
		return out;
	};

	hc.resolve = [this](const std::string& key) -> HorizonCode::Graph* {
		if (key == HE::Ed::kMcpDocLevelScript)
			return m_editorWorld ? &m_editorWorld->levelScript() : nullptr;
		if (key == HE::Ed::kMcpDocGameInstance)
			return m_projectManager.currentProject().name.empty()
			           ? nullptr : &m_gameInstanceGraph;
		return HorizonCodeClassPanel::liveGraph(key);
	};

	hc.beginEdit = [this](const std::string& key) {
		// Captured BEFORE the mutation and pushed, which is what snapshotNow is
		// for — so a human can Ctrl+Z what an MCP client did to the level script.
		// It also bumps the undo revision, which is how the scene learns it is
		// dirty and how the level script gets written with it.
		//
		// The other two have no undo stack of their own today (see the table in
		// docs/mcp-editor-integration-plan.md §1.5); giving them one is the
		// DocEdit command that step's plan describes and this step does not build.
		if (key == HE::Ed::kMcpDocLevelScript) m_undo.snapshotNow("MCP: Level Script");

		// In a session the edit has to reach the peers with no tab open, and
		// the mirror is what tells an edit of ours from what they have. Seeded
		// now, before the mutation, it holds the state they share; seeded
		// after, it would hold the edit and the diff would find nothing.
		const std::string tabKey = key == HE::Ed::kMcpDocLevelScript  ? LevelScriptPanel::kTabPath
		                         : key == HE::Ed::kMcpDocGameInstance ? GameInstancePanel::kTabPath
		                                                              : std::string();
		if (!tabKey.empty()) publishDocDeltas(tabKey, tabKey);
	};

	hc.endEdit = [this](const std::string& key) {
		++m_editorDocEdits;   // the diff gate's signal (editorDocDiffDue)
		if (m_collab.inSession())
		{
			if (key == HE::Ed::kMcpDocLevelScript)
				m_collabUntabbedEdits.insert(LevelScriptPanel::kTabPath);
			else if (key == HE::Ed::kMcpDocGameInstance)
				m_collabUntabbedEdits.insert(GameInstancePanel::kTabPath);
		}
		if (key == HE::Ed::kMcpDocGameInstance)
		{
			// Exactly what the Game Instance tab does after a human's edit
			// (LevelScriptPanel.cpp, GameInstancePanel::render): re-register the
			// graph with the running host and write it. Skipping it would leave
			// the app preview running the graph from before the edit.
			m_gameInstance.setGraph(HorizonCode::toJson(m_gameInstanceGraph));
			saveGameInstanceGraph();
			if (m_projectManager.currentProject().appProject)
				m_appPreviewRestartPending = true;
		}
		else if (key != HE::Ed::kMcpDocLevelScript)
		{
			// A class tab. Without this the tab shows no "*" and its own Save
			// refuses, believing it has nothing to write.
			HorizonCodeClassPanel::markDirty(key);
		}
	};

	hc.save = [this](const std::string& key) -> bool {
		if (key == HE::Ed::kMcpDocLevelScript)
		{
			// The level script lives IN the scene, so saving it is saving the
			// scene — there is no second file to write.
			if (!m_editorWorld || m_currentScenePath.empty()) return false;
			saveSceneToPath(m_currentScenePath);
			return m_undo.revision() == m_savedRevision;
		}
		if (key == HE::Ed::kMcpDocGameInstance)
		{
			saveGameInstanceGraph();
			return true;
		}
		AppContext ctx = makeContext();
		return HorizonCodeClassPanel::saveByContentPath(ctx, key);
	};

	// A peer's lock on the document, asked before every mutating hc_ tool. The
	// human's own path has a read-only banner to look at and an optimistic claim
	// underneath it; a remote client has neither, so for it the foreign lock is
	// a hard refusal (McpToolsHc.cpp, `openDoc`).
	//
	// The translation is the same one collabSyncKey does: the two editor-owned
	// graphs ARE their reserved tab path in the lock table, and a class asset's
	// MCP key is already the content-relative path collabSyncKey produces for a
	// content asset (HorizonCodeClassPanel keeps that form as ClassState::path),
	// so it passes through untouched.
	hc.lockedByOther = [this](const std::string& key) {
		std::string subject = key;
		if (key == HE::Ed::kMcpDocLevelScript)       subject = LevelScriptPanel::kTabPath;
		else if (key == HE::Ed::kMcpDocGameInstance) subject = GameInstancePanel::kTabPath;
		return m_collab.assetLockedByOther(subject);
	};

	HE::Ed::registerHcTools(m_mcp->registry(), std::move(hc));

	// The engine's own API, one tool per pure row of HE::impl::registry(). No
	// list here: what the engine registers is what a client can call, and the
	// rows that CHANGE the world are refused by the policy in McpToolsApi.cpp
	// rather than by an omission somebody has to maintain.
	HE::Ed::McpApiHooks api;
	// The editor's one Ctx factory — the same one Lua, Python and a previewed
	// graph go through, so a row reached from outside finds exactly what it
	// finds from inside. Read per call, because entering play mode replaces the
	// physics world and a captured pointer would be the old one.
	api.makeCtx = [this] {
		return apiCtx(m_editorWorld.get(), m_physicsWorld.get(), &contentManager());
	};
	// The registry speaks raw entt handles and every other tool on this
	// interface speaks uuids, so this is the translation between them. -1 for an
	// unknown uuid: 0 is a valid handle, and a miss that fell through to it
	// would act on a stranger.
	api.entityByUuid = [this](const std::string& uuid) -> std::int64_t {
		if (!m_editorWorld) return -1;
		const Entity e = HE::Ed::entityByUuid(*m_editorWorld, uuid);
		if (e == entt::null) return -1;
		return static_cast<std::int64_t>(entt::to_integral(e));
	};
	api.uuidOf = [this](std::uint32_t handle) -> std::string {
		if (!m_editorWorld) return {};
		const Entity e = static_cast<Entity>(handle);
		if (!m_editorWorld->registry().valid(e)) return {};
		return HE::Ed::uuidOf(*m_editorWorld, e);
	};
	HE::Ed::registerApiTools(m_mcp->registry(), std::move(api));

	// ── The files a project is made of ───────────────────────────────────────
	// Resolve, list, create, delete, move. Hooks rather than a pointer to this
	// object for the third time in this function, and here it buys the most:
	// every claim these tools make ("the file moved", "the material that named
	// it followed") is a question about a directory, and a test can put it to a
	// real ContentManager over a temporary content root.
	HE::Ed::McpAssetHooks assets;
	assets.isPlaying = [this] { return m_isPlaying; };
	// The key a session addresses a file by — NOT always the content-relative
	// path (a C++ class lives under Source, a sibling of Content), which is why
	// this goes through the editor's own mapping.
	assets.collabKey = [this](const std::string& absPath, bool isFolder) {
		return collabSyncKey(absPath, isFolder);
	};
	assets.lockedByOther = [this](const std::string& key) {
		return m_collab.assetLockedByOther(key);
	};
	// Inside a session a delete and a rename are REQUESTS: they break every
	// reference to the old name, so the host decides and every machine moves at
	// once. Both answer false when there is no session, which is the ordinary
	// case and means "just do it".
	assets.requestDelete = [this](const std::string& key, bool folder) {
		return m_collab.inSession() && m_collab.requestAssetDelete(key, folder);
	};
	assets.requestMove = [this](const std::string& oldKey, const std::string& newKey,
	                            bool folder) {
		return m_collab.inSession() && m_collab.requestAssetRename(oldKey, newKey, folder);
	};
	assets.publishCreate = [this](const std::string& rel, const std::string& abs) {
		if (m_collab.inSession()) m_collab.publishAssetCreate(rel, abs);
	};
	// The on-disk half of a retarget goes on the editor's single queue, never
	// inline: the collaboration path rewrites the same files from a worker, and
	// two walks over one file lose one of the two rewrites outright.
	assets.enqueueRetarget = [this](const std::string& oldRel, const std::string& newRel,
	                                bool folder) {
		enqueueRetargetOnDisk(oldRel, newRel, folder);
	};
	// What the Content Browser's create menu would offer in THIS project. Same
	// rule as kLevelScriptExcluded above: MCP must not create what the menu
	// refuses. The gate is the project's scripting language (one language per
	// project).
	assets.creatableTypes = [this] {
		const auto& proj = m_projectManager.currentProject();
		std::vector<HE::AssetType> out {
			HE::AssetType::Widget,
			HE::AssetType::Theme,
			HE::AssetType::InputAction,
			HE::AssetType::InputMappingContext,
			HE::AssetType::ParticleSystem,
			HE::AssetType::AnimatorStateMachine,
			HE::AssetType::BoneMask,
			HE::AssetType::BlendSpace,
			HE::AssetType::PropertyAnimClip,
			HE::AssetType::Sequence,
			HE::AssetType::CameraShake,
			HE::AssetType::StructType,
			HE::AssetType::EnumType,
			HE::AssetType::SaveGameTemplate,
		};
		// Materials in every project: with Advanced Shader Effects off they are
		// limited to the nodes the software renderer runs, not refused.
		out.push_back(HE::AssetType::Material);
		out.push_back(HE::AssetType::MaterialFunction);
		switch (proj.scriptLanguage)
		{
		case ProjectScriptLanguage::HorizonCode:
			out.push_back(HE::AssetType::HorizonCodeClass);
			break;
		case ProjectScriptLanguage::Lua:
		case ProjectScriptLanguage::Python:
			out.push_back(HE::AssetType::Script);
			break;
		// A C++ project's logic asset is a source file under Source/, written by
		// the C++ class dialog rather than by a .hasset stub. Nothing to offer
		// here — and offering a Script would quietly make it a two-language
		// project.
		case ProjectScriptLanguage::Cpp:
			break;
		}
		return out;
	};
	assets.scriptLanguage = [this] {
		return m_projectManager.currentProject().scriptLanguage == ProjectScriptLanguage::Python
			? HE::ScriptLanguage::Python : HE::ScriptLanguage::Lua;
	};
	// The editor's bookkeeping around a file that appeared, moved or went away.
	// The thumbnail cache and the open tabs are the two the tools cannot reach
	// themselves, and a tab left open on a deleted asset is the expensive one:
	// Save All works off the panel behind it and would write the asset back.
	assets.onAssetGone = [this](const std::string& abs) {
		AssetThumbnailCache::invalidate(abs);
		AppContext ctx = makeContext();
		for (auto& t : ctx.tabs)
			if (t.closable && t.assetPath == abs) t.open = false;
		EditorUI::discardPanelState(ctx, abs);
		m_contentRefreshPending = true;
	};
	assets.onAssetAppeared = [this](const std::string&) {
		m_contentRefreshPending = true;
	};
	assets.onAssetMoved = [this](const std::string& oldAbs, const std::string& newAbs, bool folder) {
		AssetThumbnailCache::invalidate(oldAbs);
		AssetThumbnailCache::invalidate(newAbs);
		EditorTabs::retarget(m_tabs, oldAbs, newAbs, folder);
		m_contentRefreshPending = true;
	};
	assets.projectRoot = [this] {
		const std::string projFile = m_projectManager.currentProject().path;
		return projFile.empty() ? std::string()
		                        : std::filesystem::path(projFile).parent_path().string();
	};
	assets.contentDirName = [] { return std::string("Content"); };

	HE::Ed::registerAssetTools(m_mcp->registry(), contentManager(), std::move(assets));

	// ── The scene as a file ─────────────────────────────────────────────────
	// The save/create/open half of the entity tools: without it a client could
	// place a hundred objects and nothing outlived the session.
	//
	// `saveScene` and `openScene` are this class's OWN members rather than a
	// re-implementation, so an MCP save takes the scene thumbnail and an MCP open
	// preloads the asset references and warms the material pipelines exactly as
	// the File menu's do. The one thing the menu has that MCP does not is the
	// save prompt — that guard is replicated inside the tools (see McpSceneHooks).
	HE::Ed::McpSceneHooks scene;
	scene.currentScenePath = [this] { return m_currentScenePath; };
	scene.sceneDirty       = [this] { return sceneHasUnsavedChanges(); };
	scene.isPlaying        = [this] { return m_isPlaying; };
	scene.inSession        = [this] { return m_collab.inSession(); };
	scene.entityCount      = [this]() -> int {
		if (!m_editorWorld) return -1;
		int n = 0;
		m_editorWorld->registry().view<entt::entity>().each([&](auto) { ++n; });
		return n;
	};
	scene.rootUuid = [this]() -> std::string {
		if (!m_editorWorld) return {};
		return HE::Ed::uuidOf(*m_editorWorld, m_editorWorld->rootEntity());
	};
	scene.saveScene      = [this](const std::string& abs) { return saveSceneToPath(abs); };
	scene.openScene      = [this](const std::string& abs) { return openScene(abs); };
	scene.publishCreate  = [this](const std::string& rel, const std::string& abs) {
		if (m_collab.inSession()) m_collab.publishAssetCreate(rel, abs);
	};
	scene.onAssetAppeared = [this](const std::string&) { m_contentRefreshPending = true; };

	HE::Ed::registerSceneTools(m_mcp->registry(), contentManager(), std::move(scene));

	// ── Shaping the ground ──────────────────────────────────────────────────
	// Everything else about a terrain edit — undo, the publish to a session, the
	// play-mode refusal — comes from the gateway, so the only thing the tools
	// need from this class is the rebuild the Landscape brush also makes at the
	// end of a stroke.
	HE::Ed::McpTerrainHooks terrain;
	terrain.regenerate = [this] {
		if (!m_editorWorld) return;
		TerrainSystem::updateTerrains(*m_editorWorld, contentManager(), renderer());
	};
	HE::Ed::registerTerrainTools(m_mcp->registry(), m_commands, std::move(terrain));

	// ── The widget tree of a UI Widget asset ────────────────────────────────
	// The one hook worth reading twice is `liveTree`. A widget open in the
	// Designer is held by that tab, and the loaded asset is only a copy the tab
	// rewrites on every edit — so an MCP edit has to land in the TAB or the
	// human's next Save writes over it. When no tab holds it there is nothing
	// to be behind and the tools write the file themselves; see McpWidgetHooks.
	HE::Ed::McpWidgetHooks widget;
	widget.isPlaying     = [this] { return m_isPlaying; };
	widget.lockedByOther = [this](const std::string& rel) {
		// A content asset's collab key IS its content-relative path (the same
		// translation collabSyncKey makes), so it passes through untouched.
		return m_collab.assetLockedByOther(rel);
	};
	widget.liveTree   = [](const std::string& rel) { return UIEditorPanel::liveTree(rel); };
	widget.markEdited = [this](const std::string& rel) {
		AppContext ctx = makeContext();
		UIEditorPanel::markEdited(ctx, rel);
	};
	widget.save = [this](const std::string& rel) {
		AppContext ctx = makeContext();
		return UIEditorPanel::saveByContentPath(ctx, rel);
	};
	widget.isDirty = [](const std::string& rel) {
		return UIEditorPanel::isDirtyByContentPath(rel);
	};
	HE::Ed::registerWidgetTools(m_mcp->registry(), contentManager(), std::move(widget));

	// ── What the game is played with ────────────────────────────────────────
	// The opposite decision from the widget hooks above, and McpInputHooks says
	// why: the Input Asset editor keeps no undo, so there is no safe way to land
	// an MCP edit in an open tab. A tab with unsaved changes is refused; a clean
	// one is told to re-read the file, which is the same path a collaboration
	// peer's change takes.
	HE::Ed::McpInputHooks input;
	input.isPlaying     = [this] { return m_isPlaying; };
	input.lockedByOther = [this](const std::string& rel) {
		return m_collab.assetLockedByOther(rel);
	};
	input.isDirty        = [](const std::string& rel) {
		return InputAssetPanel::isDirtyByContentPath(rel);
	};
	input.reloadFromDisk = [](const std::string& rel) {
		return InputAssetPanel::reloadByContentPath(rel);
	};
	HE::Ed::registerInputTools(m_mcp->registry(), contentManager(), std::move(input));

	// ── What a surface looks like ───────────────────────────────────────────
	// The same decision as the input tools above — an open tab with unsaved
	// edits is refused, a clean one is told to re-read — for a different reason
	// than theirs: the Material Editor HAS undo, but the only way to land an
	// edit in its tab is applyToMaterial, which needs an AppContext and would be
	// a second regenerate path to keep in step with the first. See
	// McpMaterialHooks.
	HE::Ed::McpMaterialHooks material;
	material.isPlaying     = [this] { return m_isPlaying; };
	material.lockedByOther = [this](const std::string& rel) {
		return m_collab.assetLockedByOther(rel);
	};
	material.isDirty = [](const std::string& rel) {
		return MaterialEditorPanel::isDirtyByContentPath(rel);
	};
	material.reloadFromDisk = [](const std::string& rel) {
		return MaterialEditorPanel::reloadByContentPath(rel);
	};
	// The same node set the Material Editor's add menu offers (MaterialEditorPanel
	// ::cpuNodesOnly): with Advanced Shader Effects off, what the CPU can run.
	material.cpuNodesOnly = [this] {
		const auto& proj = m_projectManager.currentProject();
		return proj.appProject && !proj.advancedShaderEffects;
	};
	material.publishCreate = [this](const std::string& rel, const std::string& abs) {
		if (m_collab.inSession()) m_collab.publishAssetCreate(rel, abs);
	};
	material.onAssetAppeared = [this](const std::string&) { m_contentRefreshPending = true; };
	HE::Ed::registerMaterialTools(m_mcp->registry(), contentManager(), std::move(material));

	// ── The editor's unit of reuse ──────────────────────────────────────────
	// The only tool family that takes both halves of the editor: the gateway,
	// because a placement is a scene change and has to be undoable like every
	// other one, and the content manager, because the thing being placed is an
	// asset. No tab hooks — a prefab has no editor tab to be behind. See
	// McpPrefabHooks.
	HE::Ed::McpPrefabHooks prefab;
	prefab.isPlaying     = [this] { return m_isPlaying; };
	prefab.lockedByOther = [this](const std::string& rel) {
		return m_collab.assetLockedByOther(rel);
	};
	prefab.publishCreate = [this](const std::string& rel, const std::string& abs) {
		if (m_collab.inSession()) m_collab.publishAssetCreate(rel, abs);
	};
	prefab.onAssetAppeared = [this](const std::string&) { m_contentRefreshPending = true; };
	HE::Ed::registerPrefabTools(m_mcp->registry(), contentManager(), m_commands,
	                            std::move(prefab));

	// ── A project's own types ────────────────────────────────────────────────
	// The same open-tab decision as input and material, plus one hook neither of
	// those needs: in a C++ project the definitions ARE C++ types, so a write has
	// to regenerate Source/Generated/GameTypes.h exactly as the panel's Save
	// does — otherwise gameplay code compiles against yesterday's struct and the
	// mismatch surfaces as a compile error nobody can trace to an MCP call.
	HE::Ed::McpTypeHooks types;
	types.isPlaying     = [this] { return m_isPlaying; };
	types.lockedByOther = [this](const std::string& rel) {
		return m_collab.assetLockedByOther(rel);
	};
	types.isDirty = [](const std::string& rel) {
		return TypeAssetPanel::isDirtyByContentPath(rel);
	};
	types.reloadFromDisk = [](const std::string& rel) {
		return TypeAssetPanel::reloadByContentPath(rel);
	};
	types.onTypesChanged = [this] {
		if (m_projectManager.currentProject().scriptLanguage != ProjectScriptLanguage::Cpp)
			return;
		std::filesystem::path projectPath = m_projectManager.currentProject().path;
		if (std::filesystem::is_regular_file(projectPath))
			projectPath = projectPath.parent_path();
		if (!projectPath.empty()) HE::writeCppTypesHeader(projectPath);
	};
	HE::Ed::registerTypeTools(m_mcp->registry(), contentManager(), std::move(types));

	// ── An emitter's values ──────────────────────────────────────────────────
	// The same four gates as material and types, plus the one thing a particle
	// save does besides writing the file: every live ParticleSystemComponent
	// already using the asset has to re-resolve, or the edit shows up only the
	// next time that entity's own particleAssetId changes. That is the second
	// half of ParticleGraphEditorPanel::saveToDisk.
	HE::Ed::McpParticleHooks particles;
	particles.isPlaying     = [this] { return m_isPlaying; };
	particles.lockedByOther = [this](const std::string& rel) {
		return m_collab.assetLockedByOther(rel);
	};
	particles.isDirty = [](const std::string& rel) {
		return ParticleGraphEditorPanel::isDirtyByContentPath(rel);
	};
	particles.reloadFromDisk = [](const std::string& rel) {
		return ParticleGraphEditorPanel::reloadByContentPath(rel);
	};
	particles.onGraphChanged = [this](const std::string& rel) {
		if (!m_editorWorld) return;
		// idForPath, not loadAsset: this runs right after the write, and the only
		// question is which resident asset the path stands for.
		const HE::UUID id = contentManager().idForPath(rel);
		if (id == HE::UUID{}) return;
		for (auto [e, ps] : m_editorWorld->registry().view<ParticleSystemComponent>().each())
			if (ps.particleAssetId == id) ParticleSystem::markConfigDirty(ps);
	};
	HE::Ed::registerParticleTools(m_mcp->registry(), contentManager(), std::move(particles));

	// ── The animation assets ─────────────────────────────────────────────────
	// Two panels behind one family, so the two tab questions dispatch on which
	// one holds the path — the same "ask everyone, the owner answers" shape the
	// save and reload chains use. The live-invalidate is deliberately only for
	// the state machine: BlendSpacePanel's own Save does not do it either.
	HE::Ed::McpAnimatorHooks anim;
	anim.isPlaying     = [this] { return m_isPlaying; };
	anim.lockedByOther = [this](const std::string& rel) {
		return m_collab.assetLockedByOther(rel);
	};
	anim.isDirty = [](const std::string& rel) {
		return AnimatorStateMachineEditorPanel::isDirtyByContentPath(rel) ||
		       BlendSpacePanel::isDirtyByContentPath(rel);
	};
	anim.reloadFromDisk = [](const std::string& rel) {
		const bool a = AnimatorStateMachineEditorPanel::reloadByContentPath(rel);
		const bool b = BlendSpacePanel::reloadByContentPath(rel);
		return a || b;
	};
	anim.onGraphChanged = [this](const std::string& rel) {
		if (!m_editorWorld) return;
		const HE::UUID id = contentManager().idForPath(rel);
		if (id == HE::UUID{}) return;
		for (auto [e, sm] : m_editorWorld->registry().view<AnimatorStateMachineComponent>().each())
			if (sm.stateMachineAssetId == id) AnimationStateMachineSystem::markConfigDirty(sm);
	};
	HE::Ed::registerAnimatorTools(m_mcp->registry(), contentManager(), std::move(anim));

	// ── What a clip announces ────────────────────────────────────────────────
	// Three gates instead of four, and the dirty one is asked differently: the
	// Skeletal Mesh Editor's unsaved clip edits are keyed by the CLIP's
	// content-relative path (ContentManager stores `asset.path` relative), not by
	// the tab's absolute one — so this family needs no ByContentPath pair. There
	// is no reload hook either: the loaded clip is that tab's edit buffer, so it
	// shows the write on its next frame, and AnimationNotify walks the same
	// vector, so nothing resolved needs invalidating.
	HE::Ed::McpClipHooks clips;
	clips.isPlaying     = [this] { return m_isPlaying; };
	clips.lockedByOther = [this](const std::string& rel) {
		return m_collab.assetLockedByOther(rel);
	};
	clips.isDirty = [](const std::string& rel) {
		return SkeletalMeshEditorPanel::isDirty(rel);
	};
	HE::Ed::registerClipTools(m_mcp->registry(), contentManager(), std::move(clips));

	// ── A cutscene ───────────────────────────────────────────────────────────
	// The four gates of the particle family, plus the one question only a
	// sequence asks: who its bindings ARE in the open scene. That lookup goes
	// through findByEntityId like the runtime's, never by name.
	HE::Ed::McpSequenceHooks seq;
	seq.isPlaying     = [this] { return m_isPlaying; };
	seq.lockedByOther = [this](const std::string& rel) {
		return m_collab.assetLockedByOther(rel);
	};
	seq.isDirty = [](const std::string& rel) {
		return CinematicPanel::isDirtyByContentPath(rel);
	};
	seq.reloadFromDisk = [](const std::string& rel) {
		return CinematicPanel::reloadByContentPath(rel);
	};
	seq.findActor = [this](const HE::UUID& id, std::string& name, bool& isCamera) {
		if (!m_editorWorld) return false;
		const Entity e = m_editorWorld->findByEntityId(id);
		if (e == entt::null) return false;
		auto& reg = m_editorWorld->registry();
		name     = reg.all_of<NameComponent>(e) ? reg.get<NameComponent>(e).name : std::string();
		isCamera = reg.all_of<CameraComponent>(e);
		return true;
	};
	HE::Ed::registerSequenceTools(m_mcp->registry(), contentManager(), std::move(seq));

	// ── Making the project run ───────────────────────────────────────────────
	// The two Build menu actions and the window they both report into. Neither
	// start hook decides anything: the panels own the worker, the refusals and
	// the step list, exactly as they do when the human presses the row, and the
	// tools only supply the profile and read the model back out.
	HE::Ed::McpBuildHooks build;
	build.project = [this]() -> ProjectData* {
		auto& p = m_projectManager.currentProject();
		return p.path.empty() ? nullptr : &p;
	};
	build.startExport = [this](const ExportProfile& p, std::string& err) {
		AppContext ctx = makeContext();
		return ExportDialogPanel::startFromProfile(ctx, p, &err);
	};
	build.gameLogicAvailable = [this] {
		const AppContext ctx = makeContext();
		return GameLogicBuildPanel::available(ctx);
	};
	build.startGameLogicBuild = [this](std::string& err) {
		// `start` refuses with a notification rather than a return value, so the
		// two conditions it refuses on are asked here first — a client that gets
		// "started: true" and then sees nothing happen has no way to find out why.
		AppContext ctx = makeContext();
		if (!GameLogicBuildPanel::available(ctx))
		{ err = "this project has no native game logic"; return false; }
		if (GameLogicBuildPanel::running() || BuildProgressDialog::Build::running())
		{ err = "a build is already running"; return false; }
		GameLogicBuildPanel::start(ctx);
		return true;
	};
	// Both halves, because the two panels own two different workers and either
	// one holds the single Build window.
	build.buildRunning = [] {
		return BuildProgressDialog::Build::running() || GameLogicBuildPanel::running();
	};
	build.buildStatus = [] {
		const BuildProgressDialog::Snapshot s = BuildProgressDialog::snapshot();
		HE::Ed::McpBuildStatus out;
		out.hasRun       = s.hasRun;
		out.running      = s.running;
		out.kind         = s.kind == BuildProgressDialog::Kind::GameLogic
		                       ? "gamelogic" : "export";
		out.currentStep  = s.current;
		out.activity     = s.activity;
		out.finished     = s.finished;
		out.success      = s.success;
		out.message      = s.message;
		out.executable   = s.executable.string();
		out.runnableHere = s.runnableHere;
		out.interpretedHeadline = s.interpreted.headline;
		for (const HcFallbackReport::Notice& n : s.interpreted.classes)
			out.interpretedClasses.emplace_back(n.label, HcFallbackReport::describe(n));
		for (const auto& st : s.steps)
		{
			HE::Ed::McpBuildStep step;
			step.name          = st.name;
			step.state         = st.state == 1 ? "running"
			                   : st.state == 2 ? "done"
			                   : st.state == 3 ? "failed" : "pending";
			step.progress      = st.progress;
			step.indeterminate = st.indeterminate;
			step.detail        = st.detail;
			out.steps.push_back(std::move(step));
		}
		for (const auto& l : s.log)
			out.log.push_back(HE::Ed::McpBuildLogLine{ l.step, l.severity, l.text });
		return out;
	};
	HE::Ed::registerBuildTools(m_mcp->registry(), std::move(build));

	// ── The knobs ────────────────────────────────────────────────────────────
	// Three of these hooks are the whole reason the settings tools are not just
	// a struct write: the manifest has to be SAVED, the collision matrix has to
	// reach a running simulation, and the two values that are not in EditorConfig
	// at all (VSync, the backend name) live on the AppContext.
	HE::Ed::McpSettingsHooks settings;
	settings.project = [this]() -> ProjectData* {
		auto& p = m_projectManager.currentProject();
		return p.path.empty() ? nullptr : &p;
	};
	settings.saveProject = [this] {
		auto& p = m_projectManager.currentProject();
		return !p.path.empty() && m_projectManager.saveProject(p.path);
	};
	settings.applyCollisionLayers = [this] {
		// The same body AppContext::applyCollisionLayers carries, and the same
		// reason it is a callback rather than a PhysicsWorld pointer: that world
		// is created at play start and destroyed at play stop. Doing nothing
		// outside play mode is correct — the next play start reads the matrix
		// from the project itself.
		if (m_physicsWorld)
			m_physicsWorld->setCollisionLayers(m_projectManager.currentProject().collisionLayers);
	};
	settings.editorConfig = [this] { return &m_editorConfig; };
	// The editor writes config.json in OnShutdown and nowhere else, so without
	// this hook the honest answer would be "in effect now, on disk later". With
	// it, a setting a client asked for survives a crash.
	settings.persistEditorConfig = [this] { writeEditorConfig(); return true; };
	settings.readExternalSetting = [this](const std::string& key, nlohmann::json& out) {
		if (key == "display.vsync")   { out = m_vsync;        return true; }
		if (key == "display.backend") { out = m_backend_name; return true; }
		return false;
	};
	settings.writeExternalSetting = [this](const std::string& key,
	                                       const nlohmann::json& in, std::string& err) {
		if (key == "display.vsync")
		{
			if (!in.is_boolean()) { err = "expected a boolean"; return false; }
			// Through the Application AND the flag, which is exactly what
			// AppContext::setVSync does: the profiler's capture saves and
			// restores the app's vsync, so a flag set behind its back is a
			// capture that restores a stale value.
			const bool v = in.get<bool>();
			setVSync(v);
			m_vsync = v;
			return true;
		}
		err = "'" + key + "' is not writable";
		return false;
	};
	settings.applySetting = [this](const std::string& what, const EditorConfig& cfg) {
		// The field is already written; this is the half that reaches the frame
		// pacer, the same call AppContext::setMaxFps makes.
		if (what == "maxfps") setMaxFps(cfg.MaxFps);
	};
	HE::Ed::registerSettingsTools(m_mcp->registry(), std::move(settings));

	// A picture of the scene. The renderer's still-on-request path is the hook,
	// so the tool file never sees IRenderer beyond the camera struct — and the
	// test binary, which has no renderer, hands it a fake.
	HE::Ed::McpScreenshotHooks shot;
	shot.hasWorld    = [this] { return m_editorWorld != nullptr; };
	shot.backendName = [this] { return getRHIName(m_backend); };
	// The override the renderer holds RIGHT NOW: the Scene window pushes it every
	// frame (show flags included), so this is what the viewport is drawing, not
	// what EditorCamera would say if asked afresh.
	shot.liveCamera  = [this]() -> EditorCameraOverride {
		IRenderer* r = renderer();
		return r ? r->GetEditorCamera() : EditorCameraOverride{};
	};
	// The per-client cameras live in the editor, not in the tool: the viewport
	// draws them. The tool registers the client-gone hook that empties them.
	shot.cameras     = &m_mcpCameras;
	shot.renderImage = [this](const EditorCameraOverride& cam, std::uint32_t w,
	                          std::uint32_t h, std::vector<std::uint8_t>& rgba) {
		IRenderer* r = renderer();
		if (!r) return false;
		// The capture runs the ordinary frame, debug lines and all — grid,
		// selection, colliders, the way the viewport shows the scene. The MCP
		// camera gizmos are the exception: a client's own frustum in its own
		// picture is four lines meeting in the corners, and the others' would
		// make the picture depend on who else is connected. So the renderer
		// gets this frame's list without that range for the one frame, and the
		// full list back afterwards (the range is the debug block's, OnRender).
		const bool strip = m_mcpGizmoLineEnd > m_mcpGizmoLineBegin &&
		                   m_mcpGizmoLineEnd <= m_lastDebugLines.size();
		if (strip)
		{
			std::vector<DebugLine> bare;
			bare.reserve(m_lastDebugLines.size() - (m_mcpGizmoLineEnd - m_mcpGizmoLineBegin));
			bare.insert(bare.end(), m_lastDebugLines.begin(),
			            m_lastDebugLines.begin() + static_cast<std::ptrdiff_t>(m_mcpGizmoLineBegin));
			bare.insert(bare.end(),
			            m_lastDebugLines.begin() + static_cast<std::ptrdiff_t>(m_mcpGizmoLineEnd),
			            m_lastDebugLines.end());
			r->SetDebugLines(bare);
		}
		const bool ok = r->RenderSceneImage(cam, w, h, rgba);
		if (strip) r->SetDebugLines(m_lastDebugLines);
		return ok;
	};
	// Beside the endpoint file, never in the project: a screenshot a client
	// asked for is that client's, not a content file — and a project directory
	// is what ends up in git.
	shot.screenshotDir = [] {
		return (GlobalState::userDataDir() / "mcp-screenshots").string();
	};
	HE::Ed::registerScreenshotTools(m_mcp->registry(), std::move(shot));

	// The session. Reading it is always allowed; hosting, joining and leaving
	// only when whoever started this editor said so for this run — see
	// McpCollabHooks for why that is not a Preferences switch.
	HE::Ed::McpCollabHooks collab;
	collab.projectOpen = [this] { return m_projectLoaded && m_editorWorld != nullptr; };
	collab.displayName = [] { return CollabController::localIdentity().name; };
	if (const char* env = std::getenv("HE_MCP_COLLAB_CONTROL"))
		collab.controlAllowed = env[0] == '1';
	// The team server is the way into a team session; same gate, same hooks.
	HE::Ed::registerTeamTools(m_mcp->registry(), m_team, collab);
	HE::Ed::registerCollabTools(m_mcp->registry(), m_collab, std::move(collab));

	// The task board. Its one copy and its one writer are the panel's
	// (TaskBoardPanel.h, "Who owns the board"), so every hook goes there — a
	// second board saved from here would fight the panel's saves. The bridge
	// answers on the frame thread, outside the panel's draw loop, so edit()
	// directly rather than through the panel's post-frame queue.
	HE::Ed::McpTaskBoardHooks tasks;
	tasks.board = [this] {
		AppContext ctx = makeContext();
		return TaskBoardPanel::board(ctx);
	};
	tasks.edit = [this](const std::function<bool(HE::TaskBoard&)>& fn) {
		AppContext ctx = makeContext();
		return TaskBoardPanel::edit(ctx, fn);
	};
	tasks.lastError = [] { return TaskBoardPanel::lastError(); };
	tasks.author    = [] { return TaskBoardPanel::author(); };
	tasks.team      = [] { return TaskBoardPanel::team(); };
	HE::Ed::registerTaskBoardTools(m_mcp->registry(), std::move(tasks));

	// The Planner: the same one workspace the tab draws from (PlannerPanel::workspace), so
	// the tools and the open tab are one copy of the databases and one writer of the files.
	HE::Ed::McpPlannerHooks planner;
	planner.workspace = [this] {
		if (!m_mcpPlannerCtx) m_mcpPlannerCtx = std::make_unique<AppContext>(makeContext());
		return PlannerPanel::workspace(*m_mcpPlannerCtx);
	};
	planner.author = [] { return TaskBoardPanel::author(); };
	HE::Ed::registerPlannerTools(m_mcp->registry(), std::move(planner));

	// Several calls in one request. Last, after every family it can dispatch to:
	// it looks tools up by name at call time, so the order is for tools/list, not
	// for correctness — but a meta-tool listed before the tools it drives reads
	// backwards.
	HE::Ed::registerBatchTool(m_mcp->registry());
}

// ─── The gateway, wired to this editor ───────────────────────────────────────
// Everything EditorCommands asks of the editor, as functions. Two of them are
// worth reading twice:
//
//   • `requestLock` records the subject in m_mcpLocks. Only an external command
//     ever reaches it — checkLock skips Origin::Remote entirely and skips
//     Origin::User while setLockUserCommands is off, which it is and stays,
//     because turning it on would refuse a human's delete in the one frame
//     between clicking an entity and the host granting the lock.
//   • `afterCreate` deliberately does NOT call markSubtreeKnown. An entity a
//     client just made must stay UNKNOWN to the structural diff for one more
//     frame, because that diff is what publishes the create to the peers; the
//     remote handlers mark it precisely because there the create has already
//     happened elsewhere.
void EditorApplication::setupEditorCommands()
{
	m_commandSnapshotSink = std::make_unique<HE::Ed::SnapshotUndoSink>(
		&m_undo, [this] { return m_isPlaying; });
	m_commandSessionSink = std::make_unique<HE::Ed::CollabUndoSink>(&m_collabUndo);
	m_commands.setUndoSinks(m_commandSnapshotSink.get(), m_commandSessionSink.get());

	HE::Ed::EditorCommands::Hooks h;
	h.isPlaying = [this] { return m_isPlaying; };
	h.inSession = [this] { return m_collab.inSession(); };
	h.nowMs     = [] {
		return static_cast<std::uint64_t>(
			std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now().time_since_epoch()).count());
	};
	h.subjectFor = [this](std::uint32_t handle) { return m_collab.subjectFor(handle); };
	h.ownsLock   = [this](std::uint64_t s) { return m_collab.ownsLock(s); };
	h.lockedByOther = [this](std::uint64_t s) { return mcpLockedByOther(s); };
	h.requestLock = [this](std::uint64_t s) {
		rememberMcpLock(s);
		return m_collab.requestLock(s);
	};
	h.publishTransform = [this](std::uint64_t subject, const float pos[3],
	                            const float rot[3], const float scale[3],
	                            std::uint64_t nowMs) {
		m_collab.publishTransform(subject, pos, rot, scale, nowMs);
	};
	h.publishComponents = [this](std::uint32_t handle,
	                             const std::vector<std::uint8_t>& blob) {
		// The whole state, but a landscape without its grids: TerrainSync sends
		// what the command changed in them, as patches.
		const auto e = static_cast<Entity>(static_cast<entt::id_type>(handle));
		if (m_editorWorld && m_editorWorld->registry().valid(e) &&
		    m_editorWorld->registry().any_of<TerrainComponent, FoliageComponent>(e))
			m_collab.publishComponents(handle,
			                           HE::Ed::TerrainSync::serializeWithoutGrids(*m_editorWorld, e));
		else
			m_collab.publishComponents(handle, blob);
	};
	h.preloadAssetRefs = [this] {
		SceneSystems::preloadAssetRefs(*m_editorWorld, contentManager());
	};
	h.beforeDestroy = [this](Entity e, HE::Ed::Origin origin) {
		// Same order and the same reasons as deleteSelectedEntity: the bodies go
		// first, because after destroyEntity the hierarchy that names them is
		// gone, and the selection goes because a selected handle that no longer
		// exists is what the inspector dereferences next frame.
		if (m_isPlaying && m_physicsWorld)
			m_physicsWorld->removeEntityTree(*m_editorWorld, static_cast<uint32_t>(e));
		m_selection.remove(e);

		// ONLY for a peer's delete, and this is the echo protection rather than
		// bookkeeping: syncStructuralChanges publishes a destroy for everything
		// in m_structureKnown that no longer exists, so dropping the entry here
		// is how onRemoteDestroy says "they already know". For an external
		// delete it would be the opposite of what is wanted — the peers would
		// never hear that the client removed anything. deleteSelectedEntity, the
		// human's path, does not erase either.
		if (origin == HE::Ed::Origin::Remote) forgetStructureOf(e);
	};
	m_commands.setHooks(std::move(h));
}

// A subject an external client has taken — booked to THAT client. The gateway
// hook is only handed the subject; who caused the command is the registry's
// calling client, which the bridge sets around every tools/call (0 for a call
// with no bridge behind it).
void EditorApplication::rememberMcpLock(std::uint64_t subject)
{
	// Stamped now, not zero: the caller has just asked for this lock, and a zero
	// would make updateMcpLocks ask a second time in the same frame.
	const auto nowMs = static_cast<std::uint64_t>(
		std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now().time_since_epoch()).count());
	m_mcpLocks.take(subject, m_mcp->registry().callingClient(), nowMs);
}

// A client's connection is gone: its share goes back, and nobody else's. Runs
// inside m_mcp->update(), where the bridge sees the close.
void EditorApplication::releaseMcpLocksOf(HE::Ed::McpClientId client)
{
	for (const std::uint64_t subject : m_mcpLocks.clientGone(client))
	{
		// The human has it selected: followSelection holds the same session lock
		// for them, and handing it back would take it from under their hands.
		// The book forgets it either way — it is the selection's now.
		if (subject == m_collab.heldSubject()) continue;
		m_collab.releaseLock(subject);
	}
}

bool EditorApplication::mcpLockedByOther(std::uint64_t subject)
{
	// The replicated table, read the same way assetLockedByOther reads it: a
	// holder that is not us is a refusal the client can act on immediately,
	// without a round trip.
	const HE::Net::LockInfo* l = m_collab.lockFor(subject);
	return l && l->owner != m_collab.localParticipant();
}

// Keeping an external client's locks alive, and handing them back when it goes.
//
// Alive, because they are not the selection's: followSelection releases whatever
// it held the moment the human clicks elsewhere, and if the human happens to
// click an entity a client is editing, that release takes the client's lock with
// it. Re-asking is the whole repair — the lock table is replicated, so asking
// again for something we already hold costs nothing and is skipped anyway.
//
// Handed back, because a lock nobody is behind any more blocks a human from
// touching an entity for the rest of the session. Disconnect is the release
// signal rather than a timer: a timer would drop the lock a few seconds after an
// edit, and CollabUndo::dropUnowned would then throw the undo entry that edit
// produced (docs/mcp-editor-integration-plan.md §4). The disconnect is the
// HOLDING client's (releaseMcpLocksOf, via the registry's client-gone hook);
// a client whose socket stays open while it hangs is not noticed — there is no
// idle timeout on the bridge, on purpose, for the same undo reason.
void EditorApplication::updateMcpLocks(std::uint64_t nowMs)
{
	if (m_mcpLocks.empty()) return;

	if (!m_collab.inSession())
	{
		// The session ended; the locks went with it.
		m_mcpLocks.clear();
		return;
	}
	if (m_mcp->clientCount() == 0)
	{
		// What is still booked here belongs to nobody who can disconnect: the
		// anonymous caller (a tool invoked without the bridge). Every real
		// client's share went in releaseMcpLocksOf already — stop() reports
		// each connection too.
		for (const std::uint64_t subject : m_mcpLocks.takeAll())
			if (subject != m_collab.heldSubject()) m_collab.releaseLock(subject);
		return;
	}

	// Half a second between re-asks: a grant is one round trip, and asking every
	// frame in the meantime would put sixty requests on the wire for one answer.
	constexpr std::uint64_t kReaskMs = 500;
	auto& entries = m_mcpLocks.entries();
	for (auto it = entries.begin(); it != entries.end();)
	{
		if (m_collab.ownsLock(it->subject)) { ++it; continue; }
		if (mcpLockedByOther(it->subject))
		{
			// Someone else has it now. Forgetting it here is what keeps the next
			// command's answer honest — it will be locked_by_other rather than a
			// silent retry loop.
			it = entries.erase(it);
			continue;
		}
		if (nowMs - it->lastAskedMs >= kReaskMs)
		{
			m_collab.requestLock(it->subject);
			it->lastAskedMs = nowMs;
		}
		++it;
	}
}

void EditorApplication::syncStructuralChanges(std::uint64_t nowMs)
{
	if (!m_editorWorld) return;
	auto& reg = m_editorWorld->registry();

	// Nothing created, destroyed or moved since the last pass and nothing
	// waiting for a retry: the diff would find nothing (StructPassGate).
	const std::uint64_t epoch = m_editorWorld->structureEpoch();
	const bool pendingWork = !m_structureUnsendable.empty() ||
	                         !m_structureUndeletable.empty() ||
	                         m_structureReparentPending;
	if (!m_structureGate.due(epoch, pendingWork, nowMs)) return;
	m_structureGate.ran(epoch, nowMs);
	m_structureReparentPending = false;
	// A create still retrying for an entity that is gone by now (undone, a
	// peer's destroy) never comes up in newSubtreeRoots again, so its entry
	// would never leave — and would keep this pass running on every frame.
	for (auto it = m_structureUnsendable.begin(); it != m_structureUnsendable.end(); )
		it = reg.valid(it->first) ? std::next(it) : m_structureUnsendable.erase(it);

	// Entities the engine generates per machine — terrain chunks regenerate from
	// the TerrainComponent, environment lights belong to the Sky entity — must
	// NOT replicate: every peer makes its own, and sending them would duplicate
	// them on arrival. This is also precisely why network ids exist instead of
	// raw handles: these local entities consume handles independently on each
	// peer, so the allocators are never in lockstep.
	const auto isLocalOnly = [&reg](Entity e) {
		return reg.all_of<EnvironmentLightComponent>(e) ||
		       HE::isTerrainGenerated(reg, e);
	};

	std::unordered_set<Entity>& current = m_structureCurrent;
	current.clear();
	reg.view<entt::entity>().each([&](auto e) {
		if (!isLocalOnly(e)) current.insert(e);
	});

	// ── Created ──
	// One message per new SUBTREE, not per new entity. serializeSubtree carries
	// the whole subtree below `e`, so dropping a prefab of three entities used to
	// send three overlapping blobs — the root's (all three), then one for each
	// child on its own — and the receiver, which instantiates with preserveIds,
	// created the children a second time under their own uuid. A prefab drop came
	// out the other side duplicated, and applyPrefabJson's promise that the
	// preserveIds path "cannot collide, the subtree exists on the wire exactly
	// once" was false precisely because of this loop.
	//
	// Whether an entity is the TOP of a new subtree is the question, and its
	// parent answers it. The rule itself lives in StructuralSync.h so it can be
	// tested — this application object is not in the test binary, and the rule is
	// the half that was wrong.
	const HE::Ed::LocalOnlyFn localOnlyFn = [&](Entity e) { return isLocalOnly(e); };
	// Outside a session there is nobody to tell, and "not sent" is the correct and
	// permanent answer — so the bookkeeping still runs and the entity is never
	// looked at again. Asked once for the whole pass rather than inferred from
	// publishCreate's false, which conflates "no session" with "the send failed".
	const bool inSession = m_collab.inSession();
	for (const Entity e : HE::Ed::newSubtreeRoots(reg, current, m_structureKnown))
	{
		SceneSerializer serializer;
		std::vector<std::uint8_t> blob;
		{
			// Entities the peers already have that were moved under this new
			// subtree (Group) stay out of its blob — see DetachKnownDescendants.
			// The re-parent pass below moves the originals instead.
			HE::Ed::DetachKnownDescendants adopted(reg, e, m_structureKnown);
			blob = serializer.serializeSubtree(*m_editorWorld, e);
		}
		bool sent = true;
		if (!blob.empty() && inSession)
		{
			const Entity parent = HE::Ed::structParentOf(reg, e);
			const std::uint32_t parentHandle =
				parent == entt::null ? 0u
				                     : static_cast<std::uint32_t>(entt::to_integral(parent));
			sent = m_collab.publishCreate(
				static_cast<std::uint32_t>(entt::to_integral(e)), parentHandle, blob);
		}

		// ── A create that did NOT go out must not be recorded as one ──
		// This used to mark the subtree known unconditionally, and the return
		// value was discarded. sendStructural refuses a blob over maxSnapshotBytes
		// (64 MB) and, on a client, refuses while the connection list is
		// momentarily empty — and once marked, newSubtreeRoots skips the subtree
		// for good while publishDestroy later no-ops on entities that were never
		// announced. The subtree then exists here, exists for nobody else, and
		// nothing retries or says a word. That is not hypothetical: a sculpted and
		// painted Landscape carries its heightmap and layer weights as base64 in
		// the component, so one Landscape created during a session is a
		// tens-of-megabytes blob.
		//
		// The asymmetry was the giveaway. publishAsset hits the same class of
		// ceiling and posts a Problem about it, because "a 200 MB mesh vanishing
		// without a word is precisely what makes people stop believing a setting
		// does anything" — the structural path had the identical ceiling and said
		// nothing at all.
		if (!sent)
		{
			// Two different failures wear the same false, and they want opposite
			// treatment. A connection list that was empty for a moment will not be
			// a moment later, so retrying is exactly right and costs nothing. A
			// blob over the ceiling will never fit, and retrying it means
			// re-serialising tens of megabytes on every frame for the rest of the
			// session — trading a silent divergence for a frozen editor.
			//
			// Neither is distinguishable from here, so this gives up after a
			// second's worth of frames: long enough that a transport hiccup heals
			// unnoticed, short enough that the hopeless case stops early. Then the
			// subtree is marked known — not because it was sent, but because there
			// is nothing further to try — and the user is told once, by name, that
			// this entity is on their machine only.
			constexpr int kSendRetryFrames = 60;
			if (++m_structureUnsendable[e] < kSendRetryFrames) continue;
			m_structureUnsendable.erase(e);

			const std::string name =
				reg.all_of<NameComponent>(e) ? reg.get<NameComponent>(e).name
				                             : std::string("An entity");
			m_notifications.post(HE::Ed::NoteLevel::Critical,
				"\"" + name + "\" could not be sent to the others.",
				"It is too large for one message, or the connection dropped while it was "
				"being created. It exists on this machine only, and nothing will retry. "
				"Commit it through source control, or delete it and make it again once "
				"the session is stable.");
			HE::Ed::markSubtreeKnown(reg, e, localOnlyFn, m_structureKnown);
			continue;
		}
		m_structureUnsendable.erase(e);

		// Everything that went out inside that blob is known now. Marking only
		// the root would leave the descendants looking new on the very next
		// frame, and they would be published all over again — the same
		// duplication by a slower route.
		HE::Ed::markSubtreeKnown(reg, e, localOnlyFn, m_structureKnown);
	}

	// ── Re-parented ──
	// After the creates, so a move under a group made this frame finds the group
	// already announced (one TCP stream: the peer reads the create first).
	//
	// A known entity gets its parent recorded the first time it is seen here, and
	// its wire id cached with it: publishDestroy only looks ids up, it cannot read
	// them from an entity that is already gone, and the children of a subtree that
	// arrived or was created mid-session were never asked for theirs — deleting
	// one before anybody had selected it sent nothing at all.
	for (const Entity e : m_structureKnown)
		if (reg.valid(e) && !m_structureParent.count(e))
			m_collab.subjectFor(static_cast<std::uint32_t>(entt::to_integral(e)));
	HE::Ed::recordMissingParents(reg, m_structureKnown, m_structureParent);

	const Entity worldRoot = m_editorWorld->rootEntity();
	const auto wireHandle = [&](Entity p) -> std::uint32_t {
		// The world root is "no parent" on the wire: every peer has its own root
		// entity and maps 0 onto it (onRemoteReparent).
		return (p == entt::null || p == worldRoot)
			? 0u : static_cast<std::uint32_t>(entt::to_integral(p));
	};
	for (const HE::Ed::StructReparent& m :
	     HE::Ed::reparentedSince(reg, m_structureKnown, m_structureParent))
	{
		// A parent whose create has not gone out yet (refused, retrying) would
		// resolve to nothing on the far side, and the receiver would read that as
		// "the world root". Wait for it; the record stays, so this comes up again.
		if (m.to != entt::null && m.to != worldRoot && !m_structureKnown.count(m.to))
		{
			// Looked at again next frame only if that parent can still become
			// known: one that is local-only never will, and would pin the pass
			// to every frame (the fallback still looks once a second).
			if (current.count(m.to)) m_structureReparentPending = true;
			continue;
		}

		const std::uint64_t subject =
			m_collab.subjectFor(static_cast<std::uint32_t>(entt::to_integral(m.entity)));
		const HE::Net::LockInfo* lock = m_collab.lockFor(subject);
		if (lock && lock->owner != m_collab.localParticipant())
		{
			// Someone else is editing it: the host would refuse the move, and a
			// move that only happened here is the silent divergence this pass
			// exists to end. Put it back and say so.
			const Entity back = reg.valid(m.from) ? m.from : worldRoot;
			m_editorWorld->reparentEntity(m.entity, back);
			m_editorWorld->markHierarchyDirty();
			// Recorded where it actually ended up: a revert that could not land on
			// the recorded parent (gone, or refused) would otherwise be reported,
			// reverted and announced again on every frame.
			m_structureParent[m.entity] = HE::Ed::structParentOf(reg, m.entity);
			const std::string name =
				reg.all_of<NameComponent>(m.entity) ? reg.get<NameComponent>(m.entity).name
				                                    : std::string("The entity");
			m_notifications.post(HE::Ed::NoteLevel::Important,
				"\"" + name + "\" was not moved: " + lock->ownerName + " is editing it.",
				"It stays where it was. Try again once they have deselected it.");
			continue;
		}

		const float* t9 = nullptr;
		float t[9];
		if (const auto* tc = reg.try_get<TransformComponent>(m.entity))
		{
			const float v[9] = { tc->position.x, tc->position.y, tc->position.z,
			                     tc->rotation.x, tc->rotation.y, tc->rotation.z,
			                     tc->scale.x,    tc->scale.y,    tc->scale.z };
			std::memcpy(t, v, sizeof(t));
			t9 = t;
		}
		// False here is a connection that is momentarily gone (the lock case was
		// answered above): leave the record, the next pass sends it again.
		if (m_collab.publishReparent(static_cast<std::uint32_t>(entt::to_integral(m.entity)),
		                             wireHandle(m.to), t9))
			m_structureParent[m.entity] = m.to;
		else
			m_structureReparentPending = true;
	}

	// ── Destroyed ──
	// Collected first: erasing from the set while iterating it would invalidate
	// the iterator.
	std::vector<Entity> gone;
	for (const Entity e : m_structureKnown)
	{
		if (!current.count(e)) gone.push_back(e);
	}
	for (const Entity e : gone)
	{
		// A destroy that did not go out is not one the peers know about. This
		// used to erase the entry either way, so a refused destroy left the
		// entity alive everywhere but here. The delete paths now refuse a
		// peer-held subtree up front (withoutPeerHeld, EditorCommands), so what
		// is left is a connection gap: retry for a second's worth of frames,
		// the same rule as an unsendable create, then stop.
		if (!m_collab.publishDestroy(static_cast<std::uint32_t>(entt::to_integral(e))))
		{
			constexpr int kSendRetryFrames = 60;
			if (++m_structureUndeletable[e] < kSendRetryFrames) continue;
			HE_LOG_WARN(Editor, "Collab: a deletion could not be sent to the others; "
			                    "the entity may still exist on their machines");
		}
		m_structureUndeletable.erase(e);
		m_structureKnown.erase(e);
		m_structureParent.erase(e);
	}
}

void EditorApplication::applyAssetBytes(const std::string& relativePath,
                                        const std::vector<std::uint8_t>& bytes)
{
	// Write the bytes exactly as they arrived, then reload so open panels pick
	// the new content up. Writing the file rather than deserializing per asset
	// type is what keeps this uniform across HorizonCode, materials, UI widgets,
	// particle and animator graphs and scenes alike.
	//
	// collabLocalPath, not resolveSavePath: a C++ class lives under
	// <project>/Source, not under Content, and resolving it against the content
	// root would drop the peer's file into the wrong tree.
	const std::string full = collabLocalPath(relativePath);
	if (full.empty()) return;
	{
		std::error_code ec;
		std::filesystem::create_directories(std::filesystem::path(full).parent_path(), ec);
		std::ofstream out(full, std::ios::binary | std::ios::trunc);
		if (!out) return;
		out.write(reinterpret_cast<const char*>(bytes.data()),
		          static_cast<std::streamsize>(bytes.size()));
		if (!out) return;
	}
	// Only content assets are registered with the ContentManager; a raw source
	// file has nothing to reload there. The open tab is refreshed by the caller.
	if (relativePath.rfind(kSourceKeyPrefix, 0) == 0) return;

	// loadAsset is a no-op for a path that is already loaded, and every asset a
	// tab shows IS loaded: the tab reload the caller does next would re-read the
	// copy from before the peer's edit, seed its collab mirror from it, and keep
	// showing that once the hot-reload poll caught up, because nothing reloads
	// the tab a second time. So the copy is replaced here, the way the poll
	// replaces one (same UUID, every reference stays valid), and not left to the
	// poll noticing a newer mtime.
	ContentManager& cm = contentManager();
	if (cm.isLoaded(relativePath))
	{
		const HE::UUID old = cm.idForPath(relativePath);
		cm.unloadAsset(old);
		const HE::UUID id = cm.loadAsset(relativePath);
		if (!(id == HE::UUID{}))
		{
			m_reloadedByPeer.push_back(id);
			m_hotReloadTimer = 1.5f;   // the poll's follow-up, on the next frame
		}
		return;
	}
	cm.loadAsset(relativePath);
}

void EditorApplication::plannerFileSaved(const std::filesystem::path& file)
{
	// Planner pages write at every Enter: grouped longer than a scene save into one revision.
	m_teamSync.noteSaved(TeamSyncController::kPlannerDebounceMs);
	if (!m_collab.inSession()) return;
	const std::string root = projectRoot();
	if (root.empty()) return;
	std::error_code ec;
	const std::filesystem::path rel = std::filesystem::relative(file, std::filesystem::path(root) / "Config", ec);
	if (ec || rel.empty()) return;
	const std::string key = std::string(CollabController::kConfigKeyPrefix) + rel.generic_string();
	if (CollabController::isConfigSyncKey(key)) m_collab.publishAsset(key, file.string());
}

void EditorApplication::applyTeamSyncFile(const std::string& projectRelPath)
{
	// TeamSyncService has written the file already (on this thread, after
	// checking the local copy was the one it decided on). What is left is the
	// reload applyAssetBytes does after its own write, for content assets.
	const std::string root = projectRoot();
	if (root.empty()) return;
	const std::filesystem::path full = std::filesystem::path(root) / projectRelPath;
	HE_LOG_INFO(Editor, "Team sync: %s came from the team server", projectRelPath.c_str());

	// The open scene: a dirty one never gets here (setKeepLocal above keeps
	// the server's version off the disk until the save merges it), so this one
	// is clean and a teammate's save is simply shown, as the design says
	// (section 6.3), without SceneDiskWatch's Reload / Keep question: there is
	// nothing of the user's to keep.
	if (!m_currentScenePath.empty() &&
	    std::filesystem::path(m_currentScenePath).lexically_normal() == full.lexically_normal())
	{
		const std::string scene = m_currentScenePath;   // openScene rewrites it
		openScene(scene);
		SceneDiskWatch::remember(scene);
		return;
	}
	std::error_code ec;
	const std::filesystem::path contentRoot(contentManager().contentRoot());
	const std::filesystem::path rel = std::filesystem::relative(full, contentRoot, ec);
	const std::string relText = rel.generic_string();
	if (ec || relText.empty() || relText.rfind("..", 0) == 0) return;   // not under Content
	if (!std::filesystem::exists(full, ec)) return;                      // removed: nothing to re-read

	ContentManager& cm = contentManager();
	if (cm.isLoaded(relText))
	{
		const HE::UUID old = cm.idForPath(relText);
		cm.unloadAsset(old);
		const HE::UUID id = cm.loadAsset(relText);
		if (!(id == HE::UUID{}))
		{
			m_reloadedByPeer.push_back(id);
			m_hotReloadTimer = 1.5f;
		}
	}
	EditorUI::reloadAssetTabFromDisk(full.generic_string());
}

// ─── Duplicate / cut / copy / paste / delete ──────────────────────────────────
// All five go through the prefab serializer rather than touching components:
// serializeSubtree captures the entity AND everything parented under it, with
// every component the save path knows, and instantiatePrefab mints fresh entity
// UUIDs for the result — which is exactly right here (EntityIdComponent.h: two
// copies of one thing are two identities, or every reference that names one of
// them is ambiguous).

Entity EditorApplication::siblingParentFor(Entity source) const
{
	if (!m_editorWorld) return entt::null;
	const auto& reg = m_editorWorld->registry();
	if (source == entt::null || !reg.valid(source)) return m_editorWorld->rootEntity();
	const auto* hier = reg.try_get<HierarchyComponent>(source);
	if (!hier || hier->parent == entt::null || !reg.valid(hier->parent))
		return m_editorWorld->rootEntity();
	return hier->parent;
}

std::vector<Entity> EditorApplication::editableSelectionRoots() const
{
	std::vector<Entity> out;
	if (!m_editorWorld) return out;
	// roots() already drops handles the registry no longer knows and members
	// under another member; a child of a selected parent travels inside the
	// parent's subtree blob, so copying it on its own would double it.
	for (Entity e : m_selection.roots(m_editorWorld->registry()))
		if (!m_editorWorld->isBuiltin(e)) out.push_back(e);
	return out;
}

void EditorApplication::duplicateSelectedEntity()
{
	if (!m_editorWorld) return;
	const std::vector<Entity> sources = editableSelectionRoots();
	if (sources.empty()) return;

	// Capture everything first: the copies are minted beside their originals,
	// and a copy of A landing before B is captured must not end up inside B's
	// blob or, worse, be captured itself.
	SceneSerializer serializer;
	std::vector<std::pair<std::vector<std::uint8_t>, Entity>> blobs; // subtree, parent
	for (Entity src : sources)
	{
		std::vector<std::uint8_t> blob = serializer.serializeSubtree(*m_editorWorld, src);
		if (blob.empty()) continue;
		blobs.emplace_back(std::move(blob), siblingParentFor(src));
	}
	if (blobs.empty()) return;

	// Not while playing. An entry pushed here could never be replayed — the whole
	// session runs without an undo system (makeContext withholds it; see the
	// block above `.undoSys`) and play-stop clears the history regardless. It was
	// not merely useless either: pushUndo bumps EditorUndo::revision(), which
	// clearHistory does NOT reset, so a Ctrl+D during play left the scene marked
	// dirty — asterisk in the title bar — for a change the play-stop restore had
	// already thrown away.
	//
	// ONE snapshot for the whole selection, before the first copy: a single
	// Ctrl+Z takes all of them away again.
	if (!m_isPlaying) m_undo.snapshotNow("Duplicate Entity");
	std::vector<Entity> copies;
	for (const auto& [blob, parent] : blobs)
	{
		const Entity copy = serializer.instantiatePrefab(*m_editorWorld, blob, parent);
		if (copy == entt::null)
		{
			HE_LOG_ERROR(Editor, "%s", "EditorApplication: duplicate failed — a captured subtree did not read back");
			continue;
		}
		// A copy made DURING play is a spawn like any other and needs the same
		// physics representation, subtree included — otherwise Ctrl+D in PIE
		// produces a crate that falls through the floor, which is the very bug
		// this pass exists to remove, reintroduced by the editor's own tools.
		if (m_isPlaying && m_physicsWorld)
			m_physicsWorld->addEntityTree(*m_editorWorld, static_cast<uint32_t>(copy));
		copies.push_back(copy);
	}
	if (copies.empty()) return;
	// Selecting the copies is what makes the gesture useful: the next drag
	// moves the new objects, not the ones they came from.
	m_selection.setMany(copies);
	m_selection.setAnchor(copies.front());
	m_editorWorld->markHierarchyDirty();
}

void EditorApplication::copySelectedEntity(bool cut)
{
	if (!m_editorWorld) return;
	const std::vector<Entity> sources = editableSelectionRoots();
	if (sources.empty()) return;

	SceneSerializer serializer;
	std::vector<std::vector<std::uint8_t>> blobs;
	for (Entity src : sources)
	{
		std::vector<std::uint8_t> blob = serializer.serializeSubtree(*m_editorWorld, src);
		if (!blob.empty()) blobs.push_back(std::move(blob));
	}
	if (blobs.empty()) return;
	// Only overwrite the clipboard once the capture worked — a failed copy that
	// silently emptied it would lose whatever the user had put there before.
	m_entityClipboard = std::move(blobs);

	if (!cut) return;
	// The copy stands either way; only the removal half is refused.
	const std::vector<Entity> removable = withoutPeerHeld(sources, "cut", /*askHost=*/true);
	if (removable.empty()) return;
	m_selection.clear();
	if (!m_isPlaying) m_undo.snapshotNow("Cut Entity"); // see duplicateSelectedEntity()
	for (Entity src : removable)
	{
		// Re-checked rather than trusted: the roots are disjoint subtrees, but
		// entt reuses handles and a stale one could name something else.
		if (!m_editorWorld->registry().valid(src)) continue;
		// Same rule as the destroy service: the bodies go before the entities,
		// while the hierarchy that names them still exists.
		if (m_isPlaying && m_physicsWorld)
			m_physicsWorld->removeEntityTree(*m_editorWorld, static_cast<uint32_t>(src));
		m_editorWorld->destroyEntity(src);
	}
}

void EditorApplication::pasteEntityClipboard()
{
	if (!m_editorWorld || m_entityClipboard.empty()) return;

	// Beside the selection, not inside it: pasting a cube while a cube is
	// selected should give two cubes side by side, not one parented to the other.
	const Entity parent = siblingParentFor(m_selection.primary());
	SceneSerializer serializer;
	if (!m_isPlaying) m_undo.snapshotNow("Paste Entity"); // see duplicateSelectedEntity()
	std::vector<Entity> pasted;
	for (const std::vector<std::uint8_t>& blob : m_entityClipboard)
	{
		const Entity e = serializer.instantiatePrefab(*m_editorWorld, blob, parent);
		if (e == entt::null)
		{
			HE_LOG_ERROR(Editor, "%s", "EditorApplication: paste failed — a clipboard entry is not a readable subtree");
			continue;
		}
		// Pasting during play is a spawn — see duplicateSelectedEntity().
		if (m_isPlaying && m_physicsWorld)
			m_physicsWorld->addEntityTree(*m_editorWorld, static_cast<uint32_t>(e));
		pasted.push_back(e);
	}
	if (pasted.empty()) return;
	m_selection.setMany(pasted);
	m_selection.setAnchor(pasted.front());
	m_editorWorld->markHierarchyDirty();
}

void EditorApplication::forgetStructureOf(Entity root)
{
	// The whole subtree, not just the root: a peer's destroy took the children
	// with it there too, and leaving them known would make the next diff publish
	// one destroy per descendant back at everybody (receivers ignore them, but a
	// big prefab deleted by one peer cost a message per entity from every other).
	if (!m_editorWorld) return;
	auto& reg = m_editorWorld->registry();
	std::vector<Entity> stack{ root };
	while (!stack.empty())
	{
		const Entity e = stack.back();
		stack.pop_back();
		m_structureKnown.erase(e);
		m_structureParent.erase(e);
		if (!reg.valid(e)) continue;
		if (const auto* h = reg.try_get<HierarchyComponent>(e))
			stack.insert(stack.end(), h->children.begin(), h->children.end());
	}
}

std::vector<Entity> EditorApplication::withoutPeerHeld(const std::vector<Entity>& targets,
                                                      const char* verb, bool askHost)
{
	if (!m_collab.inSession() || !m_editorWorld) return targets;
	auto& reg = m_editorWorld->registry();
	const HE::Net::ParticipantId me = m_collab.localParticipant();

	// The whole subtree: a destroy takes the children with it, and the host only
	// checks the lock of the entity the message names — a child somebody was
	// editing used to die with an unheld parent.
	std::string holder;
	std::function<bool(Entity)> heldByPeer = [&](Entity e) -> bool {
		if (!reg.valid(e)) return false;
		const std::uint64_t subject =
			m_collab.subjectFor(static_cast<std::uint32_t>(entt::to_integral(e)));
		if (const HE::Net::LockInfo* lock = m_collab.lockFor(subject);
		    lock && lock->owner != me)
		{
			holder = lock->ownerName;
			return true;
		}
		if (const auto* h = reg.try_get<HierarchyComponent>(e))
			for (const Entity c : h->children)
				if (heldByPeer(c)) return true;
		return false;
	};

	std::vector<Entity> allowed;
	std::vector<Entity> held;
	std::string refusedName;
	std::string refusedHolder;
	int refused = 0;
	for (const Entity e : targets)
	{
		if (!heldByPeer(e)) { allowed.push_back(e); continue; }
		held.push_back(e);
		if (++refused == 1)
		{
			refusedName   = reg.all_of<NameComponent>(e) ? reg.get<NameComponent>(e).name
			                                             : std::string("An entity");
			refusedHolder = holder;
		}
	}
	// Not a dead end any more: the host decides, as it does for an asset somebody
	// is working on, and its row names the holder. Nothing moves here until the
	// approval comes back to every machine at once (onRemoteEntityOp). One batch
	// for the lot, so one Delete keypress is one row in the host's in-tray.
	if (refused > 0 && askHost)
	{
		const bool batch = held.size() > 1;
		if (batch) m_collab.beginAssetOpBatch();
		int asked = 0;
		for (const Entity e : held)
		{
			const std::string name = reg.all_of<NameComponent>(e)
				? reg.get<NameComponent>(e).name : std::string();
			const std::uint64_t subject =
				m_collab.subjectFor(static_cast<std::uint32_t>(entt::to_integral(e)));
			if (m_collab.requestEntityDelete(subject, name)) ++asked;
		}
		if (batch) m_collab.endAssetOpBatch();
		if (asked == refused)
		{
			const std::string what = refused == 1
				? "Asked the host to delete \"" + refusedName + "\""
				: "Asked the host to delete " + std::to_string(refused) + " entities";
			m_notifications.post(HE::Ed::NoteLevel::Info,
				what + ": " + refusedHolder + " is editing it or something under it.",
				"It stays until the host approves, then goes on every machine at once.");
			return allowed;
		}
	}
	if (refused > 0)
	{
		const std::string what = refused == 1
			? "\"" + refusedName + "\" was not " + verb
			: std::to_string(refused) + " entities were not " + verb;
		m_notifications.post(HE::Ed::NoteLevel::Important,
			what + ": " + refusedHolder + " is editing it or something under it.",
			"Nothing was removed for them on any machine. Try again once they have "
			"deselected it.");
	}
	return allowed;
}

void EditorApplication::deleteSelectedEntity()
{
	if (!m_editorWorld) return;
	// The whole selection, not just the primary: with a set, "select three,
	// press Delete, one goes" is the bug. Built-ins (root, sun, moon) stay.
	std::vector<Entity> targets;
	for (Entity e : m_selection.entities())
		if (e != entt::null && m_editorWorld->registry().valid(e) &&
		    !m_editorWorld->isBuiltin(e))
			targets.push_back(e);
	targets = withoutPeerHeld(targets, "deleted", /*askHost=*/true);
	if (targets.empty()) return;

	m_selection.clear();
	// ONE snapshot for the lot, so one Ctrl+Z brings all of them back.
	if (!m_isPlaying) m_undo.snapshotNow("Delete Entity"); // see duplicateSelectedEntity()
	for (Entity target : targets)
	{
		// A parent and its child both selected: the child went with the
		// parent's subtree, so its handle is dead by the time the loop reaches
		// it. entt reuses handles, so a stale one could name something else —
		// re-check rather than trust the list.
		if (!m_editorWorld->registry().valid(target)) continue;
		// Deleting during play takes the bodies with it, and takes them first: after
		// destroyEntity the subtree cannot be walked. step()'s reap would catch the
		// leftovers a frame later, but a frame of invisible wall where an object was
		// just deleted is exactly the ghost collider this pass removes.
		if (m_isPlaying && m_physicsWorld)
			m_physicsWorld->removeEntityTree(*m_editorWorld, static_cast<uint32_t>(target));
		m_editorWorld->destroyEntity(target);
	}
}

AppContext EditorApplication::makeContext()
{
	// Drop what the world no longer has BEFORE any panel reads the selection:
	// a peer's delete, a script's destroy or a hierarchy delete of a parent
	// whose child was also selected all leave handles behind, and the
	// contract on AppContext::selection is that every member is valid.
	if (m_editorWorld) m_selection.prune(m_editorWorld->registry());
	m_sdlDialogBridge.pendingDirResult  = &m_pendingDirResult;
	m_sdlDialogBridge.pendingDirReady   = &m_pendingDirReady;
	m_sdlDialogBridge.pendingFileResult = &m_pendingFileResult;
	m_sdlDialogBridge.pendingFileReady  = &m_pendingFileReady;

	return AppContext{
		.imguiReady          = m_imguiReady,
		.quit                = [this]{ m_quitConfirmed = true; Quit(); },
		.captureProjectThumbnail = [this]{ captureProjectThumbnail(); },
		.toggleProfilerCapture = [this]{ toggleProfilerCapture(); },
		.setVSync              = [this](bool v){ setVSync(v); m_vsync = v; },
		.setMaxFps             = [this](float f){ setMaxFps(f); m_editorConfig.MaxFps = f; },
		.editorConfig        = m_editorConfig,
		.vsync               = m_vsync,
		.backendName         = m_backend_name,
		.backend             = m_backend,
		.globalState         = m_globalState,
		.projectManager      = &m_projectManager,
		.renderer            = renderer(),
		.appInput            = &input(),
		.window              = window(),
		.world               = world(),
		.contentManager      = &contentManager(),
		.audioEngine         = &m_audioEngine,
		.uiAudioEngine       = &m_uiAudio,
		.gameInstanceGraph   = &m_gameInstanceGraph,
		.commitGameInstance  = [this]{
			++m_editorDocEdits;   // the diff gate's signal (editorDocDiffDue)
			m_gameInstance.setGraph(HorizonCode::toJson(m_gameInstanceGraph));
			saveGameInstanceGraph();
			// The GameInstance is what BUILDS an application's UI, so editing it
			// and not rebuilding the preview would leave the old widgets on
			// screen with the new graph behind them.
			if (m_projectManager.currentProject().appProject)
				m_appPreviewRestartPending = true;
		},
		.applyCollisionLayers = [this]{
			// Only while a simulation exists. Outside play mode there is nothing
			// to update and nothing to be wrong: the next play start builds its
			// PhysicsWorld and reads the matrix from the project itself.
			if (m_physicsWorld)
				m_physicsWorld->setCollisionLayers(m_projectManager.currentProject().collisionLayers);
		},
		.applyPhysicsSettings = [this]{
			// Gravity and the thread count: the fixed rate is read from the
			// project on every step already. Outside play mode there is no
			// world, and the next play start reads all of it from the project
			// itself.
			if (m_physicsWorld)
			{
				const auto& physics = m_projectManager.currentProject().settings.physics;
				m_physicsWorld->setGravity(physics.gravity);
				m_physicsWorld->setThreadCount(physics.threads);
				m_physicsWorld->setBudget({ physics.budgetMs, static_cast<uint32_t>(physics.eventsPerPoll) });
			}
		},
		.rvtDebugInfo = [this]() -> HE::landscape::RvtLandscape::DebugInfo {
			return m_rvtLandscape ? m_rvtLandscape->debugInfo() : HE::landscape::RvtLandscape::DebugInfo{};
		},
		.reloadLandscapeStamps = [this]() { m_landscapeStamps.reset(); },
		.propScriptEngine    = m_propScriptEngine.get(),
		.editorCamera        = &m_editorCamera,
		.selection           = m_selection,
		.isPlaying           = m_isPlaying,
		.playCells           = m_playCells ? &m_playCells->runtime() : nullptr,
		.appLivePreview      = m_projectManager.currentProject().appProject,
		// The toolbar button, and the ONE path that deliberately drops the
		// state: it exists to get out of one.
		.restartAppPreview   = [this]{ m_appPreviewRestartPending = true;
		                               m_appPreviewKeepState = false; },
		.isPaused            = m_isPaused,
		.playLog             = &m_playLog,
		.playLogMutex        = &m_playLogMutex,
		.playReportOpen      = &m_playReportOpen,
		.setPlayMode         = [this](bool play){ setPlayMode(play); },
		// Play as Host / Join…: park the intent, then start play mode normally.
		// Two steps rather than one, because a session needs the play world and
		// at the click there is not one yet (see startPlayNetSession).
		.playAsHost          = [this](int port){
			if (m_isPlaying) setPlayMode(false);
			m_playNetIntent = PlayNetIntent::Host;
			m_playNetPort   = port;
			setPlayMode(true);
		},
		.playAsJoin          = [this](const std::string& address, const std::string& code){
			if (m_isPlaying) setPlayMode(false);
			m_playNetIntent  = PlayNetIntent::Join;
			m_playNetAddress = address;
			m_playNetCode    = code;
			setPlayMode(true);
		},
		.netSessionStatus    = [this]{ return static_cast<int>(m_netSession.status()); },
		.netJoinCode         = [this]{
			return m_netSession.isAuthority() ? m_netSession.joinCode() : std::string();
		},
		.netBoundPort        = [this]{ return static_cast<int>(m_netSession.boundPort()); },
		.netPlayerCount      = [this]{ return static_cast<int>(m_netSession.roster().size()); },
		.netPingMs           = [this]{ return m_netSession.linkStats().pingMs; },
		.netLossPercent      = [this]{ return m_netSession.linkStats().lossPercent; },
		.netPropertyCount    = [this]{
			PropertyReplicator* p = m_netSession.properties();
			return p ? static_cast<int>(p->trackedCount()) : 0; },
		.netCostliestProperties = [this]{
			std::vector<std::string> out;
			PropertyReplicator* p = m_netSession.properties();
			if (!p) return out;
			char buf[128];
			for (const auto& c : p->costliestProperties(3))
			{
				std::snprintf(buf, sizeof(buf), "  %-14.14s %u B / %u", c.name.c_str(),
				              c.bytes, c.sends);
				out.emplace_back(buf);
			}
			return out; },
		// Both refuse to freeze an edit-mode session: there is no world tick to
		// gate there, and a pause that outlived play mode would silently swallow
		// the first frames of the NEXT one.
		.setPaused           = [this](bool paused)
		{
			// Resume while a script is stopped at a breakpoint = Continue: the
			// stopped run goes on first, then the world. Otherwise the tick
			// would resume around a chain frozen forever. Parked (m_hcResume),
			// not run here — this is the UI pass.
			if (!paused && m_gameInstance.runtime().isSuspended())
				m_hcResume = HcResume::Continue;
			m_isPaused = m_isPlaying && paused;
		},
		.stepFrame           = [this]
		{
			if (!m_isPlaying) return;
			// A frame step with a stopped script lets that run finish first —
			// one frame means one whole frame, scripts included.
			if (m_gameInstance.runtime().isSuspended())
				m_hcResume = HcResume::Continue;
			m_isPaused  = true;   // stepping a running scene pauses it first
			m_stepFrame = true;
		},
		.hcSuspended         = HcExecTrace::isPaused(),
		.stepNode            = [this]
		{
			if (m_gameInstance.runtime().isSuspended()) m_hcResume = HcResume::Step;
		},
		.reportPlayUIPointer = [this](float mx, float my, float vpW, float vpH,
		                              bool down, bool valid, float wheel,
		                              bool rightDown, bool doubleClick)
		{
			m_uiPointerX = mx; m_uiPointerY = my;
			m_uiViewportW = vpW; m_uiViewportH = vpH;
			m_uiPointerDown = down; m_uiPointerValid = valid;
			m_uiWheel = wheel;
			m_uiPointerRight = rightDown;
			// Sticky until consumed below: the panel reports it on the one frame
			// ImGui saw it, and this block may run before or after that.
			m_uiPointerDouble = m_uiPointerDouble || doubleClick;
		},
		.reportPlayUIRect = [this](float x, float y, float sx, float sy, unsigned win)
		{
			m_uiPanelX = x; m_uiPanelY = y;
			m_uiPanelScaleX = sx; m_uiPanelScaleY = sy;
			m_uiPanelWindow = win;
		},
		.currentScenePath    = m_currentScenePath,
		.sceneDirty          = sceneHasUnsavedChanges(),
		.exitRequested       = m_exitRequested,
		.saveSceneToPath     = [this](const std::string& p){ return saveSceneToPath(p); },
		.openScene           = [this](const std::string& p){ openScene(p); },
		.openSceneAdditive   = [this](const std::string& p){ openSceneAdditive(p); },
		.newScene            = [this]{ newScene(); },
		.endProjectRuntime   = [this]{ endProjectRuntime(); },
		.recoveryOffer       = m_recoveryOffer ? &*m_recoveryOffer : nullptr,
		.restoreRecovery     = [this]{
			const bool ok = restoreRecoveredScene();
			// Answered either way: a snapshot that would not load is logged by
			// restoreRecoveredScene and stays on disk for a look by hand, but
			// asking again next frame would be the same answer.
			m_recoveryOffer.reset();
			return ok;
		},
		.discardRecovery     = [this]{ m_autosave.discardPending(); m_recoveryOffer.reset(); },
		.deferRecovery       = [this]{ m_recoveryOffer.reset(); },
		.assetRecoveryOffers = m_assetRecoveryOffers.empty() ? nullptr : &m_assetRecoveryOffers,
		.assetRecoveryReplacedDir = m_assetAutosave.replacedDir(),
		.restoreAssetRecovery = [this](const std::string& key, std::string* error) {
			const auto written = m_assetAutosave.restorePending(key, error);
			if (!written) return false;
			// Answered: the entry goes, whether or not anything shows the file.
			std::erase_if(m_assetRecoveryOffers,
			              [&key](const HE::Ed::AssetRecoveryEntry& e) { return e.key == key; });
			// The ContentManager re-reads a loaded asset only on its hot-reload
			// poll; run that on the next frame and reload the tabs after it.
			m_hotReloadTimer = 1.5f;
			m_reloadTabsAfterPoll.push_back(*written);
			return true;
		},
		.discardAssetRecovery = [this](const std::string& key) {
			m_assetAutosave.discardPending(key);
			std::erase_if(m_assetRecoveryOffers,
			              [&key](const HE::Ed::AssetRecoveryEntry& e) { return e.key == key; });
		},
		.deferAssetRecovery  = [this]{ m_assetRecoveryOffers.clear(); },
		// ── Undo is an EDIT-MODE tool, and is switched off during play ────────
		// EditorUndo::restore clears the world and reloads it from a snapshot, so
		// every entt handle is reissued. FOUR play-session tables are keyed on
		// the old ones and not one of them is rebuilt afterwards:
		//   • PhysicsWorld's entityToBody / entityToCharacter — every entry now
		//     names an invalid handle, so step()'s reap destroys the collision of
		//     the entire scene on the next frame, silently;
		//   • EntityHost's instances — tick() reaps the ones whose entity is
		//     gone, firing Destruct on every HorizonCode entity class and never
		//     rebinding;
		//   • PlayerHost's players;
		//   • m_scriptInstances — Lua/Python onUpdate keeps running against
		//     entities that no longer exist, and collision dispatch matches
		//     nothing ever again.
		// Rebuilding only the physics would trade a scene with no colliders for a
		// scene whose scripts quietly stopped, which is the worse of the two
		// because nothing about it looks broken.
		//
		// And even a complete rebuild could not make the gesture MEAN anything
		// here: the snapshots pushed during a session capture the simulation
		// mid-flight (a crate halfway through a fall, a projectile that exists
		// only in this run), and leaving play mode restores the pre-play snapshot
		// and throws all of them away regardless.
		//
		// So this enforces the rule setPlayMode already states in both
		// directions — it clears the history entering play AND leaving it,
		// "edits made while playing are not undoable". The rule was simply never
		// enforced in between: a delete during PIE pushed a snapshot and made
		// canUndo true again.
		//
		// Withholding the SYSTEM rather than refusing in the callbacks is what
		// makes that visible: every reader is null-guarded (EditorUI's toolbar,
		// the Edit menu and the Ctrl+Z shortcut all gate on
		// `ctx.undoSys && canUndo()`), so the buttons grey out and the shortcut
		// goes quiet instead of a lit button that does nothing. It also stops the
		// PANELS recording: every one of them writes through this pointer, so no
		// inspector drag or terrain stroke made during play pushes an entry that
		// play-stop would only discard. The four entity gestures in this file do
		// not go through it and are gated on m_isPlaying at their own call sites
		// — see duplicateSelectedEntity().
		.undoSys             = m_isPlaying ? nullptr : &m_undo,
		// Refused here too, as a SILENT backstop for any caller that reaches the
		// callback without consulting undoSys first. Silent because with undoSys
		// null there is no such caller today: the footer buttons, the Edit menu
		// items and the Ctrl+Z shortcut all gate on `undoSys && canUndo()` and so
		// disable themselves, and the native menu command checks the same pair.
		// A notification here could therefore never be seen — it would only look
		// like the author had been told. Telling them is a UI job, and the place
		// for it is the disabled controls themselves: a disabled-state tooltip in
		// EditorUI, fed by a "why" string or callback on AppContext. Both live
		// outside this file, which is why there is no message here rather than an
		// unreachable one.
		// In a session the snapshot stack must never restore: it would bring the
		// whole world back under new handles and revert everyone else's work
		// (EditorUI routes its controls to collabUndo; this is the backstop for
		// any caller that reaches the callback directly).
		.undo                = [this]{
			if (m_isPlaying) return;
			if (m_collab.inSession()) { m_collabUndo.undo(); return; }
			if (m_undo.undo()) m_selection.clear();
		},
		.redo                = [this]{
			if (m_isPlaying) return;
			if (m_collab.inSession()) { m_collabUndo.redo(); return; }
			if (m_undo.redo()) m_selection.clear();
		},
		.duplicateEntity     = [this]{ duplicateSelectedEntity(); },
		.copyEntity          = [this]{ copySelectedEntity(false); },
		.cutEntity           = [this]{ copySelectedEntity(true);  },
		.pasteEntity         = [this]{ pasteEntityClipboard();    },
		.deleteEntity        = [this]{ deleteSelectedEntity();    },
		.askHostToRename     = [this](Entity e, const std::string& newName) -> bool {
			// Only the entity itself: a rename touches no child. Nobody else
			// holding it is the ordinary case — the rename happens here and the
			// component blob carries it, exactly as before.
			// Not during play: the panels then show the play world, whose
			// handles are not the session's entities.
			if (!m_collab.inSession() || !m_editorWorld || m_isPlaying || newName.empty())
				return false;
			auto& reg = m_editorWorld->registry();
			if (!reg.valid(e)) return false;
			const std::uint64_t subject =
				m_collab.subjectFor(static_cast<std::uint32_t>(entt::to_integral(e)));
			const HE::Net::LockInfo* lock = m_collab.lockFor(subject);
			if (!lock || lock->owner == m_collab.localParticipant()) return false;
			const std::string name = reg.all_of<NameComponent>(e)
				? reg.get<NameComponent>(e).name : std::string();
			if (!m_collab.requestEntityRename(subject, name, newName)) return false;
			m_notifications.post(HE::Ed::NoteLevel::Info,
				"Asked the host to rename \"" + name + "\" to \"" + newName + "\": " +
					lock->ownerName + " is editing it.",
				"The name changes on every machine at once when the host approves.");
			return true;
		},
		.entityClipboardFull = !m_entityClipboard.empty(),
		.revertPrefabOverride = [this](Entity root, const PrefabInstanceComponent::Override& o) {
			return revertPrefabOverride(root, o);
		},
		.revertPrefabRemoval  = [this](Entity root, const HE::UUID& t) { return revertPrefabRemoval(root, t); },
		.revertPrefabAddition = [this](Entity root, Entity e) { return revertPrefabAddition(root, e); },
		.pushToPrefab        = [this](Entity root) { return pushToPrefab(root); },
		.noteEntityEdited    = [this](Entity e) {
			// Into last frame's selection: recordPrefabEdits folds that into
			// its targets on the next revision bump, which the edit's own undo
			// snapshot provides. By uuid, like the rest of that list.
			if (!m_editorWorld) return;
			const auto& reg = m_editorWorld->registry();
			if (const auto* idc = reg.valid(e) ? reg.try_get<EntityIdComponent>(e) : nullptr)
				if (std::find(m_prefabEditLastSelection.begin(), m_prefabEditLastSelection.end(), idc->id)
				    == m_prefabEditLastSelection.end())
					m_prefabEditLastSelection.push_back(idc->id);
		},
		.projectLoaded       = m_projectLoaded,
		.contentRefreshPending = m_contentRefreshPending,
		.contentRefreshDone  = m_contentRefreshDone,
		.toolchainProbe      = m_toolchainChecked.load(std::memory_order_acquire)
		                           ? &m_toolchainProbe : nullptr,
		.recheckToolchain    = [this]{ startToolchainProbe(); },
		.startToolchainInstall = [this](bool needCmake, bool needCompiler){ startToolchainInstall(needCmake, needCompiler); },
		.toolchainInstallLog = [this]{ std::lock_guard<std::mutex> lk(m_installLogMutex); return m_installLog; },
		.toolchainInstalling = m_installRunning.load(std::memory_order_acquire),
		.toolchainInstallDone = m_installFinished.load(std::memory_order_acquire),
		.toolchainInstallOk  = m_installFinished.load(std::memory_order_acquire)
		                           && m_installAttempted.load(std::memory_order_acquire)
		                           && m_installExit.load(std::memory_order_acquire) == 0,
		.toolchainInstallControl = &m_installCtl,
		.cancelToolchainInstall  = [this]{ m_installCtl.cancel.store(true, std::memory_order_release); },
		.reloadGameLogic     = [this]{ return reloadGameLogic(); },
		.gitProbe            = m_gitChecked.load(std::memory_order_acquire)
		                           ? &m_gitProbe : nullptr,
		.recheckGit          = [this]{ startGitProbe(); },
		.setGitIdentity      = [this](std::string n, std::string e)
		                           { applyGitIdentity(std::move(n), std::move(e)); },
		.gitIdentityApplying = m_gitIdentityApplying.load(std::memory_order_acquire),
		.startGitInstall     = [this]{ startGitInstall(); },
		.startGitLfsInstall  = [this]{ startGitInstall(/*lfs=*/true); },
		.cancelGitInstall    = [this]{ m_gitInstallCancel.store(true, std::memory_order_release); },
		.gitInstallLog       = [this]{ std::lock_guard<std::mutex> lk(m_gitInstallLogMutex); return m_gitInstallLog; },
		.gitInstalling       = m_gitInstallRunning.load(std::memory_order_acquire),
		.gitInstallDone      = m_gitInstallFinished.load(std::memory_order_acquire),
		.gitInstallOk        = m_gitInstallOk.load(std::memory_order_acquire),
		.gitInstallIsLfs     = m_gitInstallIsLfs.load(std::memory_order_acquire),
		.routerProbe        = m_routerChecked.load(std::memory_order_acquire)
		                           ? &m_routerProbe : nullptr,
		.recheckRouter       = [this]{ startRouterProbe(); },
		// Plain reads, no atomics: m_claudeState is written only in
		// startClaudeProbe/pollClaudeProbe, and makeContext runs on the same
		// thread as both.
		.claudeProbe         = m_claudeState == 2 ? &m_claudeResult : nullptr,
		.claudeProbing       = m_claudeState == 1,
		.recheckClaude       = [this]{ startClaudeProbe(); },
		.git                 = &m_git,
		.teamSync            = &m_teamSync,
		.frametimeHistory    = m_frametimeHistory,
		.fpsHistorySize      = k_fpsHistorySize,
		.fpsHistoryOffset    = m_fpsHistoryOffset,
		.fpsAccum            = m_fpsAccum,
		.fpsAccumCount       = m_fpsAccumCount,
		.smoothFps           = m_smoothFps,
#ifdef HE_IMGUI_ENABLED
		.tabs                = m_tabs,
		.activeTab           = m_activeTab,
		.fontBody            = m_fontBody,
		.fontSubheading      = m_fontSubheading,
		.fontHeading         = m_fontHeading,
		.codeFont            = m_fontMono,
		.logoTexture         = m_logoTexture,
		.logoW               = m_logoW,
		.logoH               = m_logoH,
		.cbIcons             = {
			m_iconFolder,
			m_iconMaterial,
			m_iconModel2d,
			m_iconModel3d,
			m_iconScript,
			m_iconSound,
			m_iconTexture,
			m_iconScene,
			m_iconMaterialFunction,
			m_iconShader,
			m_iconPrefab,
			m_iconAnimationClip,
			m_iconPropertyAnimClip,
			m_iconWidget,
			m_iconHorizonCodeClass,
			m_iconInputAction,
			m_iconInputMappingContext,
			m_iconParticleSystem,
			m_iconAnimatorStateMachine,
			m_iconFont,
		},
		.toolbarIcons        = {
			m_iconPlay,
			m_iconStop,
			m_iconUndo,
			m_iconRedo,
		},
		.cbTreeWidth         = m_editorConfig.CbTreeWidth,
		.hubSelectedPreset   = m_hubSelectedPreset,
		.hubSelectedLang     = m_hubSelectedLang,
		.hubAdvancedShaderFx = m_hubAdvancedShaderFx,
		.hubProjectName      = m_hubProjectName,
		.hubProjectNameSize  = (int)sizeof(m_hubProjectName),
		.hubProjectDir       = m_hubProjectDir,
		.hubProjectDirSize   = (int)sizeof(m_hubProjectDir),
		.hubCreateError      = m_hubCreateError,
		.hubOpenError        = m_hubOpenError,
		.hubRemoveIndex      = m_hubRemoveIndex,
		.hubRemoveRequested  = m_hubRemoveRequested,
		.pendingDirResult    = m_pendingDirResult,
		.pendingDirReady     = m_pendingDirReady,
		.pendingFileResult   = m_pendingFileResult,
		.pendingFileReady    = m_pendingFileReady,
		.dialogBridge        = &m_sdlDialogBridge,
#endif
		.collab              = &m_collab,
		.team                = &m_team,
		.mcp                 = m_mcp.get(),
		.mcpCameras          = &m_mcpCameras,
		.notifications       = &m_notifications,
		.enqueueRetarget     = [this](const std::string& oldRel, const std::string& newRel,
		                              bool folder) { enqueueRetargetOnDisk(oldRel, newRel, folder); },
		.collabUndo          = &m_collabUndo,
		.collabKeyForPath    = [this](const std::string& p, bool folder) {
			return collabSyncKey(p, folder);
		},
	};
}

// ─── Play-in-editor ───────────────────────────────────────────────────────────
// Play: snapshot the editor world to a temp file (binary). Stop: wipe the
// world and restore the snapshot — any changes made by game systems while
// playing are discarded.
void EditorApplication::setPlayMouseCaptured(bool captured)
{
	const bool wasCaptured = m_playMouseCaptured;
	m_playMouseCaptured = captured;
	// SDL engages relative mode only while the *flagged* window holds keyboard focus
	// (SDL_UpdateRelativeMouseMode). With multi-viewport panels the focused window can
	// be a floating panel's OS window rather than the main one — so flag whichever
	// window actually has focus (updatePlayCameraController re-asserts this per frame
	// in case focus moves while captured).
	SDL_Window* const mainWin = window() ? window()->GetNativeWindow() : nullptr;
	SDL_Window* const focusWin = SDL_GetKeyboardFocus();
	if (captured)
	{
		if (SDL_Window* w = focusWin ? focusWin : mainWin)
		{
			SDL_SetWindowRelativeMouseMode(w, true);
			SDL_HideCursor();
			SDL_GetRelativeMouseState(nullptr, nullptr); // flush stale delta
		}
	}
	else if (wasCaptured) // skip the release work (esp. the warp) if nothing was captured
	{
		// Clear the flag from every window — focus may have wandered across several
		// viewport windows while captured, flagging each via the per-frame re-assert.
		int winCount = 0;
		if (SDL_Window** wins = SDL_GetWindows(&winCount))
		{
			for (int i = 0; i < winCount; ++i)
				SDL_SetWindowRelativeMouseMode(wins[i], false);
			SDL_free(wins);
		}
		SDL_ShowCursor();
		if (SDL_Window* w = focusWin ? focusWin : mainWin)
		{
			// Reappear mid-window instead of wherever the cursor last drifted.
			int ww = 0, wh = 0;
			SDL_GetWindowSize(w, &ww, &wh);
			SDL_WarpMouseInWindow(w, ww * 0.5f, wh * 0.5f);
		}
	}
	// While the game owns the input, stop ImGui from reacting: NoMouse blocks hover/
	// click, NoKeyboard blocks keyboard-nav (Space would otherwise activate the nav-
	// focused Play button), NoMouseCursorChange stops the SDL3 backend from re-showing
	// the hidden cursor every frame (imgui_impl_sdl3 UpdateMouseCursor). Esc restores
	// normal editor input so the UI is clickable again.
	if (m_imguiReady)
	{
		constexpr ImGuiConfigFlags kPlayFlags = ImGuiConfigFlags_NoMouse |
			ImGuiConfigFlags_NoKeyboard | ImGuiConfigFlags_NoMouseCursorChange;
		ImGuiIO& io = ImGui::GetIO();
		if (captured) io.ConfigFlags |= kPlayFlags;
		else          io.ConfigFlags &= ~kPlayFlags;
	}
}

// Free-fly camera while playing in the editor — mirrors GameApplication so PIE is
// navigable like the packaged game. Drives the scene's main camera (isMain, else the
// first) from raw mouse motion (look) + WASD/QE/Space/Ctrl (move). No-op unless
// playing AND the mouse is captured.
void EditorApplication::updatePlayCameraController(float dt)
{
	if (!m_isPlaying || !m_editorWorld || dt <= 0.0f) return;

	// Stick look does NOT require the mouse capture: a pad has no cursor to
	// fight ImGui over, and demanding Esc-to-capture before the right stick
	// works would be a rule nobody could discover. Mouse look keeps the
	// capture requirement it always had.
	// Player 1's stick (the camera follows player 1): all pads merged in
	// single player, slot 0 with several local players.
	const int   lookSlot = m_playerHost.devicesOf(0).gamepadSlot;
	const float stickX = input().gamepadAxisFiltered(SDL_GAMEPAD_AXIS_RIGHTX, lookSlot);
	const float stickY = input().gamepadAxisFiltered(SDL_GAMEPAD_AXIS_RIGHTY, lookSlot);
	const bool  padLook = stickX != 0.0f || stickY != 0.0f;
	if (!m_playMouseCaptured && !padLook) return;

	// The focused window is both the one whose relative mode must be re-asserted and
	// the one the cursor is warped back into (see FlyCameraController) — with
	// multi-viewport panels that may be a floating panel's OS window, not the main one.
	SDL_Window* const focusWin = SDL_GetKeyboardFocus();

	// Re-assert the capture BEFORE either controller runs. SDL engages relative
	// mode only while the flagged window holds keyboard focus, and with
	// multi-viewport panels focus can move between OS windows mid-play. The fly
	// camera does this itself (cfg.reassertCapture), but the rig path returns
	// before ever reaching it — leaving it to the controller would mean the
	// cursor reappears in PIE exactly when a scene has a rig.
	// Only while the mouse is actually held, though: a stick-only frame must
	// not hide the cursor the user is still using on editor panels.
	if (m_playMouseCaptured)
	{
		if (focusWin && !SDL_GetWindowRelativeMouseMode(focusWin))
			SDL_SetWindowRelativeMouseMode(focusWin, true);
		if (SDL_CursorVisible())
			SDL_HideCursor();
	}

	// A cutscene holds the camera: neither the rig nor free flight may touch it
	// until it hands the view back (SequenceSystem.h, "Camera and input"). After
	// the capture re-assert above, not before: the mouse stays held through the
	// cutscene, so the player does not have to click back in when it ends.
	if (SequenceSystem::ownsCamera(m_editorWorld->registry())) return;

	// A camera rig wins when the scene has one it can drive — PIE has to show the
	// same camera the shipped game will, or it is not a preview.
	// Ask POSSESSION, not spawn order: characters come out of the game's own
	// Create Object now, so the one a controller is steering is the only one that
	// is "the player" — the same question the shipped game asks.
	Entity possessed = entt::null;
	for (const HorizonCode::InstanceId ctrl : m_playerHost.controllers())
	{
		const HorizonCode::InstanceId pawn = HE::impl::player::possessed(ctrl);
		if (pawn != 0 && (possessed = m_entityHost.entityOf(pawn)) != entt::null) break;
	}
	// Physics only exists while playing, and this whole function is gated on
	// m_isPlaying — so the boom collides in PIE exactly as it will in the game.
	HE::CameraLookInput look;
	look.mouse  = m_playMouseCaptured ? input().mouse() : MouseFrame{};
	look.stickX = stickX;
	look.stickY = stickY;
	look.dt     = dt;
	if (HE::CameraRigController::update(*m_editorWorld, look, possessed,
	                                    m_physicsWorld.get()).driven)
	{
		// Park the cursor, same reason as the fly-camera path (see
		// FlyCameraController): without it the look stalls at the screen edge
		// whenever relative mode is not actually engaged. Mouse-capture frames
		// only — a stick-only frame has a live cursor that must stay put.
		if (focusWin && m_playMouseCaptured)
		{
			int ww = 0, wh = 0;
			SDL_GetWindowSize(focusWin, &ww, &wh);
			SDL_WarpMouseInWindow(focusWin, ww * 0.5f, wh * 0.5f);
		}
		// Keep the self-diagnostic conclusive: a "the camera still doesn't move"
		// report from a rig scene would otherwise come with a silent log.
		static int s_rigDiagFrames = 0;
		if (++s_rigDiagFrames >= 60)
		{
			HE_LOG_INFO(Editor, "PIE camera controller: driving a camera RIG%s",
			            input().mouse().dx != 0.0f || input().mouse().dy != 0.0f
			                ? "" : ", no mouse motion this frame");
			s_rigDiagFrames = 0;
		}
		return;
	}

	// The fly fallback is mouse/keyboard-only and re-asserts the mouse capture
	// (reassertCapture) — on a stick-only frame with a live cursor it would
	// grab the mouse out of the user's hand. It only ever ran on captured
	// frames before the stick path widened the gate above; keep it that way.
	if (!m_playMouseCaptured) return;
	HE::FlyCameraController::Config cfg;
	cfg.reassertCapture  = true;   // focus can move between OS windows mid-play
	cfg.runWithoutCamera = true;   // keep feeding the self-diagnostic below
	const auto frame =
		HE::FlyCameraController::update(m_editorWorld->registry(), input(), dt, focusWin, cfg);

	// ── Self-diagnostic (throttled ~once/sec) ──────────────────────────────────────
	// One PIE test should be conclusive: this reports whether a camera is being driven
	// and whether mouse motion is actually reaching us, so a "still doesn't move" report
	// tells us which cause (no camera / input not arriving / extractor) to chase.
	static int   s_diagFrames = 0;
	static float s_diagMotion = 0.0f;
	s_diagMotion += std::abs(frame.dx) + std::abs(frame.dy);
	if (++s_diagFrames >= 60)
	{
		HE_LOG_INFO(Editor, "%s",
			(std::string("PIE camera controller: ")
			+ (frame.camera == entt::null ? "NO camera to drive" : "driving a scene camera")
			+ ", mouse motion (60 frames) = " + std::to_string(s_diagMotion)
			+ (input().IsKeyDown(SDL_SCANCODE_W) ? " [W held]" : "")
			+ (focusWin && SDL_GetWindowRelativeMouseMode(focusWin) ? "" : " [rel-mode OFF]")
			+ (SDL_CursorVisible() ? " [cursor visible]" : "")).c_str());
		s_diagFrames  = 0;
		s_diagMotion  = 0.0f;
	}
}

void EditorApplication::setPlayMode(bool play)
{
	if (play == m_isPlaying || !m_editorWorld)
		return;

	// An application project has no play mode at all (docs/he-apps-plan.md E2):
	// its interface is already running in the panel, and there is no world to
	// snapshot, wipe and restore. Refused HERE rather than only hidden in the
	// toolbar, because a shortcut, a menu item or a script reaching this would
	// otherwise tear the live preview's widgets down with the world.
	if (m_projectManager.currentProject().appProject)
	{
		HE_LOG_INFO(Editor, "%s", "Application project: no play mode — the live preview "
		                          "is already running (restart it instead)");
		return;
	}

	// Either direction lands unpaused: a pause is play-session state, and a
	// session that started frozen would look exactly like an editor that hung.
	m_isPaused  = false;
	m_stepFrame = false;
	m_hcResume  = HcResume::None;   // a parked Continue is session state too
	// Same reasoning for the input routing: it is session state. A game that
	// stopped while its pause menu was up left the mode on UI-only, and without
	// this the NEXT session would start with gameplay deaf for no visible reason.
	HE::impl::input::setMode(HE::impl::input::Mode::GameAndUI);

	const std::filesystem::path snapshot =
		std::filesystem::temp_directory_path() / "he_play_snapshot.hescene_bin";
	SceneSerializer serializer;

	if (play)
	{
		if (!serializer.save(*m_editorWorld, snapshot, SerializeFormat::Binary))
		{
			HE_LOG_ERROR(Editor, "%s",
				"EditorApplication: play-mode snapshot failed — staying in edit mode");
			return;
		}
		m_isPlaying = true;
		HE::impl::time::reset(); // play-relative clock (elapsed/frameCount start at 0)
		// Open now rather than at the next frame's gate feed, or a rumble from
		// BeginPlay/OnInit, which run before that frame, would be refused.
		HE::impl::input::setRumbleGate(true, false);
		// Capture warnings/errors for the post-PIE report.
		{
			std::lock_guard<std::mutex> lk(m_playLogMutex);
			m_playLog.clear();
		}
		m_playReportOpen = false;
		Logger::setSink(&hePlayLogSink, this);
		// Edits made while playing are not undoable. Clearing here only opens the
		// session with an empty history; what keeps it that way is makeContext
		// withholding the undo system while m_isPlaying (so no panel records) and
		// the m_isPlaying gate on this file's four entity gestures. See the block
		// above `.undoSys` for what a restore would do to a running scene.
		m_undo.clearHistory();

		// fs/save sandbox: the project's Saved/ dir. Set HERE — before OnInit and
		// the script starts below — because Lua/Python dispatch straight into the
		// HE::impl registry without the HC callApi lambda that also assigns it; in
		// a pure Lua/Python project this is the only place the root gets a value.
		{
			const std::string& projPath = m_projectManager.currentProject().path;
			if (!projPath.empty())
				HE::impl::fs::setSandboxRoot(
					(std::filesystem::path(projPath).parent_path() / "Saved").string());
		}
		// The player's settings from that sandbox's prefs, as the packaged game
		// reads them at start — so a session begins from what was SAVED, not from
		// the last session's unsaved slider moves. Applied below with the buses.
		HE::impl::settings::load();
		// Savegames: PIE mirrors the packaged game — the project's default
		// template resolves save.create(), and the play-mode gate opens for the
		// entity save-state API. Mirrored teardown below.
		HE::impl::save::setDefaultTemplate(m_projectManager.currentProject().defaultSaveTemplate);
		HE::impl::save::setPlayMode(true);

		// GameInstance OnInit fires first — before scripts, the level and any
		// widgets — mirroring the packaged game's "before anything loads".
		m_gameInstance.fireInit();

		// PIE needs a camera to *drive* and to render through. Edit-mode scenes are
		// navigated with the editor camera, so many have no CameraComponent at all — the
		// packaged game handles that by adding a default one (GameApplication::OnInit), and
		// PIE must mirror it or the view sits on a fixed fallback and mouse-look/WASD appear
		// to do nothing. Added *after* the snapshot save above, so leaving play mode (clear +
		// restore from snapshot) drops it again. Seeded at the editor camera's current pose so
		// PIE opens on the view you were looking at. Mapping editor yaw/pitch → TransformComponent
		// euler: editor forward = (cp·sy, sp, -cp·cy); TransformComponent forward = quat(radians(rot))·(0,0,-1),
		// which yields rot.x = +pitch, rot.y = -yaw.
		// Initialise physics from the current world state
		m_physicsWorld = std::make_unique<PhysicsWorld>();
		// BEFORE initialize(), not after: initialize() is the call that builds the
		// opening scene's colliders, and a Mesh or Convex Hull collider with no
		// ContentManager to ask has no triangles to be built from — it logs and
		// falls back to a box. Handed over afterwards, every such collider in the
		// starting scene would silently be a crate.
		m_physicsWorld->setContentManager(&contentManager());
		// BEFORE initialize() as well: initialize() is what puts every body into
		// its channel, and a matrix handed over afterwards would leave the
		// opening scene simulating on the default one until something rebuilt.
		m_physicsWorld->setCollisionLayers(m_projectManager.currentProject().collisionLayers);
		// The project's gravity (Config/ProjectSettings.json), before initialize()
		// as well: setGravity wakes every body, and there is none to wake yet.
		// Same order as GameApplication::startPhysics, because a preview that
		// falls differently from the build is not a preview.
		m_physicsWorld->setGravity(m_projectManager.currentProject().settings.physics.gravity);
		// The project's thread count too (0 = automatic), for the same reason as
		// the game: the preview should run the step the build will run.
		m_physicsWorld->setThreadCount(m_projectManager.currentProject().settings.physics.threads);
		{
			const auto& physics = m_projectManager.currentProject().settings.physics;
			m_physicsWorld->setBudget({ physics.budgetMs, static_cast<uint32_t>(physics.eventsPerPoll) });
		}
		// A scene split into streaming cells streams them around the play camera, as
		// the game does (HE::CellRuntime, the editor as its host). Begun here, before
		// initialize(), together with the hold that keeps a body from falling through
		// a floor whose cell is not built yet — the game's order in startPhysics.
		if (!m_playCells) m_playCells = std::make_unique<PlayCellStreaming>(contentManager());
		m_playCells->setApiCtx([this](HE::impl::Ctx& c)
		{
			c = apiCtx(m_editorWorld.get(), m_physicsWorld.get(), &contentManager());
		});
		// A cell's scripts start when it is built and stop before it goes, as in the
		// game (HE::startCellScripts / stopCellScripts). Asked per cell: the script
		// context below is made after this, and reset after the cells went at Stop.
		m_playCells->setScripts([this]
		{
			HE::CellScriptHosts h;
			h.entities      = &m_entityHost;
			h.text          = m_scriptContext.get();
			h.textInstances = &m_scriptInstances;
			h.runtime       = &m_gameInstance.runtime();
			h.content       = &contentManager();
			return h;
		});
		// Play as Host: the cells stand under every player's character, as on the
		// game's host. The session lives as long as the editor.
		m_playCells->setSession(&m_netSession);
		m_playCells->begin([this] { return m_physicsWorld.get(); });
		// The script API's streaming group (cellAt, isSettled, pin) asks this runtime
		// while the session plays; taken away again at Stop. Before any script runs.
		HE::impl::streaming::install(&m_playCells->runtime());
		m_physicsWorld->setRegionHold([this](const glm::vec3& p)
		{
			return m_editorWorld && HE::cellHolds(m_playCells->runtime().streamer(), *m_editorWorld, p);
		}, [this]
		{
			return m_playCells->runtime().active();
		});
		m_physicsWorld->initialize(*m_editorWorld);
		// Every runtime spawn goes through the entity host, and the host is what
		// gives the new subtree a body — before Construct and BeginPlay, which is
		// earlier than any caller of Create Object could manage. It therefore has
		// to be told which world to build in, here, before begin() below starts
		// running graphs that spawn. Dropped again at play stop, next to the
		// reset that frees the world it points at. Same wiring as the packaged
		// game (GameApplication::startPhysics), because a preview that spawns
		// differently from the build is not a preview.
		m_entityHost.setPhysicsWorld(m_physicsWorld.get());
		m_physicsAccum = 0.0f;
		m_fixedTickAccum = 0.0f;

		// Start audio for sources marked playOnStart — after the project's
		// buses are in place (a script may have made more since the project
		// loaded; those are left alone, see applyBusConfig), the same order
		// GameApplication keeps.
		m_audioEngine.applyBusConfig(m_projectManager.currentProject().audioBuses);
		AudioSystem::playOnStart(*m_editorWorld, m_audioEngine, &contentManager());

		// The player's settings for this session, over the editor's own. The
		// deadzone and the volumes are live, as in the packaged game, and are put
		// back when play stops. VSync and fullscreen are recorded and saved but
		// NOT applied: the window is the editor's, and a settings menu tried in
		// the preview must not take the editor fullscreen.
		{
			HE::impl::settings::Host host;
			host.stickDeadzone = playStickDeadzone();
			input().stickDeadzone   = playStickDeadzone();
			input().triggerDeadzone = playTriggerDeadzone();
			host.vsync         = true;
			host.applyStickDeadzone = [this](float dz) { input().stickDeadzone = dz; };
			// The display's modes are answered (a menu lists them and can pick one),
			// the choice is recorded only: no applyDisplay.
			host.displayModes = [this]
			{
				std::vector<HE::impl::settings::DisplayMode> out;
				if (window())
					for (const HE::Window::DisplayModeInfo& m : window()->GetFullscreenModes())
						out.push_back({ m.width, m.height, m.refreshRate });
				return out;
			};
			host.windowResolution = [this]
			{
				HE::impl::settings::DisplayMode m;
				if (SDL_Window* w = window() ? window()->GetNativeWindow() : nullptr)
				{
					SDL_GetWindowSizeInPixels(w, &m.width, &m.height);
					if (const SDL_DisplayMode* d = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(w))) m.refreshRate = d->refresh_rate;
				}
				return m;
			};
			// The player's gain, over the mixer's fader; resetPlayerGains at Play stop.
			host.applyVolume = [this](const std::string& bus, std::optional<float> volume)
			{
				if (!m_audioEngine.isInitialized()) return;
				const float gain = volume.value_or(1.0f);
				if (bus == HE::impl::settings::kMaster) { m_audioEngine.setMasterPlayerGain(gain); return; }
				m_audioEngine.setBusPlayerGain(bus, gain);
			};
			host.buses = [this]
			{
				std::vector<std::string> out;
				for (const HE::AudioBusDef& d : m_projectManager.currentProject().audioBuses.buses) out.push_back(d.name);
				return out;
			};
			// Graphics quality: the base is the project's own values once it has
			// them (graphics.enabled), the editor's live Preferences otherwise —
			// same base dumpFrameHeadless and the Quality page
			// (ProjectSettingsPanel::drawQualityPage) read, via EditorGraphics::
			// capture, so a preset set from Play starts from the viewport's
			// current look rather than from struct defaults. The player's choice
			// lands in the play-local copy (see m_playGraphics), never in the
			// project or the editor's Preferences, and the viewport follows it
			// until play stops.
			m_playQualityActive = false;
			syncGraphicsSource();   // m_editorConfig holds the editor's own values now
			if (m_projectLoaded)
			{
				host.baseGraphics = m_projectManager.currentProject().settings.graphics;
				host.baseShadows  = m_projectManager.currentProject().settings.shadows;
			}
			if (!host.baseGraphics.enabled) EditorGraphics::capture(m_editorConfig, host.baseGraphics);
			host.applyQuality = [this](const HE::ProjectGraphics& g, const HE::ProjectShadowSettings& s)
			{
				m_playGraphics      = g;
				m_playShadows       = s;
				m_playQualityActive = true;
			};
			// Upscaler and frame generation: answered from the editor's renderer, so a
			// settings menu lists what the machine runs; the choice is recorded, not
			// applied (the viewport's AA stays the Preferences one, like VSync).
			host.upscaler    = HE::impl::settings::upscalerNameOf(m_editorConfig.AntiAliasing);
			host.renderScale = m_editorConfig.RenderScale;
			host.frameGeneration = m_editorConfig.FrameGeneration;
			host.frameGenerationDynamic = m_editorConfig.FrameGenerationDynamic;
			host.graphicsSupport = [this]
			{
				HE::impl::settings::GraphicsSupport g;
				IRenderer* const r = renderer();
				if (!r) return g;
				const IRenderer::Capabilities c = r->GetCapabilities();
				g.fsr = c.supportsFSR; g.dlss = c.supportsDLSS; g.xess = c.supportsXeSS; g.metalFX = c.supportsMetalFX;
				g.renderScale        = c.supportsRenderScale;
				g.maxFrameGeneration = c.maxFrameGeneration;
				g.maxFrameGenerationDLSS = c.maxFrameGenerationDLSS;
				g.maxFrameGenerationXeSS = c.maxFrameGenerationXeSS;
				g.dynamicFrameGenerationDLSS = c.dynamicFrameGenerationDLSS;
				g.reflex = c.supportsReflex;
				g.antiLag = c.supportsAntiLag;
				return g;
			};
			HE::impl::settings::install(std::move(host));
		}

		// Initialise script context and start all enabled scripts
		m_scriptContext = std::make_unique<ScriptContext>(*m_editorWorld);
		m_scriptContext->setPhysicsWorld(m_physicsWorld.get());
		m_scriptContext->setContentManager(&contentManager()); // Rendering.Material.setParam
		// Engine.Platform.App.quit from Lua/Python, and the same answer the HorizonCode
		// services give in OnInit: in the editor "quit" ends the PREVIEW, not the
		// tool. Parked rather than acted on — the call arrives from inside a
		// running script and setPlayMode tears that script's context down.
		// Bound BEFORE the scripts start: an onStart may already call it.
		m_scriptContext->setQuitHandler([this]{ m_playStopRequested = true; });
		// What a text script cannot reach on its own, the same set the packaged
		// game binds in GameApplication::startScripts. Without it a Lua or Python
		// call lands in HE::impl with audio, runtime and entity host null, which
		// is not an error there but a neutral no-op — audio.* would be silent and
		// entity.spawnClass dead in exactly the two languages it exists for.
		// The entity host is handed over BEFORE begin() below, which is safe: it
		// is a member of this object, and it is the host itself that knows
		// whether a session is running.
		{
			ScriptContext::HostServices hs;
			hs.audio         = &m_audioEngine;
			hs.entities      = &m_entityHost;
			hs.runtime       = &m_gameInstance.runtime();
			hs.createObject  = g_host.createObject;  // the same lambdas HorizonCode uses
			hs.destroyObject = g_host.destroyObject;
			hs.antiCheat     = &m_antiCheat;
			hs.net           = &m_netSession;
			hs.bindCtx       = bindHostCtx;     // the window size and a redraw, as graphs get
			m_scriptContext->setHostServices(std::move(hs));
		}

		// Player controller classes + input events, mirroring the packaged game:
		// spawn after the level is up (Construct + BeginPlay), pump Tick/Input.*
		// per frame while playing.
		// The entity host FIRST: a controller's BeginPlay is where the game spawns
		// its character with Create Object, and the entity host is what gives that
		// spawn an entity to be — and now a BODY on it, built inside
		// EntityHost::spawn before Construct and BeginPlay run, so a character
		// created in BeginPlay stands on the floor instead of falling through it.
		// AFTER the physics world above, whose pointer that build needs.
		m_entityHost.begin(m_gameInstance.runtime(), *m_editorWorld, contentManager());
		// Handed the entity host so it can find the characters the LEVEL already
		// placed; it never spawns through it.
		m_playerHost.setLocalPlayerCount(m_projectManager.currentProject().settings.game.localPlayers);
		m_playerHost.begin(m_gameInstance.runtime(), contentManager(), &m_entityHost);
		// The Lua/Python instances hear the same action events — the packaged
		// game binds them at the same point. The map fills below
		// (startWorldScripts) and is read per tick.
		m_playerHost.setTextScripts(m_scriptContext.get(), &m_scriptInstances);
		// Last: a player character spawned just above may be the very entity
		// whose state machine needs a sync graph.
		m_animatorHost.begin(m_gameInstance.runtime(), *m_editorWorld, contentManager());

		// Native C++ game logic, before the scripts and before the level's
		// OnLevelLoaded — the order the packaged game has (GameApplication:
		// logic, then startScripts, then fireLevelLoaded). Loaded HERE and not
		// at project open, because the base loop ticks whatever the loader holds
		// as soon as a world exists: a module loaded outside play mode would
		// have fired its onStart on the scene somebody is building.
		startGameLogic();

		// Lua/Python entity scripts start AFTER the hosts, the same order the
		// packaged game has (GameApplication: hosts, then startScripts). PIE used
		// to start them first, so an onBeginPlay asking for its Player controller
		// got an answer in the shipped game and nothing here — the same
		// divergence as the level script below, one layer up.
		m_scriptContext->startWorldScripts(contentManager(), m_scriptInstances);

		// The level script's "OnLevelLoaded" fires LAST, after the hosts — which
		// is the order the packaged game has always had (GameApplication brings
		// the hosts up, then startScripts, then fireLevelLoaded). PIE used to
		// fire it BEFORE them, and that one line of difference meant a level
		// script calling Get Player found the controller in the
		// shipped game and nothing in the editor: the possession table is filled
		// by PlayerHost::begin. A divergence like that costs an evening, because
		// the thing that works is the one you cannot step through.
		// Leaving play mode routes through clear(), which fires the matching
		// "OnLevelUnloaded".
		//
		// Keyed by the scene FIRST, the way the packaged game keys it (its
		// loadSceneInto: levelScriptKeyForUuid of the project-relative path).
		// The key is the address the level script's instance runs under — the
		// one HcExecTrace files hits and breakpoints against, and the one the
		// Watch window shows — and the editor never set it: setLevelScriptKey
		// was the packaged game's business, for the compiled lookup, so in PIE
		// the level script ran under "" and a breakpoint on it, red disc and
		// all, never matched. An unsaved scene has no path and gets the world's
		// own fallback (HorizonWorld::kUnkeyedLevelScript).
		m_editorWorld->setLevelScriptKey(levelScriptKeyForCurrentScene());
		m_editorWorld->fireLevelLoaded();

		// The fallback camera goes up AFTER the player spawns, mirroring the
		// packaged game: a PlayerCharacter class brings its own camera, and that
		// camera does not exist until the class is instantiated. Checking earlier
		// would find an empty scene, add a fallback flagged isMain, and — being
		// the older entity — that fallback is the one the extractor picks.
		{
			auto& reg = m_editorWorld->registry();
			bool hasCamera = false;
			for (auto e : reg.view<CameraComponent>()) { (void)e; hasCamera = true; break; }
			if (!hasCamera)
			{
				// Seeded at the editor camera's current pose so PIE opens on the view
				// you were looking at. Mapping editor yaw/pitch → TransformComponent
				// euler: editor forward = (cp·sy, sp, -cp·cy); TransformComponent
				// forward = quat(radians(rot))·(0,0,-1) → rot.x = +pitch, rot.y = -yaw.
				// Added after the play snapshot, so leaving play mode drops it again.
				auto camE = m_editorWorld->createEntity("PlayCamera");
				TransformComponent tc;
				tc.position   =  m_editorCamera.position();
				tc.rotation.x =  glm::degrees(m_editorCamera.pitch());
				tc.rotation.y = -glm::degrees(m_editorCamera.yaw());
				reg.emplace<TransformComponent>(camE, tc);
				CameraComponent cc; cc.isMain = true;
				reg.emplace<CameraComponent>(camE, cc);
				HE_LOG_INFO(Editor, "%s",
					"EditorApplication: PIE added a default main camera at the editor view (scene had none)");
			}
		}

		// Engine.UI.Cursor.setVisible: scripts release/re-grab the PIE
		// mouse capture (visible cursor = UI interaction mode).
		ScriptApi::setCursorHook([this](bool show){ setPlayMouseCaptured(!show); });

		// Capture the mouse so PIE plays like the packaged game (Esc toggles it).
		// Not in an application project: there is nothing to look around in, and
		// swallowing the cursor is the opposite of what an app wants — its whole
		// interface is things you point at.
		if (!m_projectManager.currentProject().appProject)
			setPlayMouseCaptured(true);

		// LAST, for the reason the packaged game opens its session last: the
		// registry walk registers the scene's replicated entities, and until
		// here the play world's classes were not running. Nothing happens
		// unless the toolbar asked for it (plan §5.6 variant 1).
		startPlayNetSession();

		HE_LOG_INFO(Editor, "%s", "EditorApplication: entering play mode");
	}
	else
	{
		// Pads quiet FIRST, and the gate shut: every script teardown below
		// (onStop, Destruct, OnShutdown) still runs, and none of them may start
		// a buzz that nothing is left to stop — a `duration <= 0` rumble would
		// otherwise run until the next Play.
		HE::impl::input::setRumbleGate(false, false);
		// The player's settings end with the session: hooks down (they capture
		// `this`), and the editor's own deadzone and the project's mixer back.
		// The values stay in memory, unused, until the next Play reloads them.
		// Their camera half needs no undo: nothing drives a rig outside play.
		if (HE::impl::settings::installed())
		{
			HE::impl::settings::uninstall();
			m_playQualityActive = false;   // the viewport goes back to the project's graphics
			input().stickDeadzone   = m_editorConfig.GamepadStickDeadzone;
			input().triggerDeadzone = m_editorConfig.GamepadTriggerDeadzone;
			if (m_audioEngine.isInitialized())
			{
				m_audioEngine.resetPlayerGains();
				m_audioEngine.resetRuntimeGains();
				m_audioEngine.applyBusConfig(m_projectManager.currentProject().audioBuses);
			}
		}
		// The session goes with the play session it belongs to. Before the
		// hosts come down: leave() says goodbye on the wire, and a peer learns
		// the seat is free now rather than waiting out a transport timeout.
		m_netSession.leave();
		// Whatever it queued on the way out (SessionEnded) still reaches the
		// scripts, while their runtime is intact.
		dispatchNetEvents();
		m_netSession.setWorld(nullptr);
		// The game library stays loaded: instances of its classes (the Game
		// Instance among them) may outlive the session, and their code is in it.
		// Build and Reload swaps it during a session.

		// Runs stopped at a breakpoint die with the session: the GameInstance's
		// runtime outlives it, and a stopped run of the GameInstance would
		// otherwise wake up in the NEXT session, on Continue, in a world it
		// never saw. The marker and the halos go with them.
		m_gameInstance.runtime().debugAbort();
		HcExecTrace::clearPaused();
		HcExecTrace::clearHits();
		// Player instances go down first (their Destruct may still reference the
		// GameInstance), then the GameInstance fires OnShutdown while the app
		// runtime is still intact (it lives outside the world, so clear() below
		// doesn't touch it).
		m_animatorHost.end();
		m_entityHost.end();
		m_playerHost.end();
		m_gameInstance.fireShutdown();

		setPlayMouseCaptured(false); // release the mouse when leaving play mode
		// The streamed cells go first, while the physics world their bodies are in
		// still stands; the snapshot below brings back the base the split left.
		if (m_playCells) m_playCells->end(*m_editorWorld);
		// Segments are keyed by entt::entity of the outgoing world; clear() recycles
		// those ids, so a stale segment would alias an unrelated entity in the restored
		// snapshot (same reason GameApplication::loadScene detaches before its clear()).
		if (m_rvtLandscape) m_rvtLandscape->detach();
		m_editorWorld->clear();
		if (!serializer.load(*m_editorWorld, snapshot, SerializeFormat::Binary))
		{
			HE_LOG_ERROR(Editor, "%s",
				"EditorApplication: play-mode restore failed — world may be empty");
			// The edit scene is what the user is about to keep working in; an empty
			// viewport with no word about it reads as "Play deleted my scene".
			HE::Ed::NoteSpec note;
			note.level  = HE::Ed::NoteLevel::Critical;
			note.title  = "The scene could not be restored after Play";
			note.text   = "The editor could not bring back the scene it had before Play, so "
			              "the viewport may be empty or incomplete.";
			note.detail = "Do not save over the scene file. Use Undo, or reopen the scene from "
			              "disk to get back to your last saved version.";
			m_notifications.post(std::move(note));
		}
		m_selection.clear();
		m_editorWorld->markHierarchyDirty();
		m_isPlaying = false;
		m_undo.clearHistory();
		// Stop capturing; anything collected pops the post-PIE report window.
		Logger::setSink(nullptr, nullptr);
		{
			std::lock_guard<std::mutex> lk(m_playLogMutex);
			m_playReportOpen = !m_playLog.empty();
		}
		// PIE-loaded zones die with the snapshot restore below — drop the table
		// so stale zone ids don't survive into the next play session.
		HE::impl::scene::clearZones();
		// The active save dies with the session too (the old KV store leaked
		// across PIE runs and even project switches); the play-mode gate closes.
		HE::impl::save::close();
		HE::impl::save::setPlayMode(false);
		// …and the three other process-wide tables a play session can fill. They
		// are statics in EngineApi, so without this every PIE run leaks: the
		// timers of the last one keep counting, its file watches keep stat-ing,
		// and after sixteen runs that opened a database `Storage.Database.open`
		// simply refuses until the editor is restarted. The packaged host does the
		// same three at shutdown — a play session IS that host's whole life, and
		// so is the preferences' last write, the quit of a game.
		HE::impl::timer::cancelAll();
		HE::impl::fs::clearWatches();
		HE::impl::db::closeAll();
		HE::impl::prefs::flush();
		// The streaming group's runtime belongs to the session too; its pins went with
		// the cells (PlayCellStreaming::end → CellRuntime::clear).
		HE::impl::streaming::install(nullptr);

		// The entity host borrows the physics world and end() deliberately does
		// not clear that pointer (the apps set it before begin()), so it is
		// dropped here — before the world it names is destroyed. A host left
		// pointing at a freed PhysicsWorld would spawn into it on the next play
		// session's first frame.
		m_entityHost.setPhysicsWorld(nullptr);

		// Tear down physics. Nothing has to be removed one by one first, and that
		// is worth stating now that bodies are created DURING play: destroying the
		// PhysicsWorld destroys every Jolt body with it, spawned ones included,
		// and the entities they belonged to are already gone — clear() above wiped
		// the play world and the snapshot restored the scene as it was authored.
		// So a play session leaves neither a body without an entity nor an entity
		// with a body it should not have.
		m_landscape.setPhysics(nullptr);   // its ground lives in that world: give it back first
		m_landscapePhysics = nullptr;
		m_physicsWorld.reset();
		m_physicsAccum = 0.0f;
		m_fixedTickAccum = 0.0f;

		// Tear down scripts. The host services are withdrawn FIRST, and while the
		// context that published them is still alive — the setter is a member,
		// and the copy ScriptContext publishes for the CPython plugin is
		// process-wide and outlives every play session. This is the sharp edge of
		// PIE: the editor keeps running after the preview ends, so a service left
		// standing here would still answer. entity.spawnClass would then create
		// objects in EDIT mode — the entity host is no longer running, so the
		// spawn falls through to the bodiless branch and leaks an instance into
		// the runtime with nothing to tick it. Withdrawn, the same call returns 0,
		// which is the honest answer: there is no session to spawn into.
		//
		// g_host stays as it is: its pointers are members of this object, its
		// lambdas resolve the world and the physics world at CALL time, and the
		// HorizonCode services (Runtime::Services) hold their own copies anyway —
		// clearing it here would break Create Object for the next play session.
		if (m_scriptContext) m_scriptContext->setHostServices({});
		m_scriptContext.reset();
		m_scriptInstances.clear();
		m_uiInputState = {};
		ScriptApi::setCursorHook(nullptr);
		if (m_widgetTextInputActive)
		{
			if (SDL_Window* w = window() ? window()->GetNativeWindow() : nullptr)
				SDL_StopTextInput(w);
			m_widgetTextInputActive = false;
		}

		// Stop all audio when exiting play mode — the weather's state first, so the
		// beds start from silence again instead of reusing handles stopAll kills.
		WeatherAudio::stop(m_weatherAudio, m_audioEngine);
		m_audioEngine.stopAll();

		HE_LOG_INFO(Editor, "%s", "EditorApplication: returned to edit mode");
	}
}

// ─── Game Instance (app-wide HorizonCode script) ────────────────────────────────
void EditorApplication::restartAppPreview(bool keepState)
{
	if (!m_editorWorld || !m_projectManager.currentProject().appProject) return;

	// What the preview is HOLDING, taken before anything is torn down: the text
	// somebody typed, where they had scrolled, which field had the caret. A
	// rebuild after every save is right; losing a half-filled form to a one-word
	// label fix is not (docs/he-apps-plan.md E4, Stufe 3).
	WidgetManager::StateSnapshot snapshot;
	if (keepState) snapshot = m_editorWorld->widgets().captureState();

	stopAppPreview();

	// Re-register the graph rather than assuming the host still holds the right
	// one: the edit that triggered this restart may BE a GameInstance edit, and
	// setGraph is also what resets its variables to their authored defaults.
	m_gameInstance.setGraph(HorizonCode::toJson(m_gameInstanceGraph));
	// Silent: OnRender holds script playback for the whole preview.
	m_gameInstance.fireInit();

	// …and back on, AFTER OnInit has built the new widgets. Anything the edit
	// removed or restructured finds no home and keeps the authored value.
	const int landed = keepState ? m_editorWorld->widgets().restoreState(snapshot) : 0;
	HE_LOG_INFO(Editor, "Application project: live preview restarted — %zu widget(s)%s",
	            m_editorWorld->widgets().count(),
	            keepState ? (landed > 0 ? ", state kept" : ", nothing to keep") : "");
	// Said out loud rather than left in a log line nobody reads: a rebuild that
	// found the widgets rearranged has thrown away what was in them, and "my form
	// emptied itself" is exactly the kind of thing somebody spends an hour on.
	// Only when there WAS something to lose.
	if (keepState && landed == 0 && !snapshot.elements.empty())
		HE::Ed::notify(HE::Ed::NoteLevel::Important,
		               "Live preview: none of what it was holding fitted the new layout",
		               "Text, scroll positions and selections are back to what the assets "
		               "were authored with. Elements that were deleted or retyped cannot "
		               "be matched up again.");
}

void EditorApplication::stopAppPreview()
{
	// A run stopped at a breakpoint belongs to the preview that is going down.
	m_gameInstance.runtime().debugAbort();
	HcExecTrace::clearPaused();
	// Down in the reverse order it came up. fireShutdown before the widgets go,
	// so a graph's OnShutdown still finds the things it is about to let go of.
	m_gameInstance.fireShutdown();
	if (m_editorWorld) m_editorWorld->widgets().clear();
	// The timers the old OnInit started die with it: now that the preview
	// dispatches them (TimerSystem in the frame), a timer.every left standing
	// would fire into the restarted graph as a handle it never issued.
	HE::impl::timer::cancelAll();
	// So do its sounds. A looping Play Sound in OnInit otherwise kept playing
	// through every rebuild (one more copy each time) and through Close Project
	// into the Hub. All of them, as leaving play mode does: the engine does not
	// know which voice a graph started.
	WeatherAudio::stop(m_weatherAudio, m_audioEngine);
	m_audioEngine.stopAll();
}

void EditorApplication::saveProjectCameraView()
{
	if (m_cameraViewProject.empty() || !m_editorCamera.initialised()) return;
	namespace fs = std::filesystem;
	fs::path dir = fs::path(m_cameraViewProject);
	if (fs::is_regular_file(dir)) dir = dir.parent_path();
	dir /= "Saved";
	std::error_code ec;
	fs::create_directories(dir, ec);
	const glm::vec3 p = m_editorCamera.position();
	const nlohmann::json j = {
		{ "position", { p.x, p.y, p.z } },
		{ "yaw",      m_editorCamera.yaw() },
		{ "pitch",    m_editorCamera.pitch() },
		{ "pivot",    m_editorCamera.pivotDistance() },
		{ "ortho",    m_editorCamera.orthographic() },
	};
	std::ofstream out(dir / "EditorView.json", std::ios::trunc);
	if (out) out << j.dump(2);
}

void EditorApplication::loadProjectCameraView(const std::string& projectPath)
{
	namespace fs = std::filesystem;
	fs::path dir = fs::path(projectPath);
	if (fs::is_regular_file(dir)) dir = dir.parent_path();
	bool restored = false;
	if (std::ifstream in(dir / "Saved" / "EditorView.json"); in)
	{
		const nlohmann::json j = nlohmann::json::parse(in, nullptr, false);
		const auto pos = j.is_object() ? j.find("position") : j.end();
		if (pos != j.end() && pos->is_array() && pos->size() == 3 &&
		    (*pos)[0].is_number() && (*pos)[1].is_number() && (*pos)[2].is_number())
		try
		{
			m_editorCamera.restoreView(glm::vec3((*pos)[0].get<float>(), (*pos)[1].get<float>(),
			                                     (*pos)[2].get<float>()),
			                           j.value("yaw", 0.0f), j.value("pitch", 0.0f),
			                           j.value("pivot", 8.7f));
			m_editorCamera.setOrthographic(j.value("ortho", false));
			restored = true;
		}
		catch (const nlohmann::json::exception&) {}   // a hand-edited file: the default view
	}
	// No view of its own: the first-run view. (Not the config.json one, even for
	// the project it was left in: after a big world that is kilometres from a new
	// project's origin, which is the case this exists for.)
	if (!restored)
	{
		m_editorCamera.resetToDefault();
		m_editorCamera.setOrthographic(false);
		// A landscape in the scene: framed whole (the largest one), since the
		// origin view stands inside any landscape with hills.
		const TerrainComponent* best = nullptr;
		glm::vec3 at(0.0f);
		for (auto [e, tc] : m_editorWorld->registry().view<TerrainComponent>().each())
			if (!best || tc.sizeX * tc.sizeZ > best->sizeX * best->sizeZ)
			{
				best = &tc;
				const auto* xf = m_editorWorld->registry().try_get<TransformComponent>(e);
				at = xf ? xf->position : glm::vec3(0.0f);
			}
		if (best)
			m_editorCamera.frameArea(at + glm::vec3(0.0f, best->heightScale * 0.25f, 0.0f),
			                         best->sizeX * 0.5f, best->sizeZ * 0.5f);
	}
	m_cameraViewProject = projectPath;
}

void EditorApplication::endProjectRuntime()
{
	// The view goes with the project it was used in. Idempotent like the rest:
	// m_cameraViewProject still names the OLD project when the onProjectLoaded
	// callback calls this again.
	saveProjectCameraView();
	// Play first: it owns a game's GameInstance run (and the graph reset below
	// must not pull that graph out from under its OnShutdown). Idempotent, so the
	// onProjectLoaded callback can call this again for the paths that switch
	// without endProjectSession (File ▸ New Project, the tutorial).
	if (m_isPlaying) setPlayMode(false);
	// Only a preview that was started is stopped: a game project's GameInstance
	// has had no OnInit outside play, and an OnShutdown without one is a lie to
	// the graph. Before the world is cleared, which takes the widgets with it.
	if (!m_appUiStartedFor.empty()) stopAppPreview();
	// Cleared, so opening the SAME application project again starts its preview
	// again; it stayed keyed to that path and the reopened app showed nothing.
	m_appUiStartedFor.clear();
	m_appPreviewRestartPending = false;
	HE::impl::timer::cancelAll();
	// Edit-mode sounds (the weather beds, an audition) are the project's too.
	WeatherAudio::stop(m_weatherAudio, m_audioEngine);
	m_audioEngine.stopAll();
	// The old graph is no longer registered as "the" GameInstance; the next
	// project's onProjectLoaded registers its own.
	m_gameInstanceGraph = HorizonCode::Graph{};
	m_gameInstance.setGraph(HorizonCode::toJson(m_gameInstanceGraph));
	// The source-control worker kept polling (and fetching) the closed project's
	// repository behind the Hub: only a switch reached GitController::openProject,
	// which closes the old one first. Close Project never closed it.
	m_git.closeProject();
}

std::string EditorApplication::gameInstancePath()
{
	std::filesystem::path p = m_projectManager.currentProject().path;
	if (p.empty()) return {};
	if (std::filesystem::is_regular_file(p)) p = p.parent_path();
	return (p / "GameInstance.hcode").string();
}

void EditorApplication::syncGraphicsSource()
{
	const HE::ProjectGraphics* project =
		m_playQualityActive ? &m_playGraphics
		: m_projectLoaded   ? &m_projectManager.currentProject().settings.graphics : nullptr;
	// One set of graphics rows (Preferences ▸ Graphics): when the project sets its
	// own, the viewport shows them — what you see is what ships.
	const bool follow = project && project->enabled;
	if (follow)
	{
		if (!m_graphicsFromProject)
		{
			// First frame on the project's values: set the user's aside.
			EditorGraphics::copyFields(m_editorConfig, m_userGraphics);
			m_graphicsFromProject = true;
		}
		EditorGraphics::apply(*project, m_editorConfig);
	}
	else if (m_graphicsFromProject)
	{
		EditorGraphics::copyFields(m_userGraphics, m_editorConfig);
		m_graphicsFromProject = false;
	}
	m_editorConfig.GraphicsFromProject = follow;
}

float EditorApplication::playStickDeadzone()
{
	const HE::ProjectInputSettings& in = m_projectManager.currentProject().settings.input;
	return m_projectLoaded && in.enabled ? in.stickDeadzone : m_editorConfig.GamepadStickDeadzone;
}

float EditorApplication::playTriggerDeadzone()
{
	const HE::ProjectInputSettings& in = m_projectManager.currentProject().settings.input;
	return m_projectLoaded && in.enabled ? in.triggerDeadzone : m_editorConfig.GamepadTriggerDeadzone;
}

IRenderer::ShadowSettings EditorApplication::projectShadowSettings()
{
	IRenderer::ShadowSettings out;
	if (m_projectLoaded || m_playQualityActive)
	{
		const HE::ProjectShadowSettings& s = m_playQualityActive
			? m_playShadows : m_projectManager.currentProject().settings.shadows;
		out.distance     = s.distance;
		out.cascadeCount = s.cascadeCount;
		out.resolution   = s.resolution;
		out.splitLambda  = s.splitLambda;
		out.slopeBias    = s.slopeBias;
		out.minBias      = s.minBias;
	}
	// HE_DUMP_SHADOW: the A/B knob for he_shot.py — "distance,cascades,
	// resolution,lambda,slopeBias,minBias" (trailing fields optional), so a
	// capture can prove the values reach the renderer without touching the
	// project's file. Static: this runs every frame.
	static const char* s_ov = std::getenv("HE_DUMP_SHADOW");
	if (s_ov && *s_ov)
	{
		float v[6] = { out.distance, static_cast<float>(out.cascadeCount),
		               static_cast<float>(out.resolution), out.splitLambda,
		               out.slopeBias, out.minBias };
		const char* p = s_ov;
		for (int i = 0; i < 6 && *p; ++i)
		{
			char* end = nullptr;
			const float f = std::strtof(p, &end);
			if (end == p) break;
			v[i] = f;
			p = end;
			if (*p == ',') ++p;
		}
		out.distance     = v[0];
		out.cascadeCount = static_cast<int>(v[1]);
		out.resolution   = static_cast<int>(v[2]);
		out.splitLambda  = v[3];
		out.slopeBias    = v[4];
		out.minBias      = v[5];
	}
	return out;
}

void EditorApplication::loadGameInstanceGraph()
{
	m_gameInstanceGraph = HorizonCode::Graph{};
	const std::string path = gameInstancePath();
	if (!path.empty())
	{
		std::ifstream f(path);
		if (f)
		{
			const std::string content((std::istreambuf_iterator<char>(f)),
			                          std::istreambuf_iterator<char>());
			HorizonCode::fromJson(content, m_gameInstanceGraph); // broken/absent → empty
		}
	}
	// Register with the app runtime so Get Game Instance resolves and it can run
	// (empty graph → an empty but referenceable GameInstance).
	m_gameInstance.setGraph(HorizonCode::toJson(m_gameInstanceGraph));
}

void EditorApplication::saveGameInstanceGraph()
{
	const std::string path = gameInstancePath();
	if (path.empty()) return;
	std::ofstream f(path, std::ios::trunc);
	if (f) f << HorizonCode::toJson(m_gameInstanceGraph);
}

// ─── Per-project open-tab persistence ───────────────────────────────────────────
void EditorApplication::saveOpenTabs()
{
	if (!m_projectLoaded) return;
	// A cheap signature (paths + active index) so we only write on real changes.
	std::string sig;
	for (const auto& t : m_tabs) sig += t.assetPath + "|";
	sig += std::to_string(m_activeTab);
	if (sig == m_lastTabSig) return;
	m_lastTabSig = sig;

	nlohmann::json arr = nlohmann::json::array();
	for (const auto& t : m_tabs)
		if (!t.assetPath.empty()) // skip the built-in Viewport tab
			arr.push_back({ { "label", t.label }, { "path", t.assetPath } });
	const nlohmann::json state = { { "tabs", arr }, { "active", m_activeTab } };

	if (m_globalState)
	{
		// "replace" handler: dump() throws on invalid UTF-8 in a tab label/path,
		// which would abort the editor; substitute U+FFFD rather than crash.
		m_globalState->setCustomConfigEntry("openTabs:" + m_projectManager.currentProject().path,
			state.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
		m_globalState->writeConfig();
	}
}

void EditorApplication::restoreOpenTabs()
{
	if (!m_globalState) return;
	const std::string raw = m_globalState->getCustomConfigString(
		"openTabs:" + m_projectManager.currentProject().path, "");
	if (raw.empty()) return;
	nlohmann::json state = nlohmann::json::parse(raw, nullptr, /*allow_exceptions=*/false);
	if (state.is_discarded() || !state.is_object()) return;

	// Keep the Viewport tab (empty path); replace any prior asset tabs.
	if (m_tabs.empty()) m_tabs.push_back({ "Viewport", "", false, true });
	m_tabs.erase(std::remove_if(m_tabs.begin(), m_tabs.end(),
		[](const AppContext::EditorTab& t){ return !t.assetPath.empty(); }), m_tabs.end());

	// `active` is an index into the tab list AS SAVED (the Viewport tab is 0), and
	// entries dropped below shift everything after them — so remember where each
	// saved position ended up.
	std::vector<int> placed{ 0 };
	for (const auto& t : state.value("tabs", nlohmann::json::array()))
	{
		const std::string path = t.value("path", std::string());
		// Restore virtual tabs (":…") and assets that still exist on disk.
		if (path.empty() || (path[0] != ':' && !std::filesystem::exists(path)))
		{
			placed.push_back(-1);
			continue;
		}
		placed.push_back(static_cast<int>(m_tabs.size()));
		m_tabs.push_back({ t.value("label", std::string()), path, true, true });
	}
	// A list saved while the open path could still make two tabs for one asset
	// would bring both back every session; keep the first of each.
	const std::vector<int> merged = EditorTabs::dedupe(m_tabs, &contentManager());
	const int active = state.value("active", 0);
	const int at     = (active >= 0 && active < static_cast<int>(placed.size())) ? placed[active] : -1;
	m_activeTab = (at >= 0 && at < static_cast<int>(merged.size())) ? merged[at] : 0;
}

// ─── Scene file management ──────────────────────────────────────────────────────
// ─── enqueueRetargetOnDisk ───────────────────────────────────────────────────
// Every on-disk reference rewrite in the editor funnels through here, from the
// collaboration path and from the Content Browser's own moves alike. See the
// declaration for why one queue rather than two.
void EditorApplication::enqueueRetargetOnDisk(const std::string& oldRel,
                                              const std::string& newRel, bool folder)
{
	if (oldRel.empty() || newRel.empty() || oldRel == newRel) return;
	{
		std::lock_guard<std::mutex> lk(m_retargetMutex);
		m_retargetQueue.push_back({ oldRel, newRel, folder });
		if (m_retargetRunning) return;   // the running job will drain it
		m_retargetRunning = true;
	}
	m_retargetJobs.push_back(std::async(std::launch::async, [this] {
		for (;;)
		{
			// Everything queued that can safely share ONE walk. The walk is the
			// expensive part — it reads every asset in the project that mentions
			// any of the paths — and dragging forty assets into a folder used to
			// mean forty of them over the same files. The rewrite already takes a
			// LIST of substitutions, so only the walking was repeated.
			std::vector<ContentManager::MoveSpec> batch;
			{
				std::lock_guard<std::mutex> lk(m_retargetMutex);
				if (m_retargetQueue.empty()) { m_retargetRunning = false; return; }

				// A CHAINED pair (A→B queued with B→C) is not equivalent to running
				// the two in order: the substitution takes the first rule that
				// matches a stored value, so a reference to A would land on B and
				// stop, never reaching C. Independent moves — which is what a
				// multi-drag produces — have no such pair, so the batch simply ends
				// where a chain begins and the next pass picks it up.
				auto chains = [](const ContentManager::MoveSpec& a, const RetargetJob& b)
				{
					auto touches = [](const std::string& x, const std::string& y)
					{
						return x == y ||
						       (y.size() > x.size() && y.compare(0, x.size(), x) == 0 && y[x.size()] == '/') ||
						       (x.size() > y.size() && x.compare(0, y.size(), y) == 0 && x[y.size()] == '/');
					};
					return touches(a.newRelativePath, b.oldRel) ||
					       touches(a.oldRelativePath, b.newRel);
				};

				while (!m_retargetQueue.empty())
				{
					const RetargetJob& next = m_retargetQueue.front();
					bool conflicts = false;
					for (const auto& taken : batch)
						if (chains(taken, next)) { conflicts = true; break; }
					if (conflicts && !batch.empty()) break;
					batch.push_back(ContentManager::MoveSpec{ next.oldRel, next.newRel, next.folder });
					m_retargetQueue.erase(m_retargetQueue.begin());
				}
			}
			if (!batch.empty())
				contentManager().retargetAssetReferencesOnDisk(batch);
		}
	}));
}

bool EditorApplication::syncPrefabInstances(const char* when)
{
	if (!m_editorWorld) return false;
	if (m_collab.inSession())
	{
		HE_LOG_INFO(Editor, "Prefab sync skipped (%s): a collaboration session is running and "
		                    "the pass does not replicate", when);
		return false;
	}
	SceneSerializer serializer;
	SceneSerializer::PrefabSyncReport rep;
	const size_t synced = serializer.syncPrefabInstances(*m_editorWorld, contentManager(), &rep);
	// The save-time pass rewrites what a human may have been looking at, so
	// say when it did — one line, only when something moved.
	const bool moved = synced && (rep.componentsApplied || rep.componentsRemoved ||
	                              rep.entitiesCreated || rep.entitiesRemoved);
	if (moved)
		HE_LOG_INFO(Editor, "Prefab sync (%s): %zu instance(s), %zu component(s) applied, "
		                    "%zu removed, %zu entity/-ies created, %zu removed, %zu override(s) kept",
		            when, synced, rep.componentsApplied, rep.componentsRemoved,
		            rep.entitiesCreated, rep.entitiesRemoved, rep.overridesKept);
	return moved;
}

void EditorApplication::syncPrefabInstancesAfterReload()
{
	if (!m_editorWorld) return;
	if (m_isPlaying)
	{
		m_prefabReloadSyncPending = true;
		return;
	}
	m_prefabReloadSyncPending = false;
	if (m_editorWorld->registry().view<PrefabInstanceComponent>().empty()) return;
	// An edit committed this very frame is marked first, as before a save —
	// or the sync would be what undoes it.
	recordPrefabEdits();
	std::vector<uint8_t> before;
	SceneSerializer serializer;
	serializer.saveToMemory(*m_editorWorld, before);
	if (syncPrefabInstances("reload"))
		m_undo.pushSnapshot(std::move(before), "Prefab Update");
	// The sync's writes are not a human's (see revertPrefabOverride).
	m_prefabEditRevision = m_undo.revision();
}

void EditorApplication::recordPrefabEdits()
{
	if (!m_editorWorld || m_isPlaying) return;
	auto& registry = m_editorWorld->registry();

	// This frame's selection, by uuid — and, when the revision moved, last
	// frame's on top of it (see the header for the click-away commit).
	std::vector<HE::UUID> current;
	for (Entity e : m_selection.entities())
		if (const auto* idc = registry.valid(e) ? registry.try_get<EntityIdComponent>(e) : nullptr)
			current.push_back(idc->id);
	const uint64_t rev   = m_undo.revision();
	const bool     moved = (rev != m_prefabEditRevision);
	m_prefabEditRevision = rev;
	std::vector<HE::UUID> targets;
	if (moved)
	{
		targets = m_prefabEditLastSelection;
		for (const HE::UUID& id : current)
			if (std::find(targets.begin(), targets.end(), id) == targets.end()) targets.push_back(id);
	}
	m_prefabEditLastSelection = std::move(current);
	if (!moved) return;
	if (m_collab.inSession())
	{
		// Same reason the sync sits this out: a component written here is not
		// replicated, and a marker one machine has and the other lacks is a
		// divergence waiting for the next sync. Said once, not once per edit.
		static bool s_said = false;
		if (!s_said)
		{
			HE_LOG_INFO(Editor, "Prefab overrides are not recorded during a collaboration "
			                    "session; an edit on a placed prefab is not protected "
			                    "from the next sync");
			s_said = true;
		}
		return;
	}

	SceneSerializer serializer;
	ContentManager& content = contentManager();
	for (const HE::UUID& target : targets)
	{
		const Entity e = m_editorWorld->findByEntityId(target);
		if (e == entt::null) continue;
		for (Entity root : SceneSerializer::prefabInstancesBinding(*m_editorWorld, e))
		{
			const HE::UUID id = registry.get<PrefabInstanceComponent>(root).asset;
			if (id == HE::UUID{}) continue;
			content.ensureResident(id);
			const PrefabAsset* asset = content.getPrefab(id);
			if (!asset) continue;
			// Copied out: the pointer dies with the next load (see getPrefab).
			const std::vector<uint8_t> blob = asset->data;
			serializer.recordPrefabOverrides(*m_editorWorld, root, e, blob);
		}
	}
}

bool EditorApplication::revertPrefabOverride(Entity root, const PrefabInstanceComponent::Override& entry)
{
	if (!m_editorWorld || m_isPlaying) return false;
	auto& registry = m_editorWorld->registry();
	if (!registry.valid(root) || !registry.all_of<PrefabInstanceComponent>(root)) return false;
	const HE::UUID id = registry.get<PrefabInstanceComponent>(root).asset;
	ContentManager& content = contentManager();
	content.ensureResident(id);
	const PrefabAsset* asset = content.getPrefab(id);
	if (!asset)
	{
		HE_LOG_WARN(Editor, "Prefab revert: the asset is not in the content manager — nothing reverted");
		return false;
	}
	const std::vector<uint8_t> blob = asset->data;
	m_undo.snapshotNow("Revert Prefab Override");
	SceneSerializer serializer;
	const bool ok = serializer.revertPrefabOverride(*m_editorWorld, root, blob, entry);
	// The sync's write is a world edit, so the recorder must not read it back
	// as a human's: it runs on the next revision bump, which snapshotNow just
	// made — mark this one as seen.
	m_prefabEditRevision = m_undo.revision();
	return ok;
}

bool EditorApplication::revertPrefabRemoval(Entity root, const HE::UUID& templateEntity)
{
	if (!m_editorWorld || m_isPlaying) return false;
	auto& registry = m_editorWorld->registry();
	if (!registry.valid(root) || !registry.all_of<PrefabInstanceComponent>(root)) return false;
	const HE::UUID id = registry.get<PrefabInstanceComponent>(root).asset;
	ContentManager& content = contentManager();
	content.ensureResident(id);
	const PrefabAsset* asset = content.getPrefab(id);
	if (!asset)
	{
		HE_LOG_WARN(Editor, "Prefab revert: the asset is not in the content manager — nothing brought back");
		return false;
	}
	const std::vector<uint8_t> blob = asset->data;
	m_undo.snapshotNow("Revert Prefab Removal");
	SceneSerializer serializer;
	const bool ok = serializer.revertPrefabRemoval(*m_editorWorld, root, blob, templateEntity);
	// Same guard as revertPrefabOverride: the sync's write is not a human's.
	m_prefabEditRevision = m_undo.revision();
	return ok;
}

bool EditorApplication::revertPrefabAddition(Entity root, Entity entity)
{
	if (!m_editorWorld || m_isPlaying) return false;
	auto& registry = m_editorWorld->registry();
	if (!registry.valid(root) || !registry.valid(entity)) return false;
	// The selection may be the thing about to go — the same care
	// deleteSelectedEntity takes, or the Details panel draws a dead handle.
	m_undo.snapshotNow("Revert Prefab Addition");
	SceneSerializer serializer;
	const bool ok = serializer.revertPrefabAddition(*m_editorWorld, root, entity);
	if (ok)
	{
		m_selection.remove(entity);
		m_selection.add(root);
	}
	m_prefabEditRevision = m_undo.revision();
	return ok;
}

bool EditorApplication::pushToPrefab(Entity root)
{
	if (!m_editorWorld || m_isPlaying) return false;
	auto& registry = m_editorWorld->registry();
	if (!registry.valid(root) || !registry.all_of<PrefabInstanceComponent>(root)) return false;
	const HE::UUID id = registry.get<PrefabInstanceComponent>(root).asset;
	ContentManager& content = contentManager();
	content.ensureResident(id);
	const PrefabAsset* resident = content.getPrefab(id);
	if (!resident)
	{
		HE_LOG_WARN(Editor, "Prefab push: the asset is not in the content manager — nothing written");
		return false;
	}
	// A COPY, before anything else touches the content manager: the pointer
	// is into a dense vector the next load may move.
	PrefabAsset asset = *resident;

	m_undo.snapshotNow("Push to Prefab");
	SceneSerializer serializer;
	std::vector<uint8_t> blob;
	if (!serializer.pushPrefabInstance(*m_editorWorld, root, asset.data, blob)) return false;
	asset.data = std::move(blob);
	// The file first (the save hook publishes it to a collaboration session as
	// the asset update it is), then the resident copy, so the sync below and
	// the next drop read what was just written rather than what was.
	if (!content.saveAsset(asset))
	{
		HE_LOG_ERROR(Editor, "%s", ("Prefab push: failed to write " + asset.path).c_str());
		return false;
	}
	const std::string path = asset.path;
	content.replacePrefab(id, std::move(asset));
	HE_LOG_INFO(Editor, "%s", ("Prefab push: wrote " + path).c_str());
	// Every other placement of it follows now, not at the next save — and the
	// pushing one is synced against what it just pushed, which changes nothing
	// and keeps the recorder's "differs from the template" honest.
	syncPrefabInstances("push");
	m_prefabEditRevision = m_undo.revision();
	m_contentRefreshPending = true;
	return true;
}

// What "the scene has unsaved changes" means everywhere (title, close prompt, autosave): the undo history moved since the last save, or a
// tile landscape has sculpted or painted tiles no file holds yet. Those are not undo steps of the scene (they live beside the pack), and
// without this a quit after a brush stroke dropped them without a question.
bool EditorApplication::sceneHasUnsavedChanges() const
{
	return m_undo.revision() != m_savedRevision || LandscapeWorldTools::editsUnsaved();
}

bool EditorApplication::saveSceneToPath(const std::string& path)
{
	if (!m_editorWorld || path.empty()) return false;

	// An export is reading the project (ProjectWriteGate.h). Refused BEFORE the
	// serialisation, and without the "Could not save" dialog below: nothing is wrong,
	// the save simply has to wait, and the gate has already said so.
	if (HE::ProjectWriteGate::refuse("save the scene")) return false;

	// Sculpted and painted tiles of a tile landscape live beside its pack, not in the scene: saving the scene saves them too.
	if (const std::string why = LandscapeWorldTools::saveEdits(); !why.empty())
		HE_LOG_WARN(Editor, "Tile landscape edits were not saved: %s", why.c_str());

	// The file must not lag the assets it was built from — see the header.
	// Before the write, so the sync's result IS what lands on disk; the world
	// changes with it, which is what a human sees after the save anyway. An
	// edit committed in this very frame is marked first, or the sync would be
	// what undoes it.
	// The file changed on disk since this editor read or wrote it (a git pull): saving
	// now would put the stale open scene over it. The reload question is raised and the
	// save waits for the answer.
	if (SceneDiskWatch::blocksSave(path)) return false;

	recordPrefabEdits();
	syncPrefabInstances("save");

	SceneSerializer serializer;
	if (serializer.save(*m_editorWorld, path, SerializeFormat::JSON))
	{
		m_currentScenePath = path;
		SceneDiskWatch::remember(path);         // our own write, not somebody else's change
		m_savedRevision    = m_undo.revision(); // scene is now clean
		// The file now holds everything the snapshot held — and a leftover copy
		// would be offered as "unsaved work" at the next start.
		m_autosave.clear();
		captureSceneThumbnail(path);
		HE_LOG_INFO(Editor, "%s", ("EditorApplication: scene saved to " + path).c_str());
		// In a session the host keeps the scene for everyone: a client's save
		// tells it to write its own copy (persistSessionScene). The host's own
		// settle write is not a new save.
		if (!m_settleWritingScene) m_collab.noteLocalSave(HE::Ed::CollabSettle::kSceneKey);
		m_teamSync.noteSaved();
		// A failure the user was told about is over.
		m_notifications.resolve("scene.save");
		return true;
	}
	HE_LOG_ERROR(Editor, "%s", ("EditorApplication: failed to save scene to " + path).c_str());

	// The log line above reaches the bell as a developer-style sentence; the user
	// pressed Save and is owed an answer. A dialog, because their work is only in
	// memory now — except for the host's own settle write inside a session, which
	// is retried on its own and would otherwise reopen this every attempt.
	HE::Ed::NoteSpec note;
	note.level     = m_settleWritingScene ? HE::Ed::NoteLevel::Important : HE::Ed::NoteLevel::Critical;
	note.title     = "Could not save the scene";
	note.text      = "\"" + std::filesystem::path(path).filename().string() +
	                 "\" was not written. Your changes are still open in the editor.";
	note.detail    = "Check that the folder exists, is writable and the disk is not full.";
	note.assetPath = path;
	note.key       = "scene.save";
	// The controller and the editor die together, and the store only runs this from
	// inside a frame.
	note.actions.push_back({ "Retry", [this, path] { saveSceneToPath(path); }, true });
	m_notifications.post(std::move(note));
	return false;
}

// The real scene file, not a recovery copy: the host's disk is the session's
// state (a joiner is caught up from it, source control and the team server read
// it), and a copy under Saved/ is something neither of them ever sees. This is
// what "the host saves for everyone" means for the scene; assets are on the
// host's disk already, written as their files arrive.
bool EditorApplication::persistSessionScene()
{
	// Play swaps the world, the dump path quits after one frame; an unnamed
	// scene has no file to write and asking where would be a dialog nobody
	// opened. All of them stay pending and are tried again.
	if (!m_editorWorld || m_isPlaying || !m_dumpPath.empty()) return false;
	if (m_currentScenePath.empty()) return false;
	m_settleWritingScene = true;
	const bool ok = saveSceneToPath(m_currentScenePath);
	m_settleWritingScene = false;
	return ok;
}

// The solo autosave's tick. What it writes is a recovery copy in Saved/Autosave,
// never the scene file — see SceneAutosave.h for the whole argument. It goes
// through SceneSerializer directly and NOT through saveSceneToPath, because that
// one moves m_currentScenePath and m_savedRevision (the title bar's "*" and the
// quit prompt would both start lying), captures a thumbnail, and runs the prefab
// sync, which mutates the world; a snapshot may do none of that.
void EditorApplication::updateAutosave(std::uint64_t nowMs)
{
	if (!m_projectLoaded || !m_editorWorld) return;
	// In Play the editor world is not what is on screen and is not being edited;
	// the headless dump path quits after one frame and must leave no files behind.
	if (m_isPlaying || !m_dumpPath.empty()) return;

	m_autosave.setEnabled(m_editorConfig.AutosaveEnabled);
	m_autosave.setIntervalMs(static_cast<std::uint64_t>(
		std::max(m_editorConfig.AutosaveIntervalSec, 0)) * 1000ull);

	HE::Ed::RecoveryInfo info;
	info.scenePath   = m_currentScenePath;
	info.projectPath = m_projectManager.currentProject().path;

	const bool dirty = sceneHasUnsavedChanges();
	m_autosave.update(nowMs, dirty, m_undo.revision(), info,
		[this](const std::string& path)
		{
			SceneSerializer serializer;
			return serializer.save(*m_editorWorld, path, SerializeFormat::JSON);
		});
}

// The asset tabs' tick. Same settings and the same headless exception as the
// scene's; NOT paused in Play — an asset tab is edited the same in both, and a
// crash in Play is exactly the one worth a copy. Each panel hands in its dirty
// files with a writer (EditorUI::appendAssetSnapshots); what left that list
// since the last frame loses its copy here, which is how a Save anywhere
// removes it.
void EditorApplication::updateAssetAutosave(std::uint64_t nowMs, AppContext& ctx)
{
	if (!m_projectLoaded || !m_dumpPath.empty()) return;
	m_assetAutosave.setEnabled(m_editorConfig.AutosaveEnabled);
	m_assetAutosave.setIntervalMs(static_cast<std::uint64_t>(
		std::max(m_editorConfig.AutosaveIntervalSec, 0)) * 1000ull);
	std::vector<HE::Ed::AssetSnapshotSource> dirty;
	EditorUI::appendAssetSnapshots(ctx, dirty);
	m_assetAutosave.update(nowMs, dirty);
}

// "Restore" in the recovery dialog. Not a plain open of the snapshot file: that
// would make the recovered state the scene's clean state, with the user's real
// file on disk still holding the older one and nothing in the editor saying so.
// Instead the scene the snapshot came from is opened first (or a new one, if it
// was never saved), and the snapshot is loaded over it as ONE undo step. So the
// title bar shows the "*", the quit prompt asks, Ctrl+S writes to the file the
// user was editing — and Undo is the way back to what that file holds.
bool EditorApplication::restoreRecoveredScene()
{
	const auto pending = m_autosave.pending();
	if (!pending || !m_editorWorld) return false;

	// The starting point, and both of these leave the pending pair alone
	// (they clear only the LIVE snapshot) — which is why adoptPending() has
	// to come after them and not before.
	if (pending->scenePath.empty() || !openScene(pending->scenePath))
		newScene();
	m_undo.snapshotNow("Restore Recovered Scene");   // the file's state; Undo brings it back

	SceneSerializer serializer;
	// See openScene: clear() recycles entt ids, so a segment from the scene opened
	// above would alias an unrelated entity in the snapshot loaded over it.
	if (m_rvtLandscape) m_rvtLandscape->detach();
	m_editorWorld->clear();
	m_levelScriptMirror = {};   // as in openScene: another scene, another level script
	if (!serializer.load(*m_editorWorld, pending->snapshotPath, SerializeFormat::JSON))
	{
		// The world is empty now, one undo away from the file. Undo it here so
		// the user is left with what they had — clean, as an open leaves it —
		// not with a blank scene and a mystery. The snapshot stays on disk for
		// a look by hand.
		HE_LOG_ERROR(Editor, "%s",
			("EditorApplication: recovery snapshot " + pending->snapshotPath + " would not load").c_str());
		m_undo.undo();
		m_undo.clearHistory();
		m_savedRevision = m_undo.revision();
		m_selection.clear();
		m_editorWorld->markHierarchyDirty();
		return false;
	}
	// The rest of what openScene does after a load, in its order.
	m_currentScenePath = pending->scenePath;
	syncPrefabInstances("open");
	SceneSystems::preloadAssetRefs(*m_editorWorld, contentManager());
	warmupWorldMaterials();
	m_selection.clear();
	m_editorWorld->markHierarchyDirty();

	// The snapshot is this run's live copy from here: a second crash before the
	// first timer fires still has something to offer, and a real save clears
	// it like any other.
	m_autosave.adoptPending(m_undo.revision());
	HE_LOG_INFO(Editor, "%s",
		("EditorApplication: scene restored from recovery snapshot (" +
		 (pending->scenePath.empty() ? std::string("unsaved scene") : pending->scenePath) + ")").c_str());
	return true;
}

// The scene's Content-Browser tile: the viewport as it looked when the scene was
// saved. A scene has no shape of its own to render a preview from — it IS the
// shape — so the picture has to be taken rather than generated, and a save is
// the one moment where "what is on screen" and "what is in the file" agree.
//
// Called AFTER the file is written: the tile is stamped with that file's
// (mtime, size), which is what keeps the cache's staleness check from throwing
// it away again on the next poll.
void EditorApplication::captureSceneThumbnail(const std::string& scenePath)
{
	IRenderer* r = renderer();
	if (!r || scenePath.empty()) return;
	// In Play the viewport shows the PLAY world, which is not what is being
	// saved. Keeping the previous tile is the honest answer.
	if (m_isPlaying) return;

	std::vector<uint8_t> rgba;
	uint32_t w = 0, h = 0;
	if (!r->CaptureViewport(rgba, w, h) || w == 0 || h == 0) return;

	// The Content Browser sets this every frame, but it may never have been
	// drawn in this session. Same derivation, so this is a no-op when it has.
	AssetThumbnailCache::setContext(r, &contentManager(),
		AssetThumbnailCache::cacheDirForProject(m_projectManager.currentProject().path));
	AssetThumbnailCache::storeCapture(scenePath, rgba, w, h);
}

// The project's Project Hub card: the viewport as it was when the project was
// closed or the editor quit (EditorUI::endProjectSession, OnShutdown). Unlike
// the scene tile, Play counts — what the user last looked at is the point.
void EditorApplication::captureProjectThumbnail()
{
	IRenderer* r = renderer();
	const std::string& project = m_projectManager.currentProject().path;
	// A headless dump builds its own witness scene; that is not this project's picture.
	if (!r || project.empty() || !m_dumpPath.empty()) return;
	std::vector<uint8_t> rgba;
	uint32_t w = 0, h = 0;
	if (r->CaptureViewport(rgba, w, h) && ProjectThumbnail::save(project, rgba, w, h))
		HE_LOG_INFO(Editor, "%s", ("EditorApplication: project thumbnail saved ("
			+ ProjectThumbnail::fileFor(project).string() + ")").c_str());
}

void EditorApplication::pushEnvironment(float dt)
{
	if (!renderer() || !m_editorWorld) return;
	// The rings the water physics raised, for the water material: only while the game
	// plays (a stopped editor steps no physics, so it has none), and from the witness
	// block instead when the headless dump asked for rings (HE_DUMP_WATERRIPPLE, where no
	// physics runs). Pushed every frame next to the environment, like the game does.
	if (m_dumpRipplesOn)
		renderer()->SetWaterRipples(m_dumpRipples);
	else
		HE::water::pushRipples(renderer(), m_isPlaying ? m_physicsWorld.get() : nullptr);
	// The Sky (EnvironmentComponent) is a scene entity now, not a fixed root component.
	// No Sky entity → tell the renderer to skip the sky pass (flat background).
	const Entity envEntity = m_editorWorld->environmentEntity();
	auto* env = (envEntity == entt::null)
		? nullptr : m_editorWorld->registry().try_get<EnvironmentComponent>(envEntity);
	if (!env)
	{
		renderer()->SetEnvironmentSettings(IRenderer::EnvironmentSettings{ .skyEnabled = false });
		return;
	}

	// Shared with the packaged game runtime so the viewport and a shipped build push
	// the SAME fields. It also AUTO-ADVANCES the day-night cycle by `dt` — which is
	// why this function is called exactly once per frame (dt = 0 from the headless
	// dump path, where nothing may advance).
	renderer()->SetEnvironmentSettings(HE::makeEnvironmentSettings(*env, dt));
	// Keep the built-in sun/moon LightComponents in step with what was just pushed,
	// so the component data never contradicts the Sky panel.
	m_editorWorld->syncEnvironmentLights();
}

void EditorApplication::warmupWorldMaterials(bool waitForBuilds)
{
	if (!m_editorWorld || !renderer()) return;
	HE_PROFILE_SCOPE_N("WarmupWorldMaterials");   // 6.7 s of the editor's cold first frame (Thema 238)
	std::vector<HE::UUID> ids = SceneSystems::collectAssetRefs(*m_editorWorld);
	// The billboard icons of lights, cameras and audio sources are graph materials
	// no component references; the first frame that showed one cross-compiled it
	// inside Metal::EncodeScene (0.4 + 0.7 s in frames 0/1, Thema 153 Schritt 5).
	for (const HE::UUID& icon : { HE::kEditorIconPointLightMaterialId, HE::kEditorIconSpotLightMaterialId,
	                              HE::kEditorIconDirectionalLightMaterialId, HE::kEditorIconCameraMaterialId,
	                              HE::kEditorIconAudioSourceMaterialId })
		ids.push_back(icon);
	renderer()->WarmupMaterials(ids);
	// HE_SHADER_BUILD_NOWAIT=1 opens the window without waiting: the scene then fills in
	// as its pipelines land, which is what a scene opened mid-session does.
	if (!waitForBuilds || std::getenv("HE_SHADER_BUILD_NOWAIT")) return;

	// The startup step. Builds run on the backend's own threads, so a window that is
	// up already would be drawing a scene without its materials; the splash is the
	// place to wait, and it can say how far along it is. Bounded: a build that never
	// reports back must not keep the editor from opening.
	HE_PROFILE_SCOPE_N("WaitForShaderBuilds");
	using SteadyClock = std::chrono::steady_clock;
	const SteadyClock::time_point deadline = SteadyClock::now() + std::chrono::seconds(120);
	for (;;)
	{
		const IRenderer::ShaderBuildStatus st = renderer()->PumpShaderBuilds();
		if (st.pending <= 0) break;
		if (SteadyClock::now() >= deadline)
		{
			HE_LOG_WARN(Editor, "%s", ("EditorApplication: " + std::to_string(st.pending)
				+ " shader build(s) still running after 120 s, opening anyway").c_str());
			break;
		}
		splashStatus("Compiling shaders  " + std::to_string(st.total - st.pending) + " / "
		                 + std::to_string(st.total),
		             0.90f + 0.09f * static_cast<float>(st.total - st.pending) / static_cast<float>(st.total));
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
}

bool EditorApplication::openScene(const std::string& path)
{
	if (!m_editorWorld || path.empty()) return false;

	if (m_isPlaying) setPlayMode(false); // leave play mode before switching scenes

	SceneSerializer serializer;
	// Segments are keyed by entt::entity; clear() recycles those ids, so a segment
	// from the old scene would alias an unrelated entity in the new one (same
	// reason GameApplication::loadScene detaches before its clear()).
	if (m_rvtLandscape) m_rvtLandscape->detach();
	m_editorWorld->clear();
	// A different scene brings a different level script — see onWorldReplaced.
	m_levelScriptMirror = {};
	bool loaded = false;
	if (serializer.load(*m_editorWorld, path, SerializeFormat::JSON))
	{
		loaded = true;
		m_currentScenePath = path;
		SceneDiskWatch::remember(path);
		// Before the asset preload: the sync may change which meshes and
		// materials the placed prefabs reference.
		syncPrefabInstances("open");
		SceneSystems::preloadAssetRefs(*m_editorWorld, contentManager());
		warmupWorldMaterials(); // build custom-material pipelines before the first draw
		HE_LOG_INFO(Editor, "%s", ("EditorApplication: scene opened from " + path).c_str());
	}
	else
	{
		m_currentScenePath.clear();
		HE_LOG_ERROR(Editor, "%s", ("EditorApplication: failed to open scene from " + path).c_str());
		// The world was cleared above and nothing replaced it, so the editor now shows
		// an empty scene. Silence here reads as "the scene is empty".
		HE::Ed::NoteSpec note;
		note.level     = HE::Ed::NoteLevel::Critical;
		note.title     = "Could not open the scene";
		note.text      = "\"" + std::filesystem::path(path).filename().string() +
		                 "\" could not be loaded, so the editor is showing an empty scene.";
		note.detail    = "The file is unchanged. It may be damaged, from a newer version of the "
		                 "editor, or have merge-conflict markers left in it.";
		note.assetPath = path;
		note.key       = "scene.open";
		m_notifications.post(std::move(note));
	}

	m_selection.clear();
	m_editorWorld->markHierarchyDirty();
	m_undo.clearHistory();
	m_savedRevision = m_undo.revision();
	// Every way here asks first — EditorUI's unsaved-changes prompt, and the
	// MCP scene_open/scene_create tools refuse a dirty scene unless told to
	// discard — so whatever the previous scene's snapshot held was saved or
	// knowingly let go.
	m_autosave.clear();
	return loaded;
}

void EditorApplication::openSceneAdditive(const std::string& path)
{
	if (!m_editorWorld || path.empty()) return;

	SceneSerializer serializer;
	std::vector<entt::entity> created;
	if (serializer.loadAdditive(*m_editorWorld, path, SerializeFormat::JSON, &created))
	{
		// Not while playing — see duplicateSelectedEntity(). This is a merge into
		// the current scene, not a switch to another one, so it does NOT leave
		// play mode the way openScene() and newScene() do; it belongs with the
		// entity gestures, and it was the only one of them without this gate.
		if (!m_isPlaying) m_undo.snapshotNow("Open Scene Additive");
		// A scene merged DURING play is a spawn like any other and needs the same
		// physics representation, or the level just added is scenery: the player
		// walks through its walls and falls through its floor. This is what the
		// PIE zone loader already does for a script-driven scene.loadAdditive,
		// and the same gesture from the File menu owed the same thing.
		//
		// Per created entity rather than a walk from the merged root, because
		// `created` already holds the whole load — including entities that were
		// never parented into it.
		if (m_isPlaying && m_physicsWorld)
			for (entt::entity e : created)
				m_physicsWorld->addEntity(*m_editorWorld, static_cast<uint32_t>(e));
		SceneSystems::preloadAssetRefs(*m_editorWorld, contentManager());
		HE_LOG_INFO(Editor, "%s", ("EditorApplication: scene merged from " + path).c_str());
	}
	else
	{
		HE_LOG_ERROR(Editor, "%s", ("EditorApplication: failed to merge scene from " + path).c_str());
	}
	m_editorWorld->markHierarchyDirty();
}

void EditorApplication::newScene()
{
	if (!m_editorWorld) return;

	if (m_isPlaying) setPlayMode(false);

	// See openScene: clear() recycles entt ids, so a segment from the old scene
	// would alias an unrelated entity in the new empty one.
	if (m_rvtLandscape) m_rvtLandscape->detach();
	m_editorWorld->clear(); // keeps the root entity, drops all children
	m_currentScenePath.clear();
	m_selection.clear();
	m_editorWorld->markHierarchyDirty();
	m_undo.clearHistory();
	m_savedRevision = m_undo.revision();
	m_autosave.clear();   // guarded the same way as openScene
	HE_LOG_INFO(Editor, "%s", "EditorApplication: new empty scene");
}

std::string EditorApplication::levelScriptKeyForCurrentScene()
{
	if (m_currentScenePath.empty()) return {};
	// Scenes are keyed PROJECT-relative (parent of Content/), the spelling the
	// exporter packs them under and scene.load resolves — see
	// HcEditorUtil::listScenes for the same derivation.
	const std::string root = contentManager().contentRoot();
	if (root.empty()) return {};
	namespace fs = std::filesystem;
	std::error_code ec;
	const fs::path projectRoot = fs::path(root).parent_path();
	const fs::path rel = fs::path(m_currentScenePath).lexically_relative(projectRoot);
	if (rel.empty() || rel.native()[0] == '.') return {};   // outside the project
	return levelScriptKeyForUuid(sceneUuidForPath(rel.generic_string()));
}

// ── Native C++ game logic in PIE ────────────────────────────────────────────

std::filesystem::path EditorApplication::builtGameLogicPath()
{
	if (!m_projectLoaded) return {};
	const auto& proj = m_projectManager.currentProject();
	if (proj.scriptLanguage != ProjectScriptLanguage::Cpp) return {};
	return HE::hccg::builtGameLogic(proj.path);
}

void EditorApplication::startGameLogic()
{
	if (!m_isPlaying || !m_editorWorld) return;
	const std::filesystem::path lib = builtGameLogicPath();
	if (lib.empty())
	{
		// Only worth a word in a project that HAS native game logic — anywhere
		// else there is nothing missing.
		if (m_projectLoaded &&
		    m_projectManager.currentProject().scriptLanguage == ProjectScriptLanguage::Cpp)
			HE_LOG_INFO(Editor, "%s",
				"EditorApplication: no built GameLogic module — run Build \xe2\x96\xb8 "
				"Build and Reload Game Logic to compile the project's Source/ folder");
		return;
	}
	if (logicLoader().isLoaded()) return;   // kept from an earlier session (see play stop)
	if (logicLoader().load(lib))
		HE_LOG_INFO(Editor, "%s",
			("EditorApplication: native game logic started (" +
			 lib.filename().string() + ")").c_str());
}

bool EditorApplication::reloadGameLogic()
{
	// No session, nothing to swap into. Not a failure: the module that was just
	// built is exactly what the next Play loads.
	if (!m_isPlaying || !m_editorWorld) return false;
	const std::filesystem::path lib = builtGameLogicPath();
	if (lib.empty()) return false;

	// The session's objects of the old library's classes (entity and player
	// classes, the level script, the Game Instance's native part) all live in
	// this runtime; they swap to the new code under their ids.
	if (!logicLoader().reload(lib, &m_gameInstance.runtime()))
	{
		HE_LOG_ERROR(Editor, "%s",
			("EditorApplication: game logic reload failed — nothing is loaded now (" +
			 lib.string() + ")").c_str());
		return false;
	}
	HE_LOG_INFO(Editor, "%s",
		("EditorApplication: game logic reloaded into the running session (" +
		 lib.filename().string() + ")").c_str());
	return true;
}

void EditorApplication::OnShutdown()
{
	// First, while the viewport still holds the last frame the user saw.
	captureProjectThumbnail();
	saveProjectCameraView();
	// The virtual texture driver gives its pool back to the renderer, so it must go while the renderer still exists: left to
	// the destructor it would call into a renderer that has been shut down and crash on the way out.
	m_rvtLandscape.reset();
	ProjectPreflight::shutdown();   // joins a still-running engine-content check
	// Preferences changed since their last interval write (an application's
	// GameInstance runs without Play), written on quit like the game's.
	HE::impl::prefs::flush();
	// Give the network back what a session took, FIRST and synchronously: the
	// UPnP port forward, the IPv6 pinhole, the directory entry. A user who quits
	// while hosting never presses "leave", and none of those clean themselves up
	// — a forward requested without a lease stays in the router until someone
	// deletes it by hand. Ahead of everything else here because it is the only
	// item in this function that outlives the process if it is skipped.
	// Ends our announcements (the server would notice in a minute anyway). Not
	// signOut(): quitting keeps the saved sign-in for the next start.
	TaskBoardPanel::setTeam(nullptr);
	TaskBoardPanel::setSavedHook({});
	HE::Planner::Workspace::setSavedHook({});
	m_team.disconnect();
	m_collab.shutdown();

	// Shut the gate (stops the pads) while the sink still points at a live
	// Input, then take the sink down — it captures `this`.
	HE::impl::input::setRumbleGate(false, false);
	HE::impl::input::setRumbleSink({});
	// A PIE session's settings hooks capture `this` too (normally already gone
	// with the session).
	HE::impl::settings::uninstall();

	// The recovery snapshot goes only when this is the exit the user asked for:
	// the UI's quit (after the unsaved-changes prompt — saved, or "Don't Save"
	// chosen knowingly) or an OS close of a clean scene, which OnEvent lets
	// through without a prompt because there is nothing to lose. Application's
	// loop also lands here after an exception in OnRender, and from the user's
	// side that is a crash: the snapshot has to stay, exactly as it would after
	// a signal (CrashHandler re-raises and never comes back this way).
	if (m_quitConfirmed || m_undo.revision() == m_savedRevision)
		m_autosave.clear();
	// The asset tabs' copies by the same rule. The OS-close veto asks about
	// unsaved assets too, so an unasked exit with none left has nothing to lose.
	if (m_quitConfirmed || EditorUI::unsavedAssetPaths().empty())
		m_assetAutosave.clear();

	// The MCP listener goes down here for the same reason, one step milder: the
	// endpoint file it leaves behind names a port and a pid, and a shim that
	// reads a stale one connects to whatever the OS handed that port to next.
	// The destructor would do it too — this is so it happens before the long
	// teardown below rather than after it.
	m_mcp->stop();

	// A project export may still be packing on its worker thread — wait for it
	// (destroying a joinable std::thread would terminate the process). Same rule
	// for the game-logic compile, which is a second worker on the same window.
	EditorUI::joinPendingExport();
	EditorUI::joinPendingGameLogicBuild();


	// Which docked panels were open. Written as it changes during the session;
	// this catches a toggle made in the last half-second before quitting. Before
	// the ImGui teardown below — it reads the dock nodes.
#ifdef HE_IMGUI_ENABLED
	if (m_imguiReady)
	{
		AppContext ctx = makeContext();
		EditorUI::savePanelVisibility(ctx);
	}
#endif

	// Same rule for the toolchain probe (destroying a joinable std::thread
	// terminates the process).
	if (m_toolchainThread.joinable()) m_toolchainThread.join();
	if (m_gitThread.joinable()) m_gitThread.join();
	// The .heproj registration's writer (HeprojRegistration.h): a file-static thread
	// like the publish worker below, bounded by the timeouts of the helpers it runs.
	HeprojRegistration::shutdown();
	// Bounded by the 30 s timeout on its single CLI run, so it cannot hang the
	// quit — but it is a joinable std::thread like the others, and destroying one
	// terminates the process.
	if (m_claudeThread.joinable()) m_claudeThread.join();
#ifdef HE_HAVE_LIBSSH2
	// Bounded by sftpTestConnection's own connect timeout, so this cannot hang shutdown.
	if (m_sftpThread.joinable()) m_sftpThread.join();
	// The publish/rebuild worker is a file-static thread in the dialog, not a
	// member here — but it is subject to the exact same rule as everything else
	// in this block: a joinable std::thread reaching its destructor terminates
	// the process. Nothing else joins it, so without this every session that ran
	// a publish once aborted on quit.
	EngineContentPublishDialog::shutdown();
#endif
	// The router probe waits on the network, so tell it to stop before waiting on
	// it: it skips its remaining stages and returns whatever it already knows,
	// instead of holding the quit for the rest of an SSDP or NAT-PMP timeout.
	if (m_routerThread.joinable())
	{
		m_routerCancel.store(true, std::memory_order_release);
		m_routerThread.join();
	}
	// Bounded by the probe's own per-call timeouts, so this cannot hang shutdown.
	if (m_gitIdentityThread.joinable()) m_gitIdentityThread.join();
	// The auto-install worker can outlive the dialog (installs take minutes); join
	// it too so we never destroy it joinable.
	if (m_installThread.joinable()) m_installThread.join();
	// Same for the git install. The cancel flag ends its wait for Apple's
	// installer at once; a package manager that is already running cannot be
	// interrupted and is waited for (bounded by runGitInstall's timeout).
	if (m_gitInstallThread.joinable())
	{
		m_gitInstallCancel.store(true, std::memory_order_release);
		m_gitInstallThread.join();
	}

	// Both ends of the notification channel, closed here rather than in the
	// destructor: the log sink and the global pointer are process-wide, and the
	// store they point at is a member of this object. Tasks on the global thread
	// pool can still be running (the Content Browser submits some that outlive
	// their panel), and after these two lines their posts are a no-op instead of
	// a write through a dangling pointer. Deliberately AFTER the joins above, so
	// everything those threads still had to say made it in.
	m_notifications.detachFromEngineLog();
#ifdef HE_HAVE_LIBSSH2
	HE::Cs::EngineContentSync::instance().setFailureListener({});
#endif
	HE::Ed::setGlobalNotifications(nullptr);
	// Same rule, same reason, same moment: after the joins, so a worker's last
	// words still land, and before the ImGui teardown below.
	ConsolePanel::detachFromEngineLog();

	// The host half of every Ctx, withdrawn while this object is still alive.
	// Every lambda in it captures `this`, and the copy ScriptContext publishes
	// for the CPython plugin is process-wide, so both would outlive the editor.
	// Quitting DURING play is the case that makes this necessary: this function
	// never leaves play mode, so the play-stop withdrawal above does not run and
	// m_scriptContext is still holding a published set. Ahead of the ImGui block
	// below, which returns early in a headless build.
	if (m_scriptContext) m_scriptContext->setHostServices({});
	g_host = {};
	m_gameInstance.runtime().onVariableChanged = nullptr;
	// The sink captured `this` and names the script context; drop it here, for
	// the reason the block above gives.
	m_antiCheat.setEventSink({});
	m_antiCheat.detach();

#ifdef HE_IMGUI_ENABLED
	if (!m_imguiReady) return;
	HE_LOG_INFO(Editor, "%s", "EditorApplication::OnShutdown — shutting down ImGui");

	if (renderer()) renderer()->SetOverlayCallback(nullptr);

	switch (m_backend)
	{
	case HE::RendererBackend::OpenGL:
		// ImGui_ImplOpenGL3_Shutdown() re-inits the GL3W loader inside
		// DestroyDeviceObjects(); its parse_version() then reads glGetString/
		// glGetIntegerv. If no GL context is current on this thread, those return
		// null and parse_version dereferences it -> SIGSEGV during shutdown. The
		// render loop leaves the context current on the happy path, but nothing
		// guarantees it here (e.g. after an error or a secondary-window teardown),
		// so re-assert it explicitly before tearing ImGui down.
		if (window() && window()->GetNativeWindow() && window()->GetGLContext())
			SDL_GL_MakeCurrent(window()->GetNativeWindow(),
				static_cast<SDL_GLContext>(window()->GetGLContext()));
		ImGui_ImplOpenGL3_Shutdown();
		ImGui_ImplSDL3_Shutdown();
		break;
#ifdef _WIN32
	case HE::RendererBackend::D3D11:
		ImGui_ImplDX11_Shutdown();
		ImGui_ImplSDL3_Shutdown();
		break;
	case HE::RendererBackend::D3D12:
		ImGui_ImplDX12_Shutdown();
		ImGui_ImplSDL3_Shutdown();
		if (m_d3d12SrvAllocator)
		{
			auto* alloc = static_cast<D3D12DescriptorHeapAllocator*>(m_d3d12SrvAllocator);
			alloc->Destroy();
			delete alloc;
			m_d3d12SrvAllocator = nullptr;
		}
		if (m_d3d12SrvHeap)
		{
			static_cast<ID3D12DescriptorHeap*>(m_d3d12SrvHeap)->Release();
			m_d3d12SrvHeap = nullptr;
		}
		break;
#endif
#ifdef HE_IMGUI_VULKAN_ENABLED
	case HE::RendererBackend::Vulkan:
		// Still-parked viewport sets go down with ImGui's descriptor pool;
		// RemoveTexture after this point would find no backend data.
		m_vkRetiredViewportSets.clear();
		ImGui_ImplVulkan_Shutdown();
		ImGui_ImplSDL3_Shutdown();
		break;
#endif
#ifdef HE_IMGUI_METAL_ENABLED
	case HE::RendererBackend::Metal:
		ImGuiMetalBridge::Shutdown();
		ImGui_ImplSDL3_Shutdown();
		break;
#endif
	default:
		break;
	}

	ImGui::DestroyContext();
	m_imguiReady = false;
#endif // HE_IMGUI_ENABLED

	// Release logo GPU texture
	if (m_logoTexture)
	{
		renderer()->DestroyImGuiTexture(reinterpret_cast<void*>(static_cast<uintptr_t>(m_logoTexture)));
		m_logoTexture = 0;
	}
	ProjectHubPanel::releaseTextures(renderer());   // the recent-project cards' pictures
	// Same for the Content Browser's rendered asset tiles — they are renderer-owned
	// textures, so they have to go while the renderer is still alive. The
	// collaboration avatars are uploaded the same way and go with them.
	AssetThumbnailCache::shutdown();
	CollabPresenceBar::Shutdown(renderer());

	m_audioEngine.shutdown();
	m_uiAudio.shutdown();

	// The editor's own settings, out to config.json. Factored out of OnShutdown
	// because it was the ONLY place that knew the key for each field, and a
	// second copy of that mapping is one that stops matching the first the day
	// somebody adds a setting. `settings_set` calls it so a value an external
	// client asked for survives a crash instead of waiting for a clean exit.
	writeEditorConfig();
}

void EditorApplication::writeEditorConfig()
{
	GlobalState& globalstate = GlobalState::getInstance();
	globalstate.setCustomConfigEntry("KeepCPUAssets",               m_editorConfig.KeepCPUAssets);
	globalstate.setCustomConfigEntry("AutoLodOnImport",             m_editorConfig.AutoLodOnImport);
	globalstate.setCustomConfigEntry("LandscapeFarBake",            m_editorConfig.LandscapeFarBake);
	globalstate.setCustomConfigEntry("KeepCPUAssetsInfoAcknowledged", m_editorConfig.KeepCPUAssetsInfoAcknowledged);
	globalstate.setCustomConfigEntry("ContentBrowserRefreshRate",   m_editorConfig.ContentBrowserRefreshRate);
	globalstate.setCustomConfigEntry("CbTreeWidth",                 m_editorConfig.CbTreeWidth);
	globalstate.setCustomConfigEntry("UiFontScale",                m_editorConfig.UiFontScale);
	// Only a real, watched window writes its placement; the tracker holds back
	// when it never saw a stable one, so an old value is not overwritten by none.
	if (m_windowPlacementSeeded && !HE::hiddenWindowRequested())
	{
		const HE::Ed::SavedWindowPlacement wp = m_windowPlacement.result();
		if (wp.valid)
		{
			globalstate.setCustomConfigEntry("WindowX",         wp.normal.x);
			globalstate.setCustomConfigEntry("WindowY",         wp.normal.y);
			globalstate.setCustomConfigEntry("WindowW",         wp.normal.w);
			globalstate.setCustomConfigEntry("WindowH",         wp.normal.h);
			globalstate.setCustomConfigEntry("WindowMaximized", wp.maximized);
		}
	}
	globalstate.setCustomConfigEntry("EditorCameraSpeed",          m_editorConfig.EditorCameraSpeed);
	// Persist the last editor camera view so it is restored next launch. Only when the
	// camera was actually used this session (otherwise keep any previously-saved view).
	if (m_editorCamera.initialised())
	{
		globalstate.setCustomConfigEntry("EditorCamPosX",  m_editorCamera.position().x);
		globalstate.setCustomConfigEntry("EditorCamPosY",  m_editorCamera.position().y);
		globalstate.setCustomConfigEntry("EditorCamPosZ",  m_editorCamera.position().z);
		globalstate.setCustomConfigEntry("EditorCamYaw",   m_editorCamera.yaw());
		globalstate.setCustomConfigEntry("EditorCamPitch", m_editorCamera.pitch());
		globalstate.setCustomConfigEntry("EditorCamPivot", m_editorCamera.pivotDistance());
		globalstate.setCustomConfigEntry("EditorCamOrtho", m_editorCamera.orthographic());
		globalstate.setCustomConfigEntry("EditorCamValid", true);
	}
	globalstate.setCustomConfigEntry("EditorCamBookmarks", CameraBookmarks::editorSet().encode());
#ifdef HE_IMGUI_ENABLED
	globalstate.setCustomConfigEntry(ShortcutsPage::kConfigKey, EditorShortcuts::encode());
#endif
	// The graphics fields below are the USER's own. While a project's values are on
	// screen they are in m_editorConfig and the user's are set aside — put back
	// first, or the next editor start would boot with the last project's bloom.
	if (m_graphicsFromProject)
	{
		EditorGraphics::copyFields(m_userGraphics, m_editorConfig);
		m_graphicsFromProject = false;
		m_editorConfig.GraphicsFromProject = false;
	}
	globalstate.setCustomConfigEntry("MaxFps",                     m_editorConfig.MaxFps);
	{
		int n = 0;
		const ViewportPanel::ShowFlagField* fields = ViewportPanel::showFlagFields(n);
		const ViewportPanel::ShowFlags& flags = ViewportPanel::showFlags();
		for (int i = 0; i < n; ++i)
			globalstate.setCustomConfigEntry(fields[i].configKey, flags.*(fields[i].member));
	}
	globalstate.setCustomConfigEntry("PointerInput",               m_editorConfig.PointerInput);
	globalstate.setCustomConfigEntry("GamepadStickDeadzone",       m_editorConfig.GamepadStickDeadzone);
	globalstate.setCustomConfigEntry("GamepadTriggerDeadzone",     m_editorConfig.GamepadTriggerDeadzone);
	globalstate.setCustomConfigEntry("CollabLanDiscovery",         m_editorConfig.CollabLanDiscovery);
	globalstate.setCustomConfigEntry("CollabSyncLargeAssets",      m_editorConfig.CollabSyncLargeAssets);
	globalstate.setCustomConfigEntry("CollabMaxAssetMB",           m_editorConfig.CollabMaxAssetMB);
	globalstate.setCustomConfigEntry("CollabRelayAddress",         m_editorConfig.CollabRelayAddress);
	globalstate.setCustomConfigEntry("TeamName",                   m_editorConfig.TeamName);
	globalstate.setCustomConfigEntry("TeamMember",                 m_editorConfig.TeamMember);
	globalstate.setCustomConfigEntry("McpServerEnabled",          m_editorConfig.McpServerEnabled);
	globalstate.setCustomConfigEntry("McpPort",                    m_editorConfig.McpPort);
	globalstate.setCustomConfigEntry("AutosaveEnabled",            m_editorConfig.AutosaveEnabled);
	globalstate.setCustomConfigEntry("AutosaveIntervalSec",        m_editorConfig.AutosaveIntervalSec);
	globalstate.setCustomConfigEntry("RewardsEnabled",             m_editorConfig.RewardsEnabled);
	globalstate.setCustomConfigEntry("RewardsVisual",              m_editorConfig.RewardsVisual);
	globalstate.setCustomConfigEntry("RewardsCheckMark",           m_editorConfig.RewardsCheckMark);
	globalstate.setCustomConfigEntry("RewardsLightEdge",           m_editorConfig.RewardsLightEdge);
	globalstate.setCustomConfigEntry("RewardsMomentCompile",       m_editorConfig.RewardsMomentCompile);
	globalstate.setCustomConfigEntry("RewardsMomentCommit",        m_editorConfig.RewardsMomentCommit);
	globalstate.setCustomConfigEntry("RewardsMomentTutorial",      m_editorConfig.RewardsMomentTutorial);
	globalstate.setCustomConfigEntry("RewardsTabCheck",            m_editorConfig.RewardsTabCheck);
	globalstate.setCustomConfigEntry("RewardsImportHighlight",     m_editorConfig.RewardsImportHighlight);
	globalstate.setCustomConfigEntry("RewardsReducedMotion",       m_editorConfig.RewardsReducedMotion);
	globalstate.setCustomConfigEntry("RewardsSound",               m_editorConfig.RewardsSound);
	globalstate.setCustomConfigEntry("RewardsVolume",              m_editorConfig.RewardsVolume);
	globalstate.setCustomConfigEntry("RewardsSoundSave",           m_editorConfig.RewardsSoundSave);
	globalstate.setCustomConfigEntry("RewardsSoundBuild",          m_editorConfig.RewardsSoundBuild);
	globalstate.setCustomConfigEntry("RewardsSoundBuildFailed",    m_editorConfig.RewardsSoundBuildFailed);
	globalstate.setCustomConfigEntry("RewardsSoundImport",         m_editorConfig.RewardsSoundImport);
	globalstate.setCustomConfigEntry("RewardsSoundCompile",        m_editorConfig.RewardsSoundCompile);
	globalstate.setCustomConfigEntry("RewardsSoundCompileFailed",  m_editorConfig.RewardsSoundCompileFailed);
	globalstate.setCustomConfigEntry("RewardsSoundCommit",         m_editorConfig.RewardsSoundCommit);
	globalstate.setCustomConfigEntry("RewardsSoundTutorial",       m_editorConfig.RewardsSoundTutorial);
	globalstate.setCustomConfigEntry("RewardsSoundProblem",        m_editorConfig.RewardsSoundProblem);
	globalstate.setCustomConfigEntry("RewardsSoundDragDrop",       m_editorConfig.RewardsSoundDragDrop);
	globalstate.setCustomConfigEntry("RewardsProblemPulse",        m_editorConfig.RewardsProblemPulse);
	globalstate.setCustomConfigEntry("NotificationPopups",         m_editorConfig.NotificationPopups);
	globalstate.setCustomConfigEntry("RewardsShowProgress",        m_editorConfig.RewardsShowProgress);
	globalstate.setCustomConfigEntry("RewardsCounterTick",         m_editorConfig.RewardsCounterTick);
	globalstate.setCustomConfigEntry("RewardsStreakTooltip",       m_editorConfig.RewardsStreakTooltip);
	globalstate.setCustomConfigEntry("EditorSoundsMuted",          m_editorConfig.EditorSoundsMuted);
	globalstate.setCustomConfigEntry("BloomEnabled",               m_editorConfig.BloomEnabled);
	globalstate.setCustomConfigEntry("BloomThreshold",             m_editorConfig.BloomThreshold);
	globalstate.setCustomConfigEntry("BloomIntensity",             m_editorConfig.BloomIntensity);
	globalstate.setCustomConfigEntry("SSAOEnabled",                m_editorConfig.SSAOEnabled);
	globalstate.setCustomConfigEntry("SSAORadius",                 m_editorConfig.SSAORadius);
	globalstate.setCustomConfigEntry("SSAOIntensity",              m_editorConfig.SSAOIntensity);
	globalstate.setCustomConfigEntry("SSAOMethod",                 m_editorConfig.SSAOMethod);
	globalstate.setCustomConfigEntry("DoFEnabled",                 m_editorConfig.DoFEnabled);
	globalstate.setCustomConfigEntry("DoFFocusDistance",           m_editorConfig.DoFFocusDistance);
	globalstate.setCustomConfigEntry("DoFFocusRange",              m_editorConfig.DoFFocusRange);
	globalstate.setCustomConfigEntry("DoFAperture",                m_editorConfig.DoFAperture);
	globalstate.setCustomConfigEntry("MotionBlurEnabled",          m_editorConfig.MotionBlurEnabled);
	globalstate.setCustomConfigEntry("MotionBlurIntensity",        m_editorConfig.MotionBlurIntensity);
	globalstate.setCustomConfigEntry("MotionBlurMax",              m_editorConfig.MotionBlurMax);
	globalstate.setCustomConfigEntry("AntiAliasing",              m_editorConfig.AntiAliasing);
	globalstate.setCustomConfigEntry("AASharpness",               m_editorConfig.AASharpness);
	globalstate.setCustomConfigEntry("RenderScale",               m_editorConfig.RenderScale);
	globalstate.setCustomConfigEntry("FrameGeneration",           m_editorConfig.FrameGeneration);
	globalstate.setCustomConfigEntry("FrameGenerationDynamic",    m_editorConfig.FrameGenerationDynamic);
	globalstate.setCustomConfigEntry("SpecularAA",                m_editorConfig.SpecularAA);
	globalstate.setCustomConfigEntry("SpecularAAStrength",        m_editorConfig.SpecularAAStrength);
	globalstate.setCustomConfigEntry("GpuParticles",              m_editorConfig.GpuParticles);
	globalstate.setCustomConfigEntry("ParticleDensity",           m_editorConfig.ParticleDensity);
	globalstate.setCustomConfigEntry("WeatherSoundInEditor",      m_editorConfig.WeatherSoundInEditor);
	globalstate.setCustomConfigEntry("GlobalIlluminationEnabled", m_editorConfig.GlobalIlluminationEnabled);
	globalstate.setCustomConfigEntry("GIIndirectIntensity",       m_editorConfig.GIIndirectIntensity);
	globalstate.setCustomConfigEntry("GILightRadius",             m_editorConfig.GILightRadius);
	globalstate.setCustomConfigEntry("GIShadowQuality",           m_editorConfig.GIShadowQuality);
	globalstate.setCustomConfigEntry("GIReflectionsEnabled",      m_editorConfig.GIReflectionsEnabled);
	globalstate.setCustomConfigEntry("GIReflIntensity",           m_editorConfig.GIReflIntensity);
	globalstate.setCustomConfigEntry("GIReflMaxRoughness",        m_editorConfig.GIReflMaxRoughness);
	globalstate.setCustomConfigEntry("GIReflBlur",                m_editorConfig.GIReflBlur);
	globalstate.setCustomConfigEntry("GIReflQuality",             m_editorConfig.GIReflQuality);
	globalstate.setCustomConfigEntry("GIReflBounces",             m_editorConfig.GIReflBounces);
	globalstate.setCustomConfigEntry("TextureQuality",            m_editorConfig.TextureQuality);
	globalstate.setCustomConfigEntry("MaterialQuality",           m_editorConfig.MaterialQuality);
	globalstate.setCustomConfigEntry("RenderPath",                m_editorConfig.RenderPath);
	globalstate.setCustomConfigEntry("OcclusionCulling",          m_editorConfig.OcclusionCulling);
	globalstate.setCustomConfigEntry("RuntimeVirtualTextures",    m_editorConfig.RuntimeVirtualTextures);
	globalstate.setCustomConfigEntry("SSREnabled",                m_editorConfig.SSREnabled);
	globalstate.setCustomConfigEntry("SSRIntensity",              m_editorConfig.SSRIntensity);
	globalstate.setCustomConfigEntry("SSRQuality",                m_editorConfig.SSRQuality);
	globalstate.setCustomConfigEntry("SSRMaxRoughness",           m_editorConfig.SSRMaxRoughness);
	globalstate.setCustomConfigEntry("QuickSettingsFavorites",     m_editorConfig.QuickSettingsFavorites);
	// The graph views that have not been written yet (a pan just before quitting).
	{
		AppContext ctx = makeContext();
		EditorUI::flushGraphViews(ctx, /*write=*/false);
	}
	globalstate.writeConfig();
}

bool EditorApplication::OnEvent(const SDL_Event& event)
{
#ifdef HE_IMGUI_ENABLED
	if (!m_imguiReady) return false;

	// Forward every SDL event to the active ImGui platform backend.
	// ImGui_ImplSDL3_ProcessEvent returns true when ImGui wants to own the event.
	bool consumed = false;

	switch (m_backend)
	{
	case HE::RendererBackend::OpenGL:
	case HE::RendererBackend::Vulkan:
	case HE::RendererBackend::Metal:
		// SDL3 platform backend handles keyboard, mouse, window, touch.
		consumed = ImGui_ImplSDL3_ProcessEvent(&event);
		break;
#ifdef _WIN32
	case HE::RendererBackend::D3D11:
	case HE::RendererBackend::D3D12:
		// Win32 platform backend only handles Win32 messages via WndProc.
		// We still forward SDL events for mouse/keyboard via SDL3 backend,
		// but for D3D+Win32 the ImGui_ImplWin32 path already intercepts
		// Win32 messages; ImGui_ImplSDL3_ProcessEvent handles the rest.
		consumed = ImGui_ImplSDL3_ProcessEvent(&event);
		break;
#endif
	default:
		break;
	}

	// Forward OS window focus changes to the GameInstance (fires
	// OnWindowFocusChanged only while play mode is running).
	// The play session's Lua/Python scripts hear it too (PlatformEvents).
	if (event.type == SDL_EVENT_WINDOW_FOCUS_GAINED || event.type == SDL_EVENT_WINDOW_FOCUS_LOST)
	{
		const bool focused = event.type == SDL_EVENT_WINDOW_FOCUS_GAINED;
		if (m_gameInstance.setWindowFocus(focused))
			PlatformEvents::focusChanged(focused, m_scriptContext.get(), &m_scriptInstances);
	}

	// ── A file dragged onto the live preview (docs/he-apps-plan.md B7) ───────
	// The same gesture the packaged application takes, aimed at the panel: the
	// drop arrives in the window's own points and the widgets live in
	// render-target pixels, so it is turned around by the rectangle the viewport
	// panel reported. Only inside the image — a file dropped on the Outliner is
	// not a file dropped on the application.
	if (event.type == SDL_EVENT_DROP_BEGIN || event.type == SDL_EVENT_DROP_POSITION ||
	    event.type == SDL_EVENT_DROP_FILE  || event.type == SDL_EVENT_DROP_COMPLETE)
	{
		const bool live = m_editorWorld &&
			(m_isPlaying || m_projectManager.currentProject().appProject) &&
			m_uiViewportW > 0.0f && m_uiViewportH > 0.0f &&
			m_uiPanelWindow != 0 && event.drop.windowID == m_uiPanelWindow;
		if (event.type != SDL_EVENT_DROP_COMPLETE)
		{
			m_dropX = (event.drop.x - m_uiPanelX) * m_uiPanelScaleX;
			m_dropY = (event.drop.y - m_uiPanelY) * m_uiPanelScaleY;
			m_dropInPreview = live &&
				m_dropX >= 0.0f && m_dropX <= m_uiViewportW &&
				m_dropY >= 0.0f && m_dropY <= m_uiViewportH;
		}
		if (live)
		{
			WidgetManager& wm = m_editorWorld->widgets();
			switch (event.type)
			{
			case SDL_EVENT_DROP_BEGIN:
				m_dropPaths.clear();
				break;
			case SDL_EVENT_DROP_POSITION:
				wm.dropHover(m_uiViewportW, m_uiViewportH, m_dropX, m_dropY,
				             m_dropInPreview);
				break;
			case SDL_EVENT_DROP_FILE:
				if (event.drop.data) m_dropPaths.emplace_back(event.drop.data);
				break;
			default:   // SDL_EVENT_DROP_COMPLETE
				if (m_dropInPreview)
				{
					// The drop is the permission, the same way picking a file in
					// a dialog is — see the twin in GameApplication. Only for a
					// drop that actually reached the application: a file let go
					// over the Outliner was never handed to it.
					for (const std::string& p : m_dropPaths) HE::impl::fs::grantPath(p);
					wm.processDrop(m_uiViewportW, m_uiViewportH, m_dropX, m_dropY,
					               m_dropPaths);
				}
				else
					wm.dropHover(m_uiViewportW, m_uiViewportH, 0.0f, 0.0f, false);
				m_dropPaths.clear();
				m_dropInPreview = false;
				break;
			}
			// Only a drop that landed IN the preview is answered here; one that
			// missed it stays available to whatever the editor grows next.
			if (m_dropInPreview || event.type == SDL_EVENT_DROP_BEGIN) return true;
		}
	}

	// ── A picture let go over the Planner's whiteboard ──────────────────────
	// It becomes a card there (PlannerBoardView.h); only a picture over the drawn canvas, so a
	// project dropped anywhere else is still opened below.
	if (event.type == SDL_EVENT_DROP_FILE && event.drop.data && event.drop.windowID != 0 &&
	    PlannerBoardView::wantsFileDrop(event.drop.data, event.drop.x, event.drop.y))
	{
		PlannerBoardView::dropFile(event.drop.data, event.drop.x, event.drop.y);
		return true;
	}

	// ── A project handed over by the system (ProjectLaunchOpen.h) ────────────
	// macOS opens a document by event, also in an editor that is already
	// running, and SDL delivers it as a DROP_FILE with no window (windowID 0).
	// A .heproj dropped onto the editor window outside the live preview (which
	// answered above) means the same thing. Only posted here: the Hub or the
	// editor takes it on the next frame through its own Open, the editor's with
	// the unsaved-changes prompt. A window drop of any other file stays silent —
	// it was aimed at the preview or at nothing; an OS open of one is logged.
	if (event.type == SDL_EVENT_DROP_FILE && event.drop.data)
	{
		const bool fromSystem = event.drop.windowID == 0;
		std::error_code ec;
		const ProjectLaunchOpen::ParsedPath p =
			ProjectLaunchOpen::parse(event.drop.data, std::filesystem::current_path(ec));
		if (fromSystem || p.error != ProjectLaunchOpen::PathError::WrongExtension)
		{
			if (!p.ok())
				HE_LOG_WARN(Editor, "EditorApplication: '%s' %s — not opened",
				            event.drop.data, ProjectLaunchOpen::describe(p.error));
			else if (!ProjectLaunchOpen::post(p.path))
				HE_LOG_WARN(Editor, "EditorApplication: '%s' not opened — another project is "
				                    "already waiting to open, one at a time", p.path.c_str());
			return true;
		}
	}

	// A focused selectable label (PIE) takes only the keys that select and copy.
	// The packaged game's twin says why this is its own block and not a wider
	// version of the one below.
	if (m_isPlaying && m_editorWorld && m_editorWorld->widgets().isSelectingText() &&
	    event.type == SDL_EVENT_KEY_DOWN)
	{
		WidgetManager& wm = m_editorWorld->widgets();
		using TE = WidgetManager::TextEdit;
		const bool shift = (event.key.mod & SDL_KMOD_SHIFT) != 0;
		const bool ctrl  = (event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;
		const bool alt   = (event.key.mod & SDL_KMOD_ALT) != 0;
		switch (event.key.key)
		{
		case SDLK_LEFT:
			wm.editFocusedText((ctrl || alt) ? TE::WordLeft : TE::Left, shift);  return true;
		case SDLK_RIGHT:
			wm.editFocusedText((ctrl || alt) ? TE::WordRight : TE::Right, shift); return true;
		case SDLK_HOME: wm.editFocusedText(TE::Home, shift); return true;
		case SDLK_END:  wm.editFocusedText(TE::End,  shift); return true;
		case SDLK_UP:   wm.editFocusedText(TE::Up,   shift); return true;
		case SDLK_DOWN: wm.editFocusedText(TE::Down, shift); return true;
		case SDLK_A: if (ctrl) { wm.editFocusedText(TE::SelectAll, false); return true; } break;
		case SDLK_C:
			if (ctrl)
			{
				const std::string sel = wm.focusedSelection();
				if (!sel.empty()) SDL_SetClipboardText(sel.c_str());
				return true;
			}
			break;
		default: break;
		}
	}

	// A focused in-game text field (PIE) owns the keyboard: route text + edit keys
	// to the widget. Checked before Esc so typing works, but Esc still releases.
	if (m_isPlaying && m_editorWorld && m_editorWorld->widgets().isEditingText())
	{
		if (event.type == SDL_EVENT_TEXT_INPUT)
		{
			m_editorWorld->widgets().inputText(event.text.text);
			return true;
		}
		// The in-progress composition of an input method — see the packaged
		// game's twin for what it is and why an empty string ends it.
		if (event.type == SDL_EVENT_TEXT_EDITING)
		{
			m_editorWorld->widgets().inputComposition(event.edit.text ? event.edit.text : "",
			                                          event.edit.start);
			return true;
		}
		if (event.type == SDL_EVENT_KEY_DOWN)
		{
			// The same editing grammar the packaged game routes (see
			// GameApplication): caret keys, shift to select, clipboard.
			WidgetManager& wm = m_editorWorld->widgets();
			using TE = WidgetManager::TextEdit;
			const bool shift = (event.key.mod & SDL_KMOD_SHIFT) != 0;
			const bool ctrl  = (event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;
			const bool alt   = (event.key.mod & SDL_KMOD_ALT) != 0;
			switch (event.key.key)
			{
			// Word-wise variants first: Ctrl (Cmd on a Mac) and Alt both mean
			// "by word" for the arrows and Backspace, which is what the two
			// platform conventions expect and neither is wrong here.
			case SDLK_BACKSPACE:
				if (ctrl || alt) { wm.editFocusedText(TE::DeleteWordLeft, false); return true; }
				wm.inputBackspace(); return true;
			case SDLK_DELETE:    wm.editFocusedText(TE::Delete, false); return true;
			case SDLK_LEFT:
				wm.editFocusedText((ctrl || alt) ? TE::WordLeft : TE::Left, shift);
				return true;
			case SDLK_RIGHT:
				wm.editFocusedText((ctrl || alt) ? TE::WordRight : TE::Right, shift);
				return true;
			case SDLK_HOME:      wm.editFocusedText(TE::Home,  shift);  return true;
			case SDLK_END:       wm.editFocusedText(TE::End,   shift);  return true;
			// Only a multiline field answers these; in a single-line one they do
			// nothing and the key is still swallowed, because a focused text
			// field owns the arrow keys either way.
			case SDLK_UP:        wm.editFocusedText(TE::Up,    shift);  return true;
			case SDLK_DOWN:      wm.editFocusedText(TE::Down,  shift);  return true;
			case SDLK_RETURN:
			case SDLK_KP_ENTER:  wm.inputSubmit(); return true;
			case SDLK_A: if (ctrl) { wm.editFocusedText(TE::SelectAll, false); return true; } break;
			case SDLK_Z:
				// Ctrl+Z takes back, Ctrl+Shift+Z puts back — the chord every
				// platform agrees on. Ctrl+Y is the Windows spelling of redo and
				// is bound below for the people who reach for it.
				if (ctrl)
				{
					if (shift) wm.redoFocusedText(); else wm.undoFocusedText();
					return true;
				}
				break;
			case SDLK_Y: if (ctrl) { wm.redoFocusedText(); return true; } break;
			case SDLK_C:
				if (ctrl)
				{
					const std::string sel = wm.focusedSelection();
					if (!sel.empty()) SDL_SetClipboardText(sel.c_str());
					return true;
				}
				break;
			case SDLK_X:
				if (ctrl)
				{
					const std::string sel = wm.focusedSelection();
					if (!sel.empty()) { SDL_SetClipboardText(sel.c_str()); wm.deleteFocusedSelection(); }
					return true;
				}
				break;
			case SDLK_V:
				if (ctrl)
				{
					if (char* clip = SDL_GetClipboardText())
					{ wm.inputText(clip); SDL_free(clip); }
					return true;
				}
				break;
			default: break;
			}
			if (event.key.key != SDLK_ESCAPE) return true; // swallow other keys while typing
		}
	}

	// Esc while a rebind listens cancels THAT, ahead of the capture toggle below —
	// which consumes the key, so the capture's own Escape check never sees it.
	// Same order as the packaged game.
	if (m_isPlaying && event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat
	    && event.key.key == SDLK_ESCAPE && HE::impl::input::isRebinding())
	{
		HE::impl::input::rebindCancel();
		return true;
	}

	// Esc toggles the play-mode mouse capture (like the packaged game): release it to
	// click the editor UI (e.g. Stop), press again to resume mouse-look. Only in PIE.
	if (m_isPlaying && event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat
	    && event.key.key == SDLK_ESCAPE)
	{
		// …but leaving a text field comes first, exactly as in the packaged
		// game: Escape out of a search box means "stop typing", and the focus
		// stays where it is so Tab carries on through the form.
		if (m_editorWorld && m_editorWorld->widgets().stopEditingText()) return true;
		setPlayMouseCaptured(!m_playMouseCaptured);
		return true;
	}

	// While PIE owns the mouse, the game owns the keyboard too. Without this,
	// NavEnableKeyboard keeps io.WantCaptureKeyboard true whenever any ImGui window
	// is focused, so the tail of this function would consume every key event before
	// it ever reaches the engine Input — WASD in play mode would be dead. Esc (above)
	// is the one key the editor keeps for itself. Key-UPs pass whenever playing (even
	// while released): a key held across the Esc toggle must still deliver its release,
	// or Input would keep it "down" forever and the camera would drift on re-capture.
	if (m_isPlaying &&
	    (event.type == SDL_EVENT_KEY_UP ||
	     (m_playMouseCaptured && (event.type == SDL_EVENT_KEY_DOWN ||
	                              event.type == SDL_EVENT_TEXT_INPUT))))
		return false;

	// ── Unsaved-changes guard for OS-level close (window X / Cmd+Q / app quit) ──
	// Window::PollEvents() has already flagged the window to close this frame; if
	// there is anything unsaved, veto that here and ask the UI to raise the
	// save-prompt instead (EditorUI turns m_exitRequested into a guarded Quit). The
	// prompt's "quit" path then exits cleanly through Application::Quit(). Skipped
	// in headless-dump mode, when no project is loaded, or when nothing is dirty
	// (let it close normally). For window-close events we only react to the *main*
	// window — ImGui's secondary viewport windows manage their own close.
	//
	// "Anything unsaved" is deliberately BOTH tests: an asset tab (material / UI
	// widget / particle / animator state machine …) keeps its edits in per-panel
	// state and does not bump the world undo revision, so the scene-revision test
	// alone let a clean-scene + dirty-graph session quit without any prompt — on
	// macOS ⌘Q is the only quit path, so those edits were simply gone.
	const bool osCloseRequest =
		event.type == SDL_EVENT_QUIT ||
		(event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && window() &&
		 event.window.windowID == SDL_GetWindowID(window()->GetNativeWindow()));
	if (osCloseRequest && m_dumpPath.empty() && m_projectLoaded)
	{
		const bool sceneDirty = sceneHasUnsavedChanges();
		// Panel-driven, not m_tabs-driven: a dirty tab the user CLOSED keeps its
		// panel state but is gone from m_tabs, so walking m_tabs would let those
		// edits be thrown away silently.
		const bool tabsDirty = !EditorUI::unsavedAssetPaths().empty();
		if (sceneDirty || tabsDirty)
		{
			if (window()) window()->CancelClose();
			m_exitRequested = true;
			return true; // consume — defer the quit until the user resolves the prompt
		}
	}

	// Only truly consume the event if ImGui wants *exclusive* input —
	// i.e. keyboard events when a text field is focused, or mouse events
	// when the cursor is over an ImGui window. This way engine hotkeys
	// still work when the mouse is over the viewport.
	const ImGuiIO& io = ImGui::GetIO();
	if (consumed)
	{
		if (event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP ||
			event.type == SDL_EVENT_TEXT_INPUT)
			return io.WantCaptureKeyboard;

		if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN || event.type == SDL_EVENT_MOUSE_BUTTON_UP ||
			event.type == SDL_EVENT_MOUSE_MOTION        || event.type == SDL_EVENT_MOUSE_WHEEL)
			return io.WantCaptureMouse;
	}
#endif // HE_IMGUI_ENABLED
	return false;
}
