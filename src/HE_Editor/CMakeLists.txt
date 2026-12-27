set(IMGUI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/vendor/imgui)

# ImGui has no CMakeLists — build it as a static lib, editor-only.
# To enable: clone https://github.com/ocornut/imgui (docking branch) and
# copy the root .cpp/.h files plus the backends/ subfolder into
# src/HE_Editor/vendor/imgui/
set(HE_IMGUI_AVAILABLE FALSE)
if(EXISTS "${IMGUI_DIR}/imgui.cpp")
	set(HE_IMGUI_AVAILABLE TRUE)

	set(IMGUI_SOURCES
		${IMGUI_DIR}/imgui.cpp
		${IMGUI_DIR}/imgui_draw.cpp
		${IMGUI_DIR}/imgui_tables.cpp
		${IMGUI_DIR}/imgui_widgets.cpp
		${IMGUI_DIR}/imgui_demo.cpp
		${IMGUI_DIR}/misc/cpp/imgui_stdlib.cpp
		${IMGUI_DIR}/backends/imgui_impl_sdl3.cpp
		${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp
	)

	# ── Windows-only backends (D3D11 / D3D12 / Vulkan / Win32) ──────────────
	if(WIN32)
		list(APPEND IMGUI_SOURCES
			${IMGUI_DIR}/backends/imgui_impl_win32.cpp
			${IMGUI_DIR}/backends/imgui_impl_dx11.cpp
			${IMGUI_DIR}/backends/imgui_impl_dx12.cpp
		)
	endif()

	# ── Vulkan backend ────────────────────────────────────────────────────────
	# Gated on HE_VULKAN_ENABLED (CACHE INTERNAL, set by src/HE_Rendering), not on
	# Vulkan_FOUND: find_package's result is directory-local to HE_Rendering and
	# empty here, so with distro packages (libvulkan-dev, no VULKAN_SDK — the
	# lavapipe CI job) RendererVulkan was linked but the ImGui bridge left out.
	if(HE_VULKAN_ENABLED)
		list(APPEND IMGUI_SOURCES
			${IMGUI_DIR}/backends/imgui_impl_vulkan.cpp
		)
		set(HE_IMGUI_VULKAN TRUE)
	else()
		set(HE_IMGUI_VULKAN FALSE)
	endif()

	# ── Metal backend (macOS) ─────────────────────────────────────────────────
	if(APPLE)
		list(APPEND IMGUI_SOURCES
			${IMGUI_DIR}/backends/imgui_impl_metal.mm
		)
		# imgui_impl_metal requires ARC
		set_source_files_properties(${IMGUI_DIR}/backends/imgui_impl_metal.mm
			PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
	endif()

	# ImGuizmo (vendored) — gizmo widgets on top of ImGui
	list(APPEND IMGUI_SOURCES
		${CMAKE_CURRENT_SOURCE_DIR}/vendor/imguizmo/ImGuizmo.cpp
	)

	# ImGuiColorTextEdit (vendored, MIT) — syntax-highlighting code editor for the
	# script code-editor tab. Uses std::regex (patched from the fork's boost::regex).
	list(APPEND IMGUI_SOURCES
		${CMAKE_CURRENT_SOURCE_DIR}/vendor/ImGuiColorTextEdit/TextEditor.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/vendor/ImGuiColorTextEdit/LanguageDefinitions.cpp
	)

	add_library(imgui_editor STATIC ${IMGUI_SOURCES} "EditorUI.h")

	target_include_directories(imgui_editor PUBLIC
		${IMGUI_DIR}
		${IMGUI_DIR}/backends
		${CMAKE_CURRENT_SOURCE_DIR}/vendor/imguizmo
		${CMAKE_CURRENT_SOURCE_DIR}/vendor/ImGuiColorTextEdit
	)
	target_link_libraries(imgui_editor PRIVATE SDL3::SDL3)

	if(WIN32)
		target_link_libraries(imgui_editor PRIVATE d3d11 d3d12 dxgi)
	endif()

	if(APPLE)
		target_link_libraries(imgui_editor PRIVATE
			"-framework Metal" "-framework QuartzCore" "-framework Foundation")
		target_compile_definitions(imgui_editor PUBLIC HE_IMGUI_METAL_ENABLED)
	endif()

	if(HE_IMGUI_VULKAN)
		# Same SDK layout split as src/HE_Rendering/CMakeLists.txt.
		# macOS: cmake/HEMoltenVK.cmake presets Vulkan_INCLUDE_DIR/Vulkan_LIBRARY (cache).
		if(NOT APPLE AND DEFINED ENV{VULKAN_SDK})
			set(Vulkan_INCLUDE_DIR "$ENV{VULKAN_SDK}/Include")
			if(WIN32)
				set(Vulkan_LIBRARY "$ENV{VULKAN_SDK}/Lib/vulkan-1.lib")
			else()
				set(Vulkan_LIBRARY "$ENV{VULKAN_SDK}/lib/libvulkan.so")
			endif()
		endif()
		find_package(Vulkan REQUIRED)
		target_include_directories(imgui_editor PUBLIC ${Vulkan_INCLUDE_DIRS})
		target_link_libraries(imgui_editor PRIVATE Vulkan::Vulkan)
		target_compile_definitions(imgui_editor PUBLIC HE_IMGUI_VULKAN_ENABLED)
	endif()

	message(STATUS "HorizonEditor: Dear ImGui found — building with HE_IMGUI_ENABLED")
else()
	message(STATUS "HorizonEditor: Dear ImGui not found in vendor/ — skipping editor build")
	return()
endif()

add_executable(HorizonEditor WIN32
	main.cpp
	EditorApplication.cpp
	DumpGroundWitnesses.cpp
	EditorUndo.cpp
	EditorSelection.cpp
	EditorRewards.cpp
	EditorMarquee.cpp
	EditorTabs.cpp
	AssetIdentity.cpp
	EditorMultiEdit.cpp
	OutlinerFilter.cpp
	EditorCommands.cpp
	# The local listener external MCP clients talk to, and the closed list of
	# what they may ask for. Both are ImGui- and EditorApplication-free, so the
	# handshake is covered over a real socket in the test binary.
	McpBridge.cpp
	McpToolRegistry.cpp
	# Finding the claude CLI and building the `claude mcp add` command line. Also
	# ImGui-free, and for the same reason: what the button will run is decided
	# here and checked in the test binary, so the panel is left with the parts
	# that genuinely need a window.
	McpClientSetup.cpp
	# And the check that the registration actually works: running `claude mcp get`
	# and reading its answer. ImGui-free for the third time and the same reason —
	# a Tool Status row that claims a working connection is worth nothing unless
	# what it claims can be held to a synthetic CLI answer in a test.
	McpClaudeProbe.cpp
	# The tools that place and move objects. Separate from the registry because
	# they are the first ones with a scene behind them: everything here goes
	# through EditorCommands rather than touching the world.
	McpToolsEntity.cpp
	# The HorizonCode authoring tools. Same shape one layer over: they take the
	# documents as hooks and apply every item through the CollabDocSync adapter,
	# so nothing here writes into a graph by hand either.
	McpToolsHc.cpp
	# The engine's own API as tools, generated from HE::impl::registry() rather
	# than written out — the sixth reader of that table after Lua, Python, the
	# add menu, the node reference and the palette.
	McpToolsApi.cpp
	# The asset tools: resolve, list, create, delete, move. No gateway underneath
	# them because the editor has no undo for an asset operation either — the
	# checks a human gets from the Content Browser are asked through hooks, and
	# the create path shares the panel's stub writer rather than copying it.
	McpToolsAsset.cpp
	# Save, create, open. The half without which everything the entity tools do
	# dies with the session — and the one place a guard had to be replicated by
	# hand rather than reused, because a client cannot answer a save prompt.
	McpToolsScene.cpp
	# The landscape, which is the one component the generic entity tools cannot
	# usefully address: its payload is two base64 blobs, and base64 is not an
	# interface. Speaks world positions and brushes instead, over the same
	# TerrainSculpt/TerrainPaint maths the editor's own Landscape mode uses.
	McpToolsTerrain.cpp
	# The element tree of a UI Widget asset — the other content whose whole
	# payload is one opaque string the asset tools can only move around. Speaks
	# element ids, parents, sibling order, anchor presets and properties BY NAME
	# out of the same table the Designer's details panel draws.
	McpToolsWidget.cpp
	# Which asset an MCP client is working on (McpAssetClaims.h) and asset_finish.
	McpToolsClaim.cpp
	# The two input asset types, which are one JSON string each — so the asset
	# tools can make the files and cannot put a key in them. Every name goes
	# through the tables the RUNTIME parses with, because the runtime skips one it
	# cannot read without a word: a misspelled key is a binding that sits in the
	# file, shows in the editor and does nothing in the game.
	McpToolsInput.cpp
	# Materials, where the trap is not the payload but WHICH of two places a
	# parameter's value lives in: the graph's Param node on a master (the panel
	# rebuilds the block from it on every edit) and the override list on an
	# instance (the next sync re-derives everything that is not in it).
	McpToolsMaterial.cpp
	# Prefabs, the editor's only unit of reuse — and the one asset type
	# asset_create refuses to make, because a prefab file without a subtree in it
	# is an empty file rather than an empty prefab.
	McpToolsPrefab.cpp
	# A project's own Struct/Enum types — the definitions every other frontend
	# then speaks (HorizonCode pins, Lua tables, the generated C++ header,
	# savegame fields). asset_create makes the file; without these it stays an
	# empty definition nothing can be built on.
	McpToolsType.cpp
	# An emitter's values. A Particle System asset is a node graph, so what looks
	# like a field ("Emit Rate") is a Const node wired to one of the Emitter
	# Output's pins — these tools speak the pin names and keep the wiring to
	# themselves.
	McpToolsParticle.cpp
	# The animation assets: the state machine (states, transitions, parameters)
	# and the blend space a state can pose from instead of a clip. The rename
	# fix-up the panel does by hand lives in here too.
	McpToolsAnimator.cpp
	# A clip is imported, but the events on its timeline are not: the notify lane
	# and the root-motion switch are authored in the Skeletal Mesh Editor and live
	# in a chunk of their own, so that half is editable from outside too.
	McpToolsClip.cpp
	# A cutscene: sequence_info / sequence_write, the whole Sequence as one
	# document in the tool vocabulary (entity uuids, asset paths, names).
	McpToolsSequence.cpp
	# Making the project run: Build ▸ Export Project and Build ▸ Build and Reload
	# Game Logic, plus the reading of the window both of them report into. The
	# only asynchronous family here — both tools answer "started", and the
	# verdict, the steps and the log come back from project_build_status.
	McpToolsBuild.cpp
	# The knobs, over two scopes: the .heproj manifest (permissions, fonts,
	# startup scene, collision layers) and this editor's own preferences. One
	# pair of tools for both, because that is how the editor presents them —
	# there is no project settings surface, so the project pages live in
	# Preferences next to the editor ones.
	McpToolsSettings.cpp
	# A picture of the scene from a camera the client names, through the
	# renderer's still-on-request path (IRenderer::RenderSceneImage). The one
	# tool whose answer is an image block rather than JSON alone.
	McpToolsScreenshot.cpp
	# The collaboration session as tools: its status always, hosting and joining
	# only for a run started with HE_MCP_COLLAB_CONTROL=1 (the two-editor run).
	McpToolsCollab.cpp
	# The task board as tools: list, create, update, assign (team only) and the
	# team's notices, all through the Task Board panel's one writer.
	McpToolsTaskBoard.cpp
	# The Planner as tools (planner_*): databases, rows and pages, through the tab's one workspace.
	McpToolsPlanner.cpp
	PlannerMarkdown.cpp
	# Pages as .docx, dated rows as .ics (the Planner's exports).
	PlannerExport.cpp
	# The clients' cameras in the viewport: a frustum with the connection number
	# (debug lines) and a tag over the frame (ImGui), the presence marker's split.
	McpCameraGizmos.cpp
	# The selection boxes and collider outlines of the viewport's debug block,
	# as plain geometry so the headless dump and the tests draw them too.
	ViewportOverlays.cpp
	# …and the editor half of what those two write: the Preferences settings as a
	# TABLE rather than as a screen. `row("bloom", …)` in EditorSettingsPanel.cpp
	# is documentation only a human looking at a widget can read.
	EditorSettingsCatalog.cpp
	# Several tool calls in one request, dispatched through the registry itself.
	# Registered last; McpToolsBatch.cpp states the partial-success contract.
	McpToolsBatch.cpp
	# The argument readers, the ONE confinement rule and the one content walk that
	# all of the above use. Two copies of a boundary are two boundaries.
	McpToolCommon.cpp
	# What a newborn asset of each type contains. Extracted OUT of the Content
	# Browser's create menu so the panel and the MCP tools write the same file.
	AssetStubWriter.cpp
	EditorCamera.cpp
	CameraBookmarks.cpp
	EditorViewportNav.cpp
	EditorTransformGizmo.cpp
	EditorShortcuts.cpp
	ShortcutsPage.cpp
	HardwarePage.cpp
	ScriptEditorPanel.cpp
	CppClassEditorPanel.cpp
	MaterialEditorPanel.cpp
	UIEditorPanel.cpp
	LevelScriptPanel.cpp
	InputAssetPanel.cpp
	InputMappingModel.cpp
	TypeAssetPanel.cpp
	ThemeAssetPanel.cpp
	BoneMaskPanel.cpp
	CameraShakePanel.cpp
	BlendSpacePanel.cpp
	SequencerPanel.cpp
	SequencerTimeline.cpp
	CinematicPanel.cpp
	CinematicTimeline.cpp
	CinematicPreview.cpp
	SkeletalMeshEditorPanel.cpp
	StaticMeshEditorPanel.cpp
	MeshMaterialSlots.cpp
	ParticleGraphEditorPanel.cpp
	AnimatorStateMachineEditorPanel.cpp
	AudioEditorPanel.cpp
	AudioWaveformView.cpp
	AudioMixView.cpp
	TextureViewerPanel.cpp
	EditorInput.cpp
	ExportDialogPanel.cpp
	GameLogicBuildPanel.cpp
	BuildProgressDialog.cpp
	ContentBrowserPanel.cpp
	NotificationStore.cpp
	NotificationBar.cpp
	NotificationPopups.cpp
	# The Planner's databases and pages (Config/Planner/*): data and files only, no
	# ImGui; it shares TaskBoard's JSON helpers (TaskBoardJson.h).
	Planner.cpp
	PlannerImport.cpp
	PlannerTasks.cpp
	PlannerWorkspace.cpp
	PlannerBoard.cpp
	# ...and the editor tab on top of them (Window > Planner).
	PlannerBoardView.cpp
	PlannerFontText.cpp
	PlannerPanel.cpp
	# The project's to-do list (Config/TaskBoard.json): data and file only, no ImGui.
	TaskBoard.cpp
	# ...its team half: assignees and notices through a team link, no ImGui, no sockets.
	TaskBoardTeam.cpp
	# ...and the panel that shows it (Window ▸ Task Board).
	TaskBoardPanel.cpp
	# ...and its count, next task and tick-off list in the footer.
	TaskBoardFooter.cpp
	InspectorPanel.cpp
	InspectorPrefabKeys.cpp
	TerrainTools.cpp
	LandscapeFarBake.cpp
	# ...and the distant proxies of a split scene's streaming cells, baked the same way (Thema 355 step 6).
	CellProxyBake.cpp
	ClusterDagUpgrade.cpp
	EditorFlythrough.cpp
	LandscapeWorldTools.cpp
	ViewportPanel.cpp
	ViewportActions.cpp
	# The spline tool: what a click, a Delete and a drag do to a SplineComponent
	# (SplineEdit, no ImGui) and the viewport wiring that feeds it (SplineTool).
	SplineEdit.cpp
	SplineTool.cpp
	ViewportToolbar.cpp
	SecondaryViewportPanel.cpp
	EditorToolbar.cpp
	OutlinerPanel.cpp
	ProjectHubPanel.cpp
	ProjectThumbnail.cpp
	ProjectPreflight.cpp
	# A team project's newest version from the team server before it opens (the preflight's first step).
	ProjectTeamGate.cpp
	SceneDiskWatch.cpp
	TutorialPanel.cpp
	TutorialSteps.cpp
	ProfilerPanel.cpp
	ProfilerWidgets.cpp
	StreamingDebugView.cpp
	PlayCellStreaming.cpp
	ConsolePanel.cpp
	ConsoleView.cpp
	EnvironmentPanel.cpp
	EditorSettingsPanel.cpp
	ProjectSettingsPanel.cpp
	AppMetadataRows.cpp
	ToolSetupDialog.cpp
	GitMissingDialog.cpp
	GitCloneDialog.cpp
	GitCloneView.cpp
	GitHubSignIn.cpp
	GitHubSignInView.cpp
	ProjectLaunchOpen.cpp
	HeprojRegistration.cpp
	ReportIssueDialog.cpp
	SelfUpdateDialog.cpp
	EditorDockState.cpp
	EditorGraphics.cpp
	GitController.cpp
	SourceControlPanel.cpp
	PlayReportPanel.cpp
	AudioMixerPanel.cpp
	UndoHistoryPanel.cpp
	StampHeightmap.cpp
	StampHeightmapPanel.cpp
	HcEditorUtil.cpp
	HcFallbackReport.cpp
	ExportSdkBuild.cpp
	ExportSdkGateUi.cpp
	HcExecTrace.cpp
	HcWatch.cpp
	HcWatchPanel.cpp
	HcRename.cpp
	HcPull.cpp
	HcPullUi.cpp
	HcPullUiBind.cpp
	HcExtract.cpp
	HcExtractUi.cpp
	HcExtractUiBind.cpp
	HcRenameSweep.cpp
	HcRenameDialog.cpp
	HcGraphClipboard.cpp
	HcGraphHost.cpp
	HcGraphShortcuts.cpp
	GraphEditor.cpp
	PreviewPick.cpp
	ViewportPick.cpp
	CollabActivityBar.cpp
	CollabController.cpp
	CollabDocSync.cpp
	CollabPanel.cpp
	CollabPresenceBar.cpp
	CollabUndo.cpp
	TeamController.cpp
	TeamSyncController.cpp
	TeamSyncView.cpp
	TeamView.cpp
	EngineContentSyncBar.cpp
	McpStatusBar.cpp
	EngineContentPublishDialog.cpp
	EditorAssetTypeCache.cpp
	AssetThumbnailCache.cpp
	SceneAutosave.cpp
	SceneRecoveryDialog.cpp
	AssetAutosave.cpp
	AssetRecoveryDialog.cpp
	AutoLodDialog.cpp
	TextureColourSpaceDialog.cpp
	EditorPanelState.cpp
	EditorWidgets.cpp
	EditorRowWidgets.cpp
	EditorTheme.cpp
	stb_image_impl.cpp
	DocsLibrary.cpp
	DocsPanel.cpp
	EditorHelp.cpp
	HcNodeDocs.cpp
	HcNodeReference.cpp
	EditorReference.cpp
	# The guides — the third generated part of the manual. One file per content
	# track under Guides/, so four sets of pages can be written without ever
	# touching the same translation unit.
	EditorGuides.cpp
	Guides/GuidesFirstSteps.cpp
	Guides/GuidesCharacter.cpp
	Guides/GuidesWorld.cpp
	Guides/GuidesShipping.cpp
	PanelSpotlight.cpp
	# The test harness's CPU rasteriser for ImGui draw data — the editor uses it
	# for its witnesses (EditorUiShot.cpp): HE_DUMP_TUTORIALUI, which pictures
	# the tour card in the running editor, and the HE_DUMP_UI trigger shots.
	# Plain C++ over imgui.h.
	EditorUiShot.cpp
	${CMAKE_SOURCE_DIR}/tests/ImGuiSoftwareRaster.cpp
 "EditorUI.h" "EditorUI.cpp" "ScriptEditorPanel.h" "MaterialEditorPanel.h" "LevelScriptPanel.h" "GameInstancePanel.h" "HorizonCodeClassPanel.h" "HcEditorUtil.h" "HcGraphClipboard.h" "HcGraphHost.h" "SkeletalMeshEditorPanel.h" "StaticMeshEditorPanel.h" "ParticleGraphEditorPanel.h" "AnimatorStateMachineEditorPanel.h" "AudioEditorPanel.h" "AudioWaveformView.h" "AudioMixView.h" "TextureViewerPanel.h" "EditorInput.h" "ExportDialogPanel.h" "BuildProgressDialog.h" "ContentBrowserPanel.h" "InspectorPanel.h" "TerrainTools.h" "ViewportPanel.h" "ViewportToolbar.h" "EditorToolbar.h" "OutlinerPanel.h" "ProjectHubPanel.h" "ProjectPreflight.h" "SceneDiskWatch.h" "SceneFileStamp.h" "TutorialPanel.h" "TutorialSteps.h" "ProfilerPanel.h" "ConsolePanel.h" "ConsoleView.h" "EnvironmentPanel.h" "EditorSettingsPanel.h" "ProjectSettingsPanel.h" "ToolSetupDialog.h" "ReportIssueDialog.h" "SelfUpdateDialog.h" "EditorDockState.h" "PlayReportPanel.h" "AudioMixerPanel.h" "EditorAssetTypeCache.h" "AssetThumbnailCache.h" "EditorPanelState.h" "EditorWidgets.h")

if(APPLE)
	target_sources(HorizonEditor PRIVATE ImGuiMetalBridge.mm ImGuiMetalBridge.h
	                                     MacMenuBar.mm MacMenuBar.h
	                                     EditorSystemMotion.mm EditorSystemMotion.h
	                                     EditorInputMac.mm)
	set_source_files_properties(ImGuiMetalBridge.mm MacMenuBar.mm EditorSystemMotion.mm EditorInputMac.mm
		PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
	target_link_libraries(HorizonEditor PRIVATE "-framework Cocoa")
else()
	# The system's reduce-motion setting (EditorRewards' "Follow System").
	target_sources(HorizonEditor PRIVATE EditorSystemMotion.cpp EditorSystemMotion.h)
endif()

target_include_directories(HorizonEditor PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}
	${CMAKE_CURRENT_SOURCE_DIR}/vendor
	${CMAKE_CURRENT_SOURCE_DIR}/../HE_Rendering/include
	${CMAKE_CURRENT_SOURCE_DIR}/../HE_Rendering/glad/include
	${CMAKE_CURRENT_SOURCE_DIR}/../HE_Tools/src/FileOps
)

if(TARGET he_materialshader)
	# The editor precompiles material shaders for export (needs the cross-compiler).
	set(HE_EDITOR_LINK_MATSHADER he_materialshader he_shadercompiler)
endif()
target_link_libraries(HorizonEditor PRIVATE
	${HE_EDITOR_LINK_MATSHADER}
	HorizonCore
	HorizonNet
	HorizonSourceControl
	HorizonScene
	HorizonRendering
	HorizonTools
	HorizonImporters
	SDL3::SDL3
	glad
)
if(WIN32)
	target_link_libraries(HorizonEditor PRIVATE RendererD3D11 RendererD3D12)
endif()
if(HE_VULKAN_ENABLED)
	target_link_libraries(HorizonEditor PRIVATE RendererVulkan)
	target_compile_definitions(HorizonEditor PRIVATE HE_VULKAN_ENABLED)
endif()
if(APPLE)
	target_link_libraries(HorizonEditor PRIVATE RendererMetal)
endif()

if(TARGET HorizonContentSync)
	# EngineContent SFTP sync (see src/HE_ContentSync). Absent when libssh2 could
	# not be resolved at configure time — HE_HAVE_LIBSSH2 gates every call site
	# in the editor so it still builds and runs without the feature.
	target_link_libraries(HorizonEditor PRIVATE HorizonContentSync)
	target_compile_definitions(HorizonEditor PRIVATE HE_HAVE_LIBSSH2)
endif()

if(TARGET HorizonSelfUpdate)
	# Editor self-update, a SEPARATE account from HorizonContentSync's (see
	# src/HE_SelfUpdate, docs/editor-selfupdate-sftp-design.md). Same libssh2 gate.
	target_link_libraries(HorizonEditor PRIVATE HorizonSelfUpdate)
	target_compile_definitions(HorizonEditor PRIVATE HE_HAVE_LIBSSH2 HE_HAVE_SELFUPDATE)
	# Help ▸ Check for Updates: the session logic (ImGui-free, also in he_tests).
	# SelfUpdateDialog.cpp is compiled either way and turns into stubs, and its
	# menu row disappears, without HE_HAVE_SELFUPDATE.
	target_sources(HorizonEditor PRIVATE EditorSelfUpdate.cpp EditorSelfUpdate.h)
endif()
if(TARGET HorizonUpdater)
	# Not linked — Takeover.cpp copies this executable, standalone, to a temp
	# directory and runs it from there — but it must be as current as the editor
	# it ships beside. src/HE_SelfUpdate/CMakeLists.txt deploys HorizonUpdater
	# via he_deploy_dll on its OWN post-build step (it is added before this
	# directory, so it cannot depend on HorizonEditor from its own side); this is
	# the other half, so `cmake --build . --target HorizonEditor` alone still
	# rebuilds and redeploys it when its sources change.
	add_dependencies(HorizonEditor HorizonUpdater)
endif()

if(HE_IMGUI_AVAILABLE)
	# HE_IMGUI_ENABLED is ONLY defined on HorizonEditor — never on the game or renderer
	target_compile_definitions(HorizonEditor PRIVATE HE_IMGUI_ENABLED)
	target_link_libraries(HorizonEditor PRIVATE imgui_editor)
	target_include_directories(HorizonEditor PRIVATE ${IMGUI_DIR} ${IMGUI_DIR}/backends)
endif()

# HE_EDITOR enables editor-only code paths (e.g. JSON asset I/O in ContentManager).
# Set PRIVATE on HorizonCore so the flag is baked into the DLL's own translation
# units but NOT propagated to consumers (HorizonGame must not see HE_EDITOR).
target_compile_definitions(HorizonEditor PRIVATE HE_EDITOR)
# The About box credits only the upscaler / latency SDKs this build carries (their licences ask for the attribution).
if(HE_HAVE_STREAMLINE)
	target_compile_definitions(HorizonEditor PRIVATE HE_HAVE_STREAMLINE)
endif()
if(HE_HAVE_FSR)
	target_compile_definitions(HorizonEditor PRIVATE HE_HAVE_FSR)
endif()
if(HE_HAVE_XESS)
	target_compile_definitions(HorizonEditor PRIVATE HE_HAVE_XESS)
endif()
if(WIN32 OR HE_VULKAN_ENABLED)
	target_compile_definitions(HorizonEditor PRIVATE HE_HAVE_ANTILAG2)   # D3D11/D3D12 SDK, Vulkan's VK_AMD_anti_lag
endif()
target_compile_definitions(HorizonCore   PRIVATE HE_EDITOR)

# EditorApplication.cpp outgrew the 2^16 COFF sections of a Debug MSVC object
# (fatal error C1128); CI builds Windows in Release only and never saw it.
if(MSVC)
    target_compile_options(HorizonEditor PRIVATE /bigobj)
endif()

# ── Post-build: deploy HorizonEditor.exe + engine DLLs ────────────────────────
if(NOT DEPLOY_EDITOR OR DEPLOY_EDITOR STREQUAL "")
	set(DEPLOY_EDITOR "$<TARGET_FILE_DIR:HorizonEditor>")
endif()

set(EDITOR_DEPS_DIR "${CMAKE_SOURCE_DIR}/EditorDeps")

# Deploy when the editor exe itself changes
add_custom_command(TARGET HorizonEditor POST_BUILD
	COMMAND ${CMAKE_COMMAND} -E make_directory "${DEPLOY_EDITOR}"
	COMMAND ${CMAKE_COMMAND} -E copy_if_different
		$<TARGET_FILE:HorizonEditor>
		"${DEPLOY_EDITOR}"
	COMMAND ${CMAKE_COMMAND} -E copy_if_different
		$<TARGET_FILE:SDL3::SDL3>
		"${DEPLOY_EDITOR}"
	COMMAND ${CMAKE_COMMAND} -E copy_if_different
		$<TARGET_FILE:SDL3::SDL3>
		$<TARGET_FILE_DIR:HorizonEditor>
	COMMAND ${CMAKE_COMMAND} -E copy_if_different
		$<TARGET_FILE:HorizonTools>
		$<TARGET_FILE_DIR:HorizonEditor>
	COMMAND ${CMAKE_COMMAND} -E copy_directory
		"${EDITOR_DEPS_DIR}"
		"$<TARGET_FILE_DIR:HorizonEditor>"
	COMMAND ${CMAKE_COMMAND} -E copy_directory
		"${EDITOR_DEPS_DIR}"
		"${DEPLOY_EDITOR}"
	COMMAND ${CMAKE_COMMAND} -E make_directory
		"$<TARGET_FILE_DIR:HorizonEditor>/Images"
	COMMAND ${CMAKE_COMMAND} -E copy_if_different
		"${EDITOR_DEPS_DIR}/Images/HC_Logo.png"
		"$<TARGET_FILE_DIR:HorizonEditor>/Images/HC_Logo.png"
	# The stdio shim an MCP client actually starts (scripts/he_mcp.py). It goes
	# next to the editor because "Add to Claude" in Preferences ▸ Remote Control
	# writes an ABSOLUTE path to it into Claude's config, and the path it writes
	# is <SDL_GetBasePath()>/he_mcp.py. Not in EditorDeps/, so the copy is
	# spelled out here: the script is source, and the source tree is where it is
	# edited and tested.
	COMMAND ${CMAKE_COMMAND} -E copy_if_different
		"${CMAKE_SOURCE_DIR}/scripts/he_mcp.py"
		"$<TARGET_FILE_DIR:HorizonEditor>/he_mcp.py"
	COMMAND ${CMAKE_COMMAND} -E copy_if_different
		"${CMAKE_SOURCE_DIR}/scripts/he_mcp.py"
		"${DEPLOY_EDITOR}/he_mcp.py"
	# Stamp which configuration filled this deploy. The packagers read it: a Debug
	# editor is ~70x slower to initialise the Metal renderer (83 s vs 1.2 s on an
	# M5) and must never be handed out as a release build by accident. The stamp
	# has to be written here, not read from CMAKE_BUILD_TYPE at package time,
	# because the deploy directory is shared — whichever build ran last owns it.
	COMMAND ${CMAKE_COMMAND}
		-DSTAMP_FILE=${DEPLOY_EDITOR}/.build-type -DBUILD_TYPE=$<CONFIG>
		-P "${CMAKE_SOURCE_DIR}/cmake/write_build_stamp.cmake"
	COMMENT "Deploying HorizonEditor.exe to ${DEPLOY_EDITOR}"
	VERBATIM
)

# ── Optional: bundle cmake next to the editor (ship with the engine) ──────────
# So a user who downloads the editor only needs to install a C++ compiler, not
# cmake. We bundle the very cmake that built the engine (CMAKE_COMMAND): the exe
# plus ONLY the data files it needs at runtime — Modules/ (compiler/platform
# detection, required) and Templates/. Everything else in the data dir (Help/ docs,
# ~11-40 MB; editor/shell completions; unrelated share/ neighbours) is dropped.
# HcCodegen::resolveCmake() then finds <app>/cmake/bin/cmake[.exe] first, falling
# back to a system cmake on PATH. Opt-in — turn it ON for the editor build you
# distribute: -DHE_BUNDLE_CMAKE=ON. Verified a Modules+Templates-only bundle
# configures a C++ project.
option(HE_BUNDLE_CMAKE "Bundle a minimal cmake next to the editor so users only need a C++ compiler" OFF)
if(HE_BUNDLE_CMAKE)
	# CMAKE_ROOT is the running cmake's data dir, located reliably across install layouts
	# (official, Homebrew keg, system package). The bundled cmake finds its data relative
	# to its own exe; preserve CMAKE_ROOT's own dir name (upstream: cmake-<major.minor>;
	# Homebrew: cmake) so the relocated exe finds it with the layout it expects.
	if(EXISTS "${CMAKE_ROOT}/Modules")
		get_filename_component(_cm_dataname "${CMAKE_ROOT}" NAME)
		foreach(_dst "$<TARGET_FILE_DIR:HorizonEditor>" "${DEPLOY_EDITOR}")
			add_custom_command(TARGET HorizonEditor POST_BUILD
				COMMAND ${CMAKE_COMMAND} -E make_directory "${_dst}/cmake/bin"
				COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_COMMAND}" "${_dst}/cmake/bin"
				COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_ROOT}/Modules"
					"${_dst}/cmake/share/${_cm_dataname}/Modules"
				COMMENT "Bundling minimal cmake (exe + Modules) into ${_dst}/cmake"
				VERBATIM)
			# Templates/ ships with upstream + Homebrew cmake but can be absent on some
			# distro-packaged cmake installs (Linux). Copy it only if present so the
			# deploy degrades gracefully instead of failing the POST_BUILD.
			if(EXISTS "${CMAKE_ROOT}/Templates")
				add_custom_command(TARGET HorizonEditor POST_BUILD
					COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_ROOT}/Templates"
						"${_dst}/cmake/share/${_cm_dataname}/Templates"
					COMMENT "Bundling cmake Templates into ${_dst}/cmake"
					VERBATIM)
			endif()
		endforeach()
	else()
		message(WARNING "HE_BUNDLE_CMAKE: CMAKE_ROOT data dir not found (${CMAKE_ROOT}) — cmake will not be bundled")
	endif()
endif()

# A distributed editor needs the Python runtime + the MSVC C++ runtime next to
# it. The Python dependency now comes from the HorizonPython plugin rather than
# from HorizonScene, which no longer links CPython at all — but the editor still
# gets it unconditionally, because unlike a shipped game it cannot know which
# language the next project it opens is written in.
he_bundle_python(HorizonEditor "${DEPLOY_EDITOR}")
he_bundle_crt(HorizonEditor "${DEPLOY_EDITOR}")

# Bundle the game runtime INTO the editor package (<editor>/Game) so exporting a game
# works from a downloaded editor: the exporter's findRuntimeBundle() looks for
# <editorBaseDir>/Game/HorizonGame[.exe]. HorizonEditor depends on HorizonGame
# (add_dependencies in the root CMakeLists), so DEPLOY_GAME is fully populated (exe +
# engine DLLs + SDL3 + Python + CRT) by the time this POST_BUILD runs. Copy it wholesale,
# into an emptied folder: copy_directory never deletes, and a tree built before the
# HorizonEngine/ layout (Thema 211 step 10) kept the four flat engine libraries beside
# it, which every export from this editor then shipped too.
add_custom_command(TARGET HorizonEditor POST_BUILD
	COMMAND ${CMAKE_COMMAND} -E rm -rf "${DEPLOY_EDITOR}/Game"
	COMMAND ${CMAKE_COMMAND} -E copy_directory "${DEPLOY_GAME}" "${DEPLOY_EDITOR}/Game"
	COMMENT "Bundling the game runtime into ${DEPLOY_EDITOR}/Game (for in-editor export)"
	VERBATIM)

# Stage the HorizonCode codegen SDK into the editor package (<editor>/SDK), the
# deployed half of plan §8.3: without it a downloaded or deployed editor has no
# engine headers to compile the generated C++ against, and every "Compile
# HorizonCode" export quietly shipped interpreted ("no codegen SDK found").
# What the generated code needs is exactly this:
#   SDK/src/HE_Core/include  <HorizonCode/HorizonCodeGenSupport.h> and friends —
#                            in the checkout's own layout, so <editor>/SDK is also
#                            the HORIZON_ENGINE_DIR a C++ project's GameLogic
#                            build asks for (engineRootFromSdk)
#   SDK/src/HE_Scene/include <HorizonEngine/HorizonEngineApi.h> and HE::impl: an
#                            Engine Call node is a direct engine call (Thema 211
#                            step 7)
#   SDK/include/glm          HorizonCode.h includes <glm/glm.hpp>
#   SDK/lib                  what the generated CMakeLists links: HorizonCore's
#                            and HorizonScene's LINKER files — the import libs on
#                            Windows, the dylib/so elsewhere
# All three from THIS build, the same one whose DLLs sit beside the editor; a
# header or import lib from another tree is an ABI mismatch nobody sees until the
# exported game crashes. Wiped first so a header deleted from the source tree
# does not live on in the package. Windows/Linux CI zip <editor> as a whole;
# scripts/package_macos.sh copies SDK/ into the .app.
add_custom_command(TARGET HorizonEditor POST_BUILD
	COMMAND ${CMAKE_COMMAND} -E rm -rf "${DEPLOY_EDITOR}/SDK"
	COMMAND ${CMAKE_COMMAND} -E copy_directory
		"${CMAKE_SOURCE_DIR}/src/HE_Core/include"
		"${DEPLOY_EDITOR}/SDK/src/HE_Core/include"
	COMMAND ${CMAKE_COMMAND} -E copy_directory
		"${CMAKE_SOURCE_DIR}/src/HE_Scene/include"
		"${DEPLOY_EDITOR}/SDK/src/HE_Scene/include"
	COMMAND ${CMAKE_COMMAND} -E copy_directory
		"${glm_SOURCE_DIR}/glm"
		"${DEPLOY_EDITOR}/SDK/include/glm"
	COMMAND ${CMAKE_COMMAND} -E make_directory "${DEPLOY_EDITOR}/SDK/lib"
	COMMAND ${CMAKE_COMMAND} -E copy_if_different
		$<TARGET_LINKER_FILE:HorizonCore>
		$<TARGET_LINKER_FILE:HorizonScene>
		"${DEPLOY_EDITOR}/SDK/lib"
	COMMENT "Staging the HorizonCode codegen SDK into ${DEPLOY_EDITOR}/SDK"
	VERBATIM)

# he_sdk_config.json: tells the HorizonCode → C++ export codegen where the
# engine headers + libraries live when exporting from a DEVELOPMENT build (the
# dev fallback of plan §8.3 — deployed editors use the staged SDK/ above).
# Written beside the editor binary; resolveSdk() reads it at export time.
file(GENERATE
	OUTPUT "$<TARGET_FILE_DIR:HorizonEditor>/he_sdk_config.json"
	CONTENT "{\n  \"includeDirs\": [\"${CMAKE_SOURCE_DIR}/src/HE_Core/include\", \"${CMAKE_SOURCE_DIR}/src/HE_Scene/include\", \"${glm_SOURCE_DIR}\"],\n  \"libDir\": \"$<TARGET_FILE_DIR:HorizonCore>\",\n  \"libDirs\": [\"$<TARGET_LINKER_FILE_DIR:HorizonScene>\"]\n}\n")

# The Vulkan backend loads <exe dir>/Shaders/*.spv at runtime, and the D3D12
# backend loads <exe dir>/Shaders/gi_*_hw.cso (DXR RayQuery kernels compiled by
# dxc — see HE_D3D12_GI_SHADERS). Both land in ${CMAKE_BINARY_DIR}/Shaders.
# Without this copy the Vulkan RHI falls over ("shader not found") and D3D12
# silently stays on software GI. Deploy next to the exe and into DEPLOY_EDITOR.
if(HE_VULKAN_ENABLED OR HE_D3D12_GI_SHADERS)
	add_custom_command(TARGET HorizonEditor POST_BUILD
		COMMAND ${CMAKE_COMMAND} -E copy_directory
			"${CMAKE_BINARY_DIR}/Shaders"
			"$<TARGET_FILE_DIR:HorizonEditor>/Shaders"
		COMMAND ${CMAKE_COMMAND} -E copy_directory
			"${CMAKE_BINARY_DIR}/Shaders"
			"${DEPLOY_EDITOR}/Shaders"
		COMMENT "Deploying Vulkan SPIR-V shaders to the editor"
		VERBATIM
	)
endif()

# ── .heproj file type registration (Windows and Linux packages) ───────────────
# A double-click on a project file only opens the editor once the OS has been told
# that .heproj is the editor's. macOS says so in Info.plist (package_macos.sh).
# Windows and Linux ship the editor as a ZIP / tarball with no installer, so there
# is nothing to write registry keys or a .desktop file at install time; the
# registration travels INSIDE the package as scripts the user runs once, from
# <editor>/FileTypes/ (register_heproj.cmd, install_file_types.sh). They cannot be
# data files a packager installs, because the one thing they must record, where the
# editor is, is only known after the user has unpacked it.
# check_heproj_registration.ps1 is a test aid and is deliberately not shipped.
# macOS is left out: the .app carries its registration in the plist, and these
# files would be dead weight inside it.
if(WIN32)
	set(HE_FILETYPES_DIR "${CMAKE_SOURCE_DIR}/scripts/windows_assets")
	set(HE_FILETYPES_FILES register_heproj.cmd unregister_heproj.cmd register_heproj.ps1 heproj.ico)
elseif(UNIX AND NOT APPLE)
	set(HE_FILETYPES_DIR "${CMAKE_SOURCE_DIR}/scripts/linux_assets")
	set(HE_FILETYPES_FILES install_file_types.sh horizon-editor.desktop horizon-editor.xml
	                       application-x-heproj.png horizon-editor.png)
endif()
if(HE_FILETYPES_FILES)
	# copy_if_different keeps the source's mode, which install_file_types.sh needs: it
	# has to arrive executable in the tarball (tar preserves it, a ZIP never had it).
	foreach(_ft ${HE_FILETYPES_FILES})
		add_custom_command(TARGET HorizonEditor POST_BUILD
			COMMAND ${CMAKE_COMMAND} -E copy_if_different
				"${HE_FILETYPES_DIR}/${_ft}" "${DEPLOY_EDITOR}/FileTypes/${_ft}"
			COMMENT "Deploying FileTypes/${_ft} (.heproj registration)"
			VERBATIM)
	endforeach()
endif()

# ── macOS DMG packaging ────────────────────────────────────────────────────────
# Usage: cmake --build <build_dir> --target dmg
# Output: out/HorizonEditor-<version>-macOS.dmg  (next to the source root)
# Sources the flat deploy in out/deploy/Editor/ which POST_BUILD keeps current.
if(APPLE)
	add_custom_target(dmg
		COMMAND "${CMAKE_SOURCE_DIR}/scripts/package_macos.sh"
		        "${CMAKE_PROJECT_VERSION}"
		WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
		COMMENT "Packaging HorizonEditor ${CMAKE_PROJECT_VERSION} as macOS DMG"
		VERBATIM
	)
	add_dependencies(dmg HorizonEditor)
endif()

# ── Linux: make the editor deploy self-contained ──────────────────────────────
# Bundle the third-party libraries the editor links from system paths (lz4/zstd,
# and libcrypto when not static mbedTLS) next to the binaries, so the tar.gz runs
# without them installed. libpython + SDL3 are already deployed; the $ORIGIN rpath
# finds all of them. Registered last so every editor .so is in place first. macOS is
# NOT included here — its editor ships as a .app built by package_macos.sh, which
# does its own dependency BFS + install-name rewrite (leave that path untouched).
if(UNIX AND NOT APPLE)
	add_custom_command(TARGET HorizonEditor POST_BUILD
		COMMAND "${CMAKE_SOURCE_DIR}/scripts/bundle_native_deps.sh" "${DEPLOY_EDITOR}"
		COMMENT "Bundling native deps into ${DEPLOY_EDITOR} (self-contained editor)"
		VERBATIM)
endif()
