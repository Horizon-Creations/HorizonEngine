add_executable(he_tests
    main.cpp
    test_slotmap.cpp
    test_hasset.cpp
    test_contentmanager.cpp
    test_engine_dependencies.cpp
    test_asset_ref_retarget.cpp
    test_asset_ref_scan.cpp
    test_scene_pick.cpp
    test_material_graph.cpp
    test_material_branching.cpp
    test_material_tessellation.cpp
    test_auto_landscape_variants.cpp
    test_landscape_groups.cpp
    test_trail_field.cpp
    test_layer_mesh_groups.cpp
    test_engine_materials.cpp
    test_particle_graph.cpp
    test_animator_state_machine_graph.cpp
    test_scene_serializer.cpp
    test_cook_analysis.cpp
    test_cooked_static.cpp
    test_extract_delta.cpp
    test_gpu_scene.cpp
    test_gpu_cull_buckets.cpp
    test_foliage_gpu_cull.cpp
    test_geometry_pool.cpp
    test_collab_docsync.cpp
    test_scene_entity_ids.cpp
    test_level_script.cpp
    test_horizoncode_runtime.cpp
    test_horizoncode_compiled.cpp
    test_horizoncode_shortcuts.cpp
    test_hc_function_rename.cpp
    test_hc_rename_scope.cpp
    test_hc_pull_editor.cpp
    test_hc_extract_editor.cpp
    test_hc_drag_menu.cpp
    test_graph_editor_keys.cpp
    test_preview_pick.cpp
    test_gizmo_pick.cpp
    test_editor_input.cpp
    test_editor_row_widgets.cpp
    test_editor_theme.cpp
    test_report_issue.cpp
    test_notification_store.cpp
    # Node highlighting + console→node: hits fade, reveals are two one-shots.
    test_hc_exec_trace.cpp
    test_hc_breakpoint_play_path.cpp
    # The watch window's rows: a stopped run's event argument, frames, locals,
    # variables and outputs, spelled as the window shows them.
    test_hc_watch.cpp
    # The first error of a play session opens the console: the decision,
    # run through sessions (header-only, PlayErrorReveal.h).
    test_play_error_reveal.cpp
    test_editor_dock_state.cpp
    test_editor_graphics.cpp
    test_scene_autosave.cpp
    # The asset tabs' autosave: interval, the per-tick prune that makes a save
    # remove its copy, pending at the next start, Restore's backup, and the
    # ContentManager::writeAssetTo path every asset panel's copy takes.
    test_asset_autosave.cpp
    # A .heproj double-clicked in the file manager: quotes, blanks, relative
    # paths and wrong extensions, and Hub vs. guarded switch vs. already open.
    test_project_launch_open.cpp
    # The editor registering .heproj for itself at start: the decision (not yet /
    # current / moved / somebody else's / switched off), the Windows registry layout
    # over a map and the Linux files in a temp folder. Nothing here reaches the real
    # registry or the real XDG folders.
    test_heproj_registration.cpp
    # The EngineContent manifest "used by another process" on Windows: what each
    # platform does when a refresh renames onto a temp file the other one holds.
    test_engine_content_manifest_lock.cpp
    test_game_instance.cpp
    test_culling.cpp
    # GPU-driven rendering (Thema 384): the capability tier and the RenderObject size baseline.
    test_gpu_driven_caps.cpp
    # Reversed-Z on every backend (Thema 384 Schritt 3): the landscape velocity pull, GL's runtime switch, a D3D11 WARP precision witness.
    test_reversed_z.cpp
    test_world_preview_grid.cpp
    test_light_window_order.cpp
    test_world_preview_backends.cpp
    # TAA on D3D11/D3D12/Vulkan (Thema 78, Schritt 6): host jitter + the HLSL
    # velocity/resolve/sharpen drawn on WARP (Windows only for the latter).
    test_temporal_aa.cpp
    # The deferred resolve's world position with the camera tens of km from the origin (topic 355, step 3).
    test_resolve_reconstruct.cpp
    # Camera motion blur on D3D11/D3D12/Vulkan: the reprojection far from the origin, the HLSL on FXC.
    test_motion_blur.cpp
    test_upscaler_fallback.cpp
    test_fsr1.cpp
    test_gi_bvh.cpp
    test_gi_blas_store.cpp
    # Rays / resolution / blur per GI-reflection tier, one table for all backends.
    test_gi_reflection_tier.cpp
    # Staging ring + mesh-memory free list of the Vulkan upload path (REN-802/803).
    test_vulkan_upload_alloc.cpp
    # Accept/reject rules of the on-disk VkPipelineCache file (REN-808).
    test_vulkan_pipeline_cache.cpp
    test_gi_probe_grid.cpp
    test_undo.cpp
    test_editor_selection.cpp
    test_editor_marquee.cpp
    # Which tab an asset opens in: one tab per asset however the path is spelled
    # (Content Browser double-click, Open Function, restore), and the tabs
    # following a rename.
    test_editor_tabs.cpp
    # Which asset a panel's open document belongs to: its UUID, not the tab's path
    # string — so a peer's edit finds the tab and a rename keeps the edits.
    test_asset_identity.cpp
    # The D3D12 ImGui SRV heap's free-list: a freed slot waits for its fence
    # before it is handed out again (Dock-Splitter drag, Thema 113).
    test_deferred_slot_free_list.cpp
    test_editor_multi_edit.cpp
    test_outliner_filter.cpp
    # The eye, the padlock and the sibling order behind each Outliner row.
    test_outliner_row_actions.cpp
    # Hide / Isolate / Show All / Group / Ungroup behind the viewport's
    # right-click menu: the sun stays, the group's members do not jump.
    test_viewport_actions.cpp
    # The Vulkan viewport's old ImGui descriptor set is freed only once the
    # frames drawing it are done on the GPU (Thema 124).
    test_deferred_handle_retire_list.cpp
    # HE_DUMP_RHI against the config's RHI: the forced backend is the one the
    # editor keeps after OnInit, or its first UI frame crashes (Thema 124, A6).
    test_editor_backend_choice.cpp
    # Window size/position/maximized remembered across starts: the pure rules,
    # incl. the fall-back when the saved monitor is gone.
    test_editor_window_placement.cpp
    # …and the row itself, driven headless: the two buttons sit ON the tree
    # node (AllowOverlap), and whether a click reaches them or selects the row
    # is a question only a pointer can answer.
    test_outliner_ui.cpp
    test_inspector_ui.cpp
    # Setup's rows on the landscape entity (Apply Group Meshes, Apply Foliage), driven the same way.
    test_landscape_setup_rows_ui.cpp
    # The Spline mode's viewport tool and panel, driven headless like the Landscape
    # tools above (the real SplineTool, a real AppContext, a hand-fed mouse).
    test_spline_tool_ui.cpp
    # The Audio Mixer, driven the same way: strips from a real ProjectData, a
    # click on M reaching the device-less AudioEngine as a mute, S as a solo.
    test_audio_mixer_ui.cpp
    # The Undo History window, driven the same way: rows from a real EditorUndo
    # over a real world, a click on a row rewinding the world in one restore.
    test_undo_history_ui.cpp
    # The Watch window, driven the same way: sections and rows from a real
    # runtime stopped at a breakpoint, Go to Node raising the reveal.
    test_hc_watch_ui.cpp
    # The board's footer widget in a stand-in footer: one line tall in every
    # state, kept out of the middle, and its list ticks tasks off on disk.
    test_taskboard_footer_ui.cpp
    # The Planner tab, driven the same way: Tasks is the Task Board (a new row, a
    # title typed into a cell, links dropped on it and chips that jump, a pull under
    # it, assignees from a team), a header sort, a card dragged to another lane.
    test_planner_ui.cpp
    test_project_settings_ui.cpp
    # The recovery dialog, driven the same way: three answers, three callbacks,
    # and no dialog at all without an offer.
    test_scene_recovery_ui.cpp
    # Its sibling for asset tabs: per-row answers carry the row's key, and it
    # waits for the scene's offer.
    test_asset_recovery_ui.cpp
    # Generate LODs: the dialog opens and closes, the runner fills a foliage layer / a
    # LOD component / only the sidecars, and Undo takes the scene edit back (Thema 331 S3).
    test_auto_lod_ui.cpp
    # The "git is missing" remedy: Install Git exactly when the route can run,
    # the manual way otherwise. Nothing is installed (the callback is a counter).
    test_git_install_ui.cpp
    # The missing-tools dialog (cmake, compiler, git, Git LFS, identity): which
    # row shows what, which installer each button starts, the queue. Nothing is
    # installed (every callback is a counter).
    test_tool_setup_ui.cpp
    # The Project Hub, driven the same way: picture cards open their project,
    # tiles pick a template, a closed project's thumbnail round-trips.
    test_project_hub_ui.cpp
    # The texture colour-space dialog, driven the same way: Apply rewrites the
    # rows that change, a tick changed in the dialog is the flag the import writes.
    test_texture_colour_space_ui.cpp
    test_static_mesh_editor_ui.cpp
    # The Material Editor tab, driven the same way: the Tessellation cell and its
    # popup while the Displacement pin is wired, on a renderer that tessellates
    # and on one that does not (Thema 207).
    test_material_editor_ui.cpp
    # The reward moments: once per frame, once per build run, the fade.
    test_editor_rewards.cpp
    test_editorcamera.cpp
    test_flythrough.cpp
    test_camera_bookmarks.cpp
    test_asset_thumbnail_cache.cpp
    test_rendergraph.cpp
    # The GL sky as the one source for Vulkan/D3D11/D3D12: prelude coverage,
    # SkyFrameParams layout, cross-compile, and on Windows FXC + WARP.
    test_sky_shader.cpp
    test_jobsystem.cpp
    test_terrain.cpp
    # Thema 233 step 7: a terrain mixing a second/third texture group (weight
    # layers 6/7 as group shares), and that paint()/fillLayer() are unchanged
    # byte for byte when no mix group is set.
    test_terrain_mix_groups.cpp
    # Thema 210: a landscape texture array that arrives late renders like a first load
    # (content epoch on download + the backends' graph-texture miss sweep, source-pinned).
    test_landscape_reload.cpp
    # The water model: bodies, coverage + owner raster, circle/polygon edits, scene format, undo.
    test_water_field.cpp
    test_water_surface.cpp
    # Thema 232: streams, the water that follows the ground down a slope (WaterMesh.h).
    test_water_stream.cpp
    test_water_obstacle.cpp
    # What the spray, the particle bands and the obstacle foam cost on the CPU (reported, not asserted).
    test_water_perf.cpp
    # The water brush: which body a stroke paints into and at which level, the
    # eraser, digging, the sheet that appears, and the stroke through undo and the file.
    test_water_brush.cpp
    # The lake: a closed spline's outline as a body of water, reshaped with the brush
    # share kept on top (the merge rule), converted from painted water, the per-frame
    # sync, and the whole of it through undo and the scene file.
    test_water_lake.cpp
    # The water group of HE::impl: the same lakes and brush from HorizonCode, Lua,
    # Python and MCP, in world coordinates.
    test_water_lake_api.cpp
    # The water physics (Thema 179): the height query on a landscape in the world, and
    # buoyancy, drag and current on Jolt bodies, with the scene-without-water control.
    test_water_query.cpp
    test_water_buoyancy.cpp
    # The rings on the water (Thema 179 step 3): the bounded list, what raises a ring in the
    # physics (and the scenes that must raise none), and the block the shaders read.
    test_water_ripples.cpp
    # What an author and a script can do with the water physics (Thema 179 step 5): the
    # water group's questions, the immersion event, disturb and setFlow, from the registry
    # and from Lua, and the editor's numbers saved, undone and felt by the bodies.
    test_water_api.cpp
    # Thema 185 step 1: how far the render camera sits under a water surface, from
    # the same WaterIndex the physics immersion detection uses, wired onto
    # RenderWorld by RenderExtractor::extract() for the post-processing stage.
    test_underwater_camera.cpp
    # Thema 225 step 2: volumetric fog's host side — FogVolume.h's slice math,
    # the analytic height-fog integral it has to seam with, FogVolumeData/
    # MakeFogVolumeData/ExtractFogVolumeData gating, and (under HE_TESTS_HAVE_SHADERC)
    # the §10 feasibility probe: the real shadow preamble through SPIRV-Cross as Compute.
    test_fog_volume.cpp
    # The ground under a lake: a polygon dug to a floor with a soft bank, the
    # chunks it rebuilds, and the editor's one undo step giving it back exactly.
    test_terrain_excavate.cpp
    # The refined level near the camera: Catmull-Rom between the samples,
    # displacement, the build/release life cycle and its budget.
    # Greyscale heightmap → heights: the pixel path, the texture and file
    # wrappers (8/16-bit PGM, .r16), orientation and the down-sampling box.
    test_terrain_heightmap.cpp
    # A mountain grown inside an area: rises inside, blends to nothing at the
    # rim, adds to what was there, same seed → same heights.
    test_terrain_generate.cpp
    # Was on disk since the foliage layer landed but never in this list, so the
    # scatter had no running test until the density mask needed one.
    test_foliage.cpp
    test_foliage_cluster.cpp
    # Several foliage layers per landscape (Thema 182): format, scatter, extract, refs.
    test_foliage_layers.cpp
    # Placement rules of a foliage layer (Thema 180 S4): slope, height, paint weight, determinism.
    test_foliage_rules.cpp
    # The layer meshes through the instancing path (Thema 180 S5): boxes, flat draw count, passes.
    test_layer_mesh_instancing.cpp
    # Detail levels of a foliage layer (Thema 182 S3, plan 3a): level per plant, thinning,
    # hysteresis per view, the cross-card file.
    test_foliage_lod.cpp
    # Straddler buckets on the pool give the single-threaded result (Thema 238 S2).
    test_foliage_parallel.cpp
    # meshoptimizer-backed LOD simplifier, tool-only, not wired into the importer or
    # editor yet (Thema 331 S2): triangle/attribute floors, UV-seam and border locks,
    # the foliage alpha-coverage retry loop.
    test_mesh_simplifier.cpp
    # Auto-LOD chains: generator, sidecars, screen-error distances, foliage/LOD fill (Thema 331 S3).
    test_auto_lod.cpp
    test_mesh_residency.cpp
    # Impostor bake: CPU albedo+alpha picture of a plant, the sized card, the cut-out material (Thema 331 S4).
    test_impostor.cpp
    # Meshlet culling prototype: build/frustum/cone vs brute force, opt-in foliage probe (Thema 331 S6).
    test_meshlet_cull.cpp
    # Cluster LOD DAG: offline build, crack-free cuts, chunk round trip (gpu-driven step 11).
    test_cluster_build.cpp
    test_shadow_cache.cpp
    # Graph materials (wind) drawn instanced on GL and Metal (Thema 182, 2e).
    test_graph_instancing.cpp
    test_skin_bounds.cpp
    test_debug_draw.cpp
    # Bloom's 9-tap blur folded into 5 bilinear taps (perf audit B4): CPU replay.
    test_bloom_kernel.cpp
    # Metal's per-frame upload ring (perf audit B6): slices, recycling, threads.
    test_frame_upload_ring.cpp
    # D3D12/Vulkan instance-arena sizing (Thema 182 step 8): 500k plants in range replayed.
    test_instance_arena.cpp
    test_profiler.cpp
    test_profiler_stats.cpp
    test_profiler_layout.cpp
    test_audio.cpp
    test_audio_formats.cpp
    # Audio Editor edit model (Thema 168): trim, volume curve, bus, EQ biquads.
    test_audio_edit.cpp
    # …and what the engine does with its bus and EQ: routing, measured response.
    test_audio_bus_eq.cpp
    test_rendermanager.cpp
    test_prefab.cpp
    test_inspector_prefab_keys.cpp
    test_inputmapping.cpp
    test_input_gamepad.cpp
    test_input_rebind.cpp
    test_player_settings.cpp
    test_engine_api_modules.cpp
    test_engine_native_classes.cpp
    test_quality_enums.cpp
    test_quality_governor.cpp
    test_eventbus.cpp
    test_scripting.cpp
    test_scripting_binding.cpp
    test_engine_api.cpp
    test_time_control.cpp
    test_type_registry.cpp
    test_horizoncode_types.cpp
    test_hc_fallback_report.cpp
    test_horizoncode_containers.cpp
    test_horizoncode_reroute.cpp
    test_python_scripting.cpp
    test_physics.cpp
    test_physics_threading.cpp
    test_physics_budget.cpp
    test_world_scale.cpp
    test_transform_propagation.cpp
    test_cell_split.cpp
    test_cell_runtime.cpp
    test_cell_scripts.cpp
    test_cell_state.cpp
    test_cell_village.cpp
    test_landscape_hlod.cpp
    test_landscape_cell_hlod_bake.cpp
    test_landscape_export.cpp
    test_landscape_far.cpp
    test_landscape_edit.cpp
    test_landscape_window.cpp
    test_landscape_cell_regions.cpp
    test_landscape_pack_build.cpp
    test_landscape_scene_migration.cpp
    test_landscape_region_streaming.cpp
    test_landscape_store.cpp
    test_landscape_quadtree.cpp
    test_rvt_tile_patches.cpp
    test_landscape_relief.cpp
    test_landscape_render.cpp
    test_landscape_runtime.cpp
    test_landscape_shader.cpp
    test_landscape_physics.cpp
    test_landscape_foliage.cpp
    test_landscape_navigation.cpp
    test_landscape_water.cpp
    test_landscape_gi.cpp
    test_landscape_world_proxies.cpp
    test_collision_system.cpp
    test_entity_host.cpp
    test_player_host.cpp
    test_animator_host.cpp
    test_movement.cpp
    test_hc_inheritance.cpp
    test_hc_pull_on_construct.cpp
    test_hc_bind_to.cpp
    test_hc_on_changed.cpp
    test_hc_watch_bridge.cpp
    test_hc_extract_on_destruct.cpp
    test_collider.cpp
    test_raycast.cpp
    test_character.cpp
    test_camera_rig.cpp
    test_skeletalmeshimporter.cpp
    test_meshimporter.cpp
    test_texture_orientation.cpp
    test_ui_image_flip.cpp
    test_assimpimport.cpp
    test_gltf_material_import.cpp
    test_skeletalmeshcomponent.cpp
    test_animationsystem.cpp
    test_root_motion.cpp
    test_animation_notify.cpp
    test_animation_layers.cpp
    test_animation_bench.cpp
    test_blend_space.cpp
    test_sequencer_timeline.cpp
    test_sequence.cpp
    test_landscape_foliage_layer.cpp
    test_landscape_foliage_node.cpp
    test_sequence_runtime.cpp
    test_cinematic_timeline.cpp
    test_animation_ik.cpp
    test_navigation.cpp
    test_particles.cpp
    test_ui.cpp
    test_ui_widgets.cpp
    test_widget_pre_construct.cpp
    test_widget_design_time.cpp
    test_widget_expose_on_spawn.cpp
    # Its own file so it gets its own PROCESS: the shared font atlas is baked
    # once, and this is the one run that bakes it in the regular weight.
    test_ui_font_weight.cpp
    # Same reason: needs a process whose shared font is not baked yet.
    test_ui_font_scripts.cpp
    test_ui_text_layout_digest.cpp
    test_app_icon.cpp
    test_hidden_window.cpp
    test_document_types.cpp
    test_autostart.cpp
    test_software_raster.cpp
    test_mat_cpu_eval.cpp
    test_app_todo.cpp
    test_dev_stats_tile.cpp
    test_app_preview_outliner.cpp
    test_ui_theme.cpp
    test_ui_layout_hierarchy.cpp
    # One layout pass per frame (Thema 213): the frame-cost bench and the
    # differential guard that the scoped path answers what the walk does.
    test_ui_layout_scope.cpp
    # Interpreter dispatch (Thema 213, CORE-302/303/401/402): the bench for
    # 1000 instances and the guard that the index picks what the scan picked.
    test_hc_dispatch.cpp
    test_postfx.cpp
    test_hpak.cpp
    # Pack only what the game reaches (Thema 228)
    test_reach_filter.cpp
    # Which materials the export may bake onto a mesh (Thema 228, Punkt 6, Schritt B)
    test_simple_texture_material.cpp
    # The atlas bake itself: lossless merge, resampling, groups, kept sections (Schritt C1)
    test_mesh_texture_bake.cpp
    # The export pass on real files: mesh + materials + textures in, derived assets out (Schritt C2)
    test_mesh_bake_pass.cpp
    # The shipped game frees a compressed texture's CPU bytes after the GPU upload (RAM) and gets them back on request
    test_cpu_pixel_release.cpp
    # The game bakes the sky noise in the background while SDL starts (Thema 228)
    test_sky_noise_prewarm.cpp
    # The planner for the baked far-landscape material: needed resolution and the downscaling to a byte budget (Thema 228 request, for 326)
    # Runtime Virtual Textures, CPU side: layout, page requests, dirty rects, pool/LRU, page table (Thema 333, step 1)
    test_rvt_core.cpp
    # The RVT read as a graph node: shared lookup, t40..t43 pins, no live sampler, FXC (Thema 333 step 3)
    test_rvt_shader.cpp
    # RVT 2.0 step 1: RVT Write / RVT Read nodes and the page/live graph cut (Thema 335)
    test_rvt_material_split.cpp
    # Block encoder for RVT cold pages: ASTC (Metal, step 6j) and BC7 (Windows, step 9)
    test_block_encode.cpp
    # The RVT change journal on TerrainComponent: strokes leave a rect, rebuilds leave all (Thema 333 step 4)
    # RVT 2.0 step 3: what makes a page stale, derived from the page subgraphs (Thema 335)
    test_rvt_page_invalidation.cpp
    # RVT 2.0 step 4: the auto landscape material cut at Write/Read: base before the Write, snow/sand/puddles/trails after the Read (Thema 335)
    test_rvt_auto_landscape.cpp
    # two real exports of a project, filtered and not; a no-op without HE_REACH_PROJECT
    test_bench_export_reach.cpp
    # BC1/BC4/BC5 next to BC7/BC3: enum + block math, encoders (2D and arrays), CPU decoders (Thema 180, Schritt 10)
    test_texture_bcn.cpp
    # editor: big RGBA8 texture arrays are read cooked for the GPU, cached by source path/size/mtime (GpuArrayCook.h)
    test_gpu_array_cook.cpp
    # size / encode time / load time of the Auto Landscape arrays per format; a no-op without HE_BENCH_ARRAYS_IN (Thema 180, Schritt 6)
    test_bench_landscape_arrays.cpp
    # size / encode time / zstd of ONE baked landscape tile map per side and format; a no-op without HE_BENCH_TILE_PNG (Thema 228, for 326)
    test_bench_hlod_tile.cpp
    test_async_streaming.cpp
    test_crash_handler.cpp
    test_logging.cpp
    test_hardware_info.cpp
    test_project_exporter.cpp
    test_export_profiles.cpp
    test_export_sdk_build.cpp
    # Topic 219 step 2: the importers' lean asset writer (TLS-101) and the pack
    # manifest the packer CLI now shares with the export (TLS-203).
    test_tools_writer_cache.cpp
    # The export lock (Platform/ProjectWriteGate.h). Was only in the HE_IMGUI_ENABLED
    # property list below, so it never ran, and the gate's state being one copy per
    # Windows DLL went unseen.
    test_project_write_gate.cpp
    test_project_settings.cpp
    test_task_board.cpp
    # The Planner's databases and pages and their files (Config/Planner/*).
    test_planner.cpp
    # ...its workspace and the Task Board import (ImGui-free).
    test_planner_workspace.cpp
    # The Planner as tools: the Markdown a page speaks, and planner_* over a real workspace.
    test_planner_markdown.cpp
    test_planner_export.cpp
    test_planner_board.cpp
    test_mcp_tools_planner.cpp
    # Assigning, posting updates and notices between two editors over a fake
    # team link, on one fake clock.
    test_taskboard_team.cpp
    test_export_backend.cpp
    test_cpp_scaffold.cpp
    test_tutorial.cpp
    test_third_person_template.cpp
    test_docs_library.cpp
    test_editor_help.cpp
    test_quick_settings_favorites.cpp
    test_hc_node_docs.cpp
    # Editor UI rendered on the CPU and looked at — see ImGuiSoftwareRaster.h.
    test_ui_shot.cpp
    test_audio_waveform_view.cpp
    test_audio_mix_view.cpp
    test_widget_designer_ui.cpp
    test_texture_viewer.cpp
    test_streaming_view.cpp
    test_landscape_world_ui.cpp
    ImGuiSoftwareRaster.cpp
    test_lod.cpp
    test_rope_trail.cpp
    test_spline.cpp
    # The spline tool's click / delete / drag rules and their undo, headless.
    test_spline_edit.cpp
    test_editor_icons.cpp
    # A click on a light's icon selects the light: the Scene window's picking
    # rule against a snapshot the real RenderExtractor produced.
    test_viewport_pick.cpp
    # …and the gizmo moves it: EditorTransformGizmo over a mesh-less entity,
    # driven headless the way test_gizmo_pick.cpp drives ImGuizmo.
    test_viewport_gizmo.cpp
    # The shortcut table: overrides round-trip through the config string,
    # conflicts are per scope, a chord fires only with its exact modifiers.
    test_editor_shortcuts.cpp
    # …and the Preferences page over it, driven headless: click a chord,
    # press keys, read the binding back out of the pinned config.json.
    test_shortcuts_ui.cpp
    test_weather.cpp
    # The weather's sound: the gain curves as plain functions, the voices on an
    # AudioEngine without a device.
    test_weather_audio.cpp
    # The committed weather sounds (EditorDeps/EngineContent/Audio/Weather): what
    # is in the files, that the loops are seamless, that an export ships them and
    # that a shipped game's weather plays them.
    test_engine_weather_sounds.cpp
    test_gamelogic_loader.cpp
    test_gamelogic_build.cpp
    # The same probe through a bundled (quoted) cmake — what a packaged editor
    # runs, and what cmd.exe /c used to cut apart (Thema 96).
    test_toolchain_quoting.cpp
    # Recheck after Tool Setup installed cmake must not serve the cached "not found".
    test_toolchain_recheck.cpp
    test_toolchain_vswhere.cpp
    test_crypto_x25519.cpp
    test_net_bitstream.cpp
    test_net_loopback.cpp
    test_net_tcp.cpp
    # The same links through a relay server (topic 193): a fake relay in-process,
    # and the real collab_server when HE_TEST_RELAY names one.
    test_net_relay.cpp
    # The team server client (topic 197): a fake team server in-process, and
    # the real collab_server when HE_TEST_TEAM_SERVER names one.
    test_net_team.cpp
    # The Team window and Preferences ▸ Team (TeamView), drawn headless over a
    # TeamController signed in to the same fake team server; HE_UI_DUMP_DIR
    # writes the screenshots.
    test_team_ui.cpp
    # Saving through the team server (topic 199): HE::Net::ScClient and
    # HE::Sc::TeamSyncService against a fake sync server on the fake team
    # server's port, and the real collab_server when HE_TEST_TEAM_SERVER names one.
    test_team_sync.cpp
    # The editor's half of it (TeamSyncController over a real TeamController)
    # and the Source Control window's team-sync view (TeamSyncView), headless;
    # HE_UI_DUMP_DIR writes the screenshots.
    test_team_sync_ui.cpp
    # The conflict window's line diff and merge (SourceControl/TextMerge.h).
    test_text_merge.cpp
    # The gameplay transport over real localhost UDP sockets, with an injected
    # clock and the transport's own drop hook for loss under the reliability.
    test_net_udp.cpp
    # The deterministic bad-network decorator itself: does what its numbers say,
    # the same way every run, on its own simulated clock.
    test_net_lossy.cpp
    test_net_secure.cpp
    test_net_discovery.cpp
    test_net_directory.cpp
    test_net_lanbeacon.cpp
    test_net_collab.cpp
    test_collab_controller.cpp
    test_collab_settle.cpp
    test_collab_undo.cpp
    test_editor_commands.cpp
    test_mcp_bridge.cpp
    test_mcp_lock_book.cpp
    test_mcp_tools_entity.cpp
    test_mcp_tools_asset.cpp
    test_mcp_tools_scene.cpp
    test_mcp_tools_terrain.cpp
    test_mcp_tools_widget.cpp
    test_mcp_tools_input.cpp
    test_mcp_tools_material.cpp
    test_mcp_tools_prefab.cpp
    test_mcp_tools_type.cpp
    test_mcp_tools_particle.cpp
    test_mcp_tools_animator.cpp
    test_mcp_tools_clip.cpp
    test_mcp_tools_sequence.cpp
    test_mcp_tools_build.cpp
    test_mcp_tools_settings.cpp
    test_mcp_tools_batch.cpp
    test_mcp_tools_screenshot.cpp
    test_mcp_tools_collab.cpp
    test_mcp_tools_taskboard.cpp
    test_mcp_camera_gizmos.cpp
    test_viewport_overlays.cpp
    test_texture_colour_space.cpp
    test_mcp_hc.cpp
    test_mcp_api.cpp
    test_mcp_client_setup.cpp
    test_mcp_claude_probe.cpp
    test_sourcecontrol_probe.cpp
    test_git_locator.cpp
    test_git_status_parse.cpp
    test_git_roundtrip.cpp
    test_git_panel_ops.cpp
    test_sourcecontrol_tree.cpp
    test_scene_file_stamp.cpp
    test_github_oauth.cpp
    test_game_replication.cpp
    # The first real gameplay session: two and three NetGameSessions against
    # each other over LossyTransport, headless and on a simulated clock.
    test_net_game_session.cpp
    # Replicated variables over the same hostile fabric: the wire format on its
    # own, then values reaching a client that is losing and reordering.
    test_net_property_replication.cpp
    test_net_rpc.cpp
    test_anticheat.cpp
    test_integrity.cpp
    # Culling/sorting/undo/camera/graph are compiled in directly — pulling in the
    # full HorizonRendering/Editor targets would drag GPU backends and ImGui in.
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/RenderExtractor.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/WorldWidgetPlates.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/FoliageExtract.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/GiAutoLandscape.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/GiInstanceSurface.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/RenderWorld.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/GpuScene.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/GpuCullBuckets.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/FoliageGpuCull.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/ClusterArena.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/FrustumCuller.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/FrameCull.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/ShadowCache.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/OcclusionCuller.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/RenderSorter.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/ScenePick.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/SsaoKernel.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/SkyNoise3D.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/SkyFrameParams.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/LightPacking.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/RenderGraph.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/RenderPass.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/MaterialScalars.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/CommandBuffer.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/GPUMemoryAllocator.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/RenderResourceManager.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/GiBvh.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/GiBlasStore.cpp
    # The software UI rasterizer, compiled in for the same reason as the culler:
    # it is quads-in-pixels-out with no SDL, no window and no IRenderer, so what
    # the UI style vocabulary ACTUALLY draws is answerable headless — the one
    # thing about "Schicht 0" that used to need a GPU and a pair of eyes.
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/Backends/Software/SoftwareRaster.cpp
    # …and its shell, for the texture lookup (a cooked ASTC/BCn image on a quad).
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/Backends/Software/SoftwareRenderer.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorUndo.cpp
    # The editor's selection set: handles in, handles out, no ImGui — so what
    # a Ctrl-click, a Shift-range and a peer's delete do to it is answerable here.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorSelection.cpp
    # The rubber-band rule: which boxes a drawn frame encloses, given a camera.
    # Matrices in, yes/no out — the part of "drag a frame around these" that a
    # test can ask without a window.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorMarquee.cpp
    # The tab lookup behind every "open this asset": the tab vector and a
    # ContentManager in, which tab out — no ImGui. AppContext::EditorTab lives
    # under HE_IMGUI_ENABLED, set per file below.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorTabs.cpp
    # An asset's identity (file UUID, else the normalised path): ContentManager and
    # the filesystem in, a key out — no ImGui.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/AssetIdentity.cpp
    # The viewport's right-click verbs (hide / isolate / show all / group /
    # ungroup): a registry and a selection in, touched entities out — no ImGui.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/ViewportActions.cpp
    # The spline tool's rules (pick a handle or the curve, add / insert / delete /
    # close / move, one undo entry each, survive an undo): registry, camera matrix
    # and EditorUndo in, no ImGui.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/SplineEdit.cpp
    # Multi-selection editing: which leaves of the active entity's component
    # state changed, and how they land on the other members. JSON in, JSON
    # out, plus a real world for the write-back — no widgets involved.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorMultiEdit.cpp
    # The Outliner's search and type dropdown: which rows of a depth-first
    # hierarchy stay, and as what (hit or the dimmed path to one). Rows in,
    # verdicts out, plus a real registry for the type table — no ImGui.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/OutlinerFilter.cpp
    # The single door every scene change goes through — the UI's structural
    # commands, a peer's edit and, later, an external MCP client. It is
    # deliberately free of ImGui and of EditorApplication (which is NOT in this
    # binary), which is what lets the question the gateway exists to answer —
    # "does undo put the world back exactly as it was, whoever asked" — be
    # answered here rather than by hand in front of a window.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorCommands.cpp
    # The MCP bridge and its tool registry. Compiled in for the same reason as
    # the gateway above: the interesting questions — does an unauthenticated
    # caller get dropped, does the endpoint file carry the token at 0600, does a
    # fifth connection get refused — are about a real socket and a real file, and
    # neither needs a window. EditorApplication is NOT in this binary, which is
    # exactly why the bridge takes its editor state as hooks.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpBridge.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpToolRegistry.cpp
    # What "Add to Claude" will run before it runs it: the CLI search, the
    # argument vector, and the reading of the result. In here because the button
    # is a promise that a click works, and the parts of that promise which can be
    # checked without Claude Code installed on the build machine are exactly the
    # parts that are wrong most easily — a missing -s user, a path that stopped
    # being absolute, an exit code read as success.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpClientSetup.cpp
    # And the reading of `claude mcp get`, which is where the Tool Status page's
    # "Connected" row gets its verdict. The CLI exits ZERO whether the server
    # connected or failed to, so the whole verdict hangs on parsing text — the
    # kind of thing that is right until a wording changes, and the kind of thing
    # a test can hold to the transcripts that were actually measured.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpClaudeProbe.cpp
    # The entity tools. In here for the reason they were written this way at all:
    # they take an EditorCommands reference and nothing else from the editor, so
    # "does entity_set_transform actually move the entity, and does undo put it
    # back" is a question this binary can answer.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpToolsEntity.cpp
    # The HorizonCode authoring tools, in here for the same reason: they take the
    # documents as hooks and a graph is a value, so "does a connect by pin LABEL
    # land on the pin the client meant" and "does an edit through these tools
    # come out of the collab diff as exactly one delta" are both answerable
    # against a HorizonCode::Graph on the stack, with no panel and no window.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpToolsHc.cpp
    # The engine API as tools. In here because the file is generated FROM a
    # table: "does every row of HE::impl::registry() turn into a tool with a
    # legal name and a schema that matches its signature" is a question about
    # two data structures, and the answer must not depend on a window.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpToolsApi.cpp
    # The asset tools, and this is the one place their central claim can be put
    # to the test: a real ContentManager over a temporary content root answers
    # "did the file actually move", "did the material that named it follow" and
    # "does a path with '..' in it get out of the root" — none of which a running
    # editor could be asked without a project and a window.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpToolsAsset.cpp
    # The scene tools, and this binary is where their central claim is provable
    # at all: a real HorizonWorld plus a real SceneSerializer over a temporary
    # content root answers "did what scene_save wrote come back out of
    # scene_open with the same entities under the same uuids" — the round trip
    # a running editor could only be asked about with a project and a window.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpToolsScene.cpp
    # The terrain tools. In here because their central claim is only checkable
    # against a real component: the brush runs on a copy and the result goes
    # through the gateway as a component patch, so "did the ground move where it
    # was asked, does undo put it back, and did the never-serialised runtime
    # fields survive the round trip through the scene JSON" are three questions
    # about a HorizonWorld on the stack — and the third one is invisible in a
    # running editor until a hundred paint calls have leaked a hundred textures.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpToolsTerrain.cpp
    # The widget tools. In here for the reason the asset tools are: their
    # central claim — an edit lands in the OPEN Designer tab and nowhere else,
    # and on disk only when no tab holds the asset — is two code paths that
    # cannot both be exercised in a running editor, because the second one needs
    # the tab to not exist. A UIWidgetTree on the stack plays the tab.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpToolsWidget.cpp
    # Claims and asset_finish, over the material tools' write gate.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpToolsClaim.cpp
    # The input tools, and this binary is the only place their central claim is
    # provable: "would the RUNTIME read this binding". A real ContentManager over
    # a temporary content root plus a real InputMapping answers it — the file the
    # tool wrote goes straight into applyInputMappingContext, which is the
    # function that silently skips a name it cannot parse. No round trip through
    # our own decoder can catch that, and a running editor could not be asked
    # without a project, a window and a keyboard.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpToolsInput.cpp
    # The material tools, and the same argument as the input ones: their central
    # claim is "does the value survive the codegen the Material Editor re-runs on
    # every edit", and only a real ContentManager over a temporary content root
    # plus the real HE::generateFragment can answer it.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpToolsMaterial.cpp
    # The prefab tools sit on both halves of the editor at once — the gateway for
    # the placement, a real ContentManager over a temporary content root for the
    # asset — and the claim worth testing spans both: does a placement really come
    # back out of the undo stack, and does the file a placement was made from
    # still round-trip through SceneSerializer afterwards.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpToolsPrefab.cpp
    # The type tools, and the same argument as the input ones: their claim is
    # "the definition the rest of the engine now sees is the one that was asked
    # for", and only a real ContentManager over a temporary content root plus the
    # real HE::TypeRegistry round-trip can answer it.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpToolsType.cpp
    # The particle and animation tools. Their claim is "the emitter the
    # simulation gets afterwards is the one that was asked for" — which only the
    # real HE::ParticleGraph / HE::AnimatorStateMachineGraph round-trip through a
    # real ContentManager can answer, so the sources are compiled in rather than
    # stubbed.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpToolsParticle.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpToolsAnimator.cpp
    # Same reason once more: the claim is that the clip the simulation reads
    # afterwards carries the events that were asked for, and only a real
    # AnimationClipAsset round-trip through a real ContentManager answers it.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpToolsClip.cpp
    # And for a sequence: the claim is that the cutscene a FRESH ContentManager
    # loads afterwards is the one that was written, references and all.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpToolsSequence.cpp
    # The build tools. In here because the two things they actually decide can
    # be decided without a build machine: WHICH profile a run is made from (and
    # that a one-off override never reaches the stored one), and whether the one
    # shared Build window is free. The export itself is a worker thread behind a
    # hook, and a test plays that hook.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpToolsBuild.cpp
    # The settings tools and the table underneath them, and this is the binary
    # where their central claim is provable: the project half runs against a REAL
    # ProjectManager over a temporary directory, so "did the manifest actually
    # keep it" is answered by loading the project again rather than by reading
    # back the struct we just wrote.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpToolsSettings.cpp
    # The batch dispatcher: runs other tools through the registry, so the test
    # binary needs only the registry and whatever tools the test registers.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpToolsBatch.cpp
    # The screenshot tool: the renderer is a hook, so "does a fake frame come
    # back as a PNG the decoder reads pixel-for-pixel, as an image block, at the
    # size asked, from the camera asked" is answerable without a GPU.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpToolsScreenshot.cpp
    # The collaboration tools over two real CollabControllers on loopback: the
    # same host → join → roster path the two-editor script drives, minus the
    # processes.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpToolsCollab.cpp
    # The task tools, with the Task Board panel's real board behind one editor
    # and a second editor's bridge on the fake team (test_mcp_tools_taskboard.cpp).
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpToolsTaskBoard.cpp
    # The Planner tools and the Markdown they speak (test_mcp_tools_planner.cpp,
    # test_planner_markdown.cpp).
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpToolsPlanner.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/PlannerMarkdown.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/PlannerExport.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorSettingsCatalog.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpToolCommon.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/AssetStubWriter.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorCamera.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/CameraBookmarks.cpp
    # Compiled in so the editor's real network↔scene bridge is covered
    # end-to-end; it pulls in no ImGui or GPU code.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/CollabController.cpp
    # The team subsystem over it (test_net_team.cpp): team server login and the
    # team sessions it sets up on a real CollabController.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/TeamController.cpp
    # Saving through the team server over that controller (test_team_sync_ui.cpp).
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/TeamSyncController.cpp
    # CollabController posts to it (a refused request, a peer that could not
    # apply a delete), so the tests cannot link without it — and asserting what
    # lands in it is how those posts are covered at all.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/NotificationStore.cpp
    # The task board's data and its project file (test_task_board.cpp).
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/TaskBoard.cpp
    # The Planner over the same helpers (test_planner.cpp).
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/Planner.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/PlannerImport.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/PlannerTasks.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/PlannerWorkspace.cpp
    # The Whiteboard: nodes, edges, their file and the media folder (test_planner_board.cpp).
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/PlannerBoard.cpp
    # ...and its team half (test_taskboard_team.cpp; the panel calls it too).
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/TaskBoardTeam.cpp
    # The runtime's exec trace as the editor keeps it (test_hc_exec_trace.cpp).
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/HcExecTrace.cpp
    # The stopped run as watch rows (test_hc_watch.cpp) — ImGui-free like the trace.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/HcWatch.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/GitController.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/CollabUndo.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/CollabDocSync.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorAssetTypeCache.cpp
    # The Input Mapping panel's model: the decoded asset, its JSON codec and the
    # rule for which row a pressed input lands in. ImGui-free by construction
    # (the panel does the drawing and the device polling), so "did that press
    # bind to the row it was aimed at" is answerable without a window.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/InputMappingModel.cpp
    # The tutorial curriculum + its completion predicates are deliberately
    # ImGui-free (TutorialPanel.cpp holds everything that is not), so the step
    # tables can be asserted here without a window.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/TutorialSteps.cpp
    # The in-editor manual: the bundle model and its search, ImGui-free for the
    # same reason (DocsPanel.cpp is the skin). The test loads the SHIPPED bundle,
    # so a docs conversion that dropped the tables fails here rather than in a
    # blank panel nobody opens until after the release.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/DocsLibrary.cpp
    # The help table behind the editor's tooltips. Plain data, no ImGui — which
    # is what lets the test walk it and check that every topic it points at
    # still exists in the documentation bundle. It is also linked because
    # EditorRowWidgets.cpp (below) looks its rows up in it.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorHelp.cpp
    # Per-node documentation: plain data over the engine's own registries,
    # so the coverage test can walk both against each other.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/HcNodeDocs.cpp
    # The generated node-reference page — built from the registries, so the
    # test can check the manual has an entry per callable thing.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/HcNodeReference.cpp
    # The editor reference, generated from the help table — the test walks
    # both against each other.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorReference.cpp
    # The guides — the third generated part of the manual, and the one a reader
    # starts in. Same reason as the two above: DocsPanel installs them, so the
    # test target has to carry them or it does not link.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorGuides.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/Guides/GuidesFirstSteps.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/Guides/GuidesCharacter.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/Guides/GuidesWorld.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/Guides/GuidesShipping.cpp
    # The documentation reader itself, so test_ui_shot.cpp can render the real
    # panel rather than a stand-in. It is ImGui plus the library above; the two
    # files after it are what it leans on (window placement, the panel outline).
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/DocsPanel.cpp
    # The GitHub sign-in's drawing half (code, countdown, buttons), for the
    # ui shots. ImGui plus EditorWidgets; the state half needs the editor.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/GitHubSignInView.cpp
    # The Team window's and Preferences ▸ Team's drawing (TeamView), over the
    # TeamController above, for test_team_ui.cpp. ImGui plus EditorWidgets.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/TeamView.cpp
    # The Source Control window's team-sync view, for test_team_sync_ui.cpp.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/TeamSyncView.cpp
    # Opening a team project: the team server's newest version first (ProjectTeamGate).
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/ProjectTeamGate.cpp
    # The console's buffer, sink and drawing — everything except the window and
    # the lookups that need the editor (ConsolePanel.cpp). ImGui plus
    # EditorWidgets, so the ui shots can draw the real panel.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/ConsoleView.cpp
    # The toolbar look — wells and segmented cells. The reader's language
    # switcher is one, and borrowing the primitives is what keeps it from being
    # a second copy of the palette. ImGui-only by construction, so it compiles
    # here without HE_IMGUI_ENABLED (see the guard at the top of its header).
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorToolbar.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorWidgets.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/HcEditorUtil.cpp
    # Which HorizonCode classes an export shipped interpreted instead of
    # compiled — the model behind the build window's warning band. ImGui-free
    # by construction, so "does a fallback reach the list with its reason" is
    # answerable without a window.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/HcFallbackReport.cpp
    # Export with the game compiled from an engine SDK: SDK lookup, the compiled-in
    # configuration and the swap over the prebuilt runtime. ImGui-free.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/ExportSdkBuild.cpp
    # Renaming a HorizonCode member across assets. Deliberately free of ImGui and
    # of the content system, which is what lets the whole decision — whose call is
    # this, may it be rewritten — be asserted here instead of clicked through.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/HcRename.cpp
    # Pull on Construct's editor decisions (which source variables fit, what Add
    # to Target writes). ImGui-free for the same reason as HcRename above.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/HcPull.cpp
    # Extract on Destruct's editor decisions (rows, Auto-Map, New Struct from
    # Variables, Create OnDestroyed Event). ImGui-free, like HcPull.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/HcExtract.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/PanelSpotlight.cpp
    # The mesh tabs' material-slot list. Takes a ContentManager and the widget
    # that draws a slot, never AppContext — which is what lets the UI-shot test
    # draw it over an in-memory mesh and assert what a slot edit writes back.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/MeshMaterialSlots.cpp
    # The Sequencer's strip — tracks, ruler, scrubbing — over a
    # PropertyAnimClipAsset and a View, never AppContext, for the same reason:
    # "does a drag on the ruler land the playhead where the ruler says" is a
    # question about arithmetic and hit tests, not about a window.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/SequencerTimeline.cpp
    # The Audio Editor's waveform — peak pyramid, zoom/scroll, playhead and the
    # selection drag — over int16 samples and a View, never AppContext or the
    # AudioEngine, so the shot test can drag a selection across a synthetic clip.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/AudioWaveformView.cpp
    # …and its bus dropdown and EQ graph, over an AudioEdit and a bus list —
    # the same reason: the shot test draws them without a project.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/AudioMixView.cpp
    # The Cinematic tab's strip (a Sequence's bindings, cuts, sections, events)
    # and its preview bracket (save, write, restore), both without AppContext —
    # the same reason as the Sequencer's strip above.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/CinematicTimeline.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/CinematicPreview.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/AssetThumbnailCache.cpp
    # The solo autosave's timing and file rules: when a recovery snapshot is
    # written, that the write is temp+rename with the manifest last, and what
    # a previous run's leftover becomes at the next start. Clock, dirty flag
    # and revision are handed in, so it runs on a fake clock, not a stopwatch.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/SceneAutosave.cpp
    # Its sibling for the asset tabs — same clock-in-hand design.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/AssetAutosave.cpp
    # What a launch argument or a macOS open event means as a project path,
    # and which Open it takes. SDL- and ImGui-free (see the header).
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/ProjectLaunchOpen.cpp
    # Its sibling for the file type: what the editor writes to register .heproj for
    # itself. Windows registry and Linux files, both behind seams (see the header).
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/HeprojRegistration.cpp
    # stb_image's single translation unit. AssetThumbnailCache draws texture
    # tiles from an asset's own pixels and CollabController decodes a chosen
    # profile picture; both call into it, so the tests need it linked too.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/stb_image_impl.cpp
    # The presence bar is almost entirely ImGui, and almost entirely guarded by
    # HE_IMGUI_ENABLED — which the tests do not define. What survives is
    # PlaceMarker: pure projection geometry, and the piece where a wrong Y flip
    # or a mishandled behind-the-camera case hides best.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/CollabPresenceBar.cpp
    # The MCP clients' camera gizmos: the frustum half is pure geometry into a
    # DebugDrawBuffer (does it point where the camera looks, does it scale with
    # the field of view, does every client get its own colour); the tag half
    # is ImGui and compiles away here, like the presence bar's.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/McpCameraGizmos.cpp
    # The viewport's selection boxes and collider outlines: pure geometry into
    # a DebugDrawBuffer, and the question worth asking is whether they stand at
    # the WORLD position under a moved or scaled parent.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/ViewportOverlays.cpp
    # The graph quick-spawn key table is deliberately plain data and ImGui-free
    # (HcGraphHost turns a letter into an ImGuiKey), so its invariants can be
    # asserted here without a window.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/HcGraphShortcuts.cpp
    # Report-Issue: the dialog is ImGui, but the part that has to be right — the
    # markdown body and the URL that has to stay under GitHub's request-line
    # limit — is pure and compiles without HE_IMGUI_ENABLED.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/ReportIssueDialog.cpp
    # "Is this panel docked?" — ImGui-only by construction (see the header),
    # so the DockIsActive-vs-DockNode invariant it rests on can be asserted.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorDockState.cpp
    # The project's copy of the config's graphics fields (HE_PROJECT_GRAPHICS_FIELDS).
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorGraphics.cpp
    # The node canvas + ImGui's CORE only (no backend, no GPU): ImGui runs
    # headless given a context and a display size, which is what lets
    # test_graph_editor_keys.cpp actually press the graph shortcuts. The editor
    # target stays out of this — it is the backends that drag the GPU in, not
    # ImGui itself.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/GraphEditor.cpp
    # Where a click in an offscreen 3D pane lands. Pure projection + slab math
    # by construction (no ImGui, no entt, no ContentManager) precisely so the
    # class Viewport's picking can be asserted — that pane is the one thing in
    # the editor that cannot be screenshotted headless.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/PreviewPick.cpp
    # The Scene window's own click rule (mesh before terrain, icon quads like
    # any mesh), against a RenderWorld snapshot. ImGui-free for the same reason.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/ViewportPick.cpp
    # The Details panel's label→scene-key table behind the prefab "(changed
    # here)" marker. Plain data in its own file so the test can hold every key
    # against the serializer's list without dragging the panel in.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/InspectorPrefabKeys.cpp
    # Labelled rows + wrapped hints: ImGui-only by construction (see the file's
    # header), so the panel-width layout invariant can be asserted headless.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorRowWidgets.cpp
    # The ImGui style, for the same reason: it is ImGui-only by construction, so
    # "did the theme actually assign every colour slot" is answerable headless.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorTheme.cpp
    # The transform gizmo, for the same reason as GraphEditor above: ImGuizmo is
    # ImGui and maths, nothing else, so where its handles can be GRABBED is
    # answerable headless — the one property of the viewport that no screenshot
    # dump can show.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/vendor/imguizmo/ImGuizmo.cpp
    # The editor's wrapper around it — the latch-during-drag and write-back
    # rules — so "a drag on a light-only entity moves the light" is a test and
    # not a hope. Its header is guarded by HE_IMGUI_ENABLED (the flag the editor
    # target alone defines); the per-file definition below turns it on for this
    # one source and its test, and for nothing else in the binary.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorTransformGizmo.cpp
    # The shortcut table, for test_editor_shortcuts.cpp: same per-file
    # HE_IMGUI_ENABLED (ImGuiKeyChord is its currency).
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorShortcuts.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/ShortcutsPage.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/HardwarePage.cpp
    # The World Outliner, for test_outliner_ui.cpp: it needs a real AppContext
    # (built there) and ImGui, and nothing else in this binary. Same per-file
    # HE_IMGUI_ENABLED as the gizmo — AppContext's layout depends on it, so the
    # panel and its test are the only two sources here that see that layout.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/OutlinerPanel.cpp
    # The Details panel, for test_inspector_ui.cpp: same AppContext, same
    # per-file HE_IMGUI_ENABLED. Everything it reaches for (the widgets, the
    # help table, the multi-edit diff, the HorizonCode class listing, the
    # Landscape tools) is already in this binary for the other panels.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/InspectorPanel.cpp
    # The Landscape tools, for test_landscape_setup_rows_ui.cpp and test_landscape_world_ui.cpp: same AppContext, same
    # per-file HE_IMGUI_ENABLED. Everything they call (TerrainPaint/FoliagePaint
    # in HorizonScene, RenderWorld, the toolbar, the widgets) is already here.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/TerrainTools.cpp
    # Its Setup tab's Far Landscape section (the bake itself is HorizonScene's).
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/LandscapeFarBake.cpp
    # The camera flight's path (test_flythrough.cpp).
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorFlythrough.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/LandscapeWorldTools.cpp
    # The Spline mode's tool, for test_spline_tool_ui.cpp: same AppContext, same
    # per-file HE_IMGUI_ENABLED; SplineEdit and the point gizmo are already here.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/SplineTool.cpp
    # The Audio Mixer window, for test_audio_mixer_ui.cpp: same AppContext, same
    # per-file HE_IMGUI_ENABLED. It reads ProjectData (HorizonTools, linked
    # below) and AudioEngine (HorizonScene), both already here.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/AudioMixerPanel.cpp
    # The Undo History window, for test_undo_history_ui.cpp: same AppContext,
    # same per-file HE_IMGUI_ENABLED. It reads EditorUndo (already here).
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/UndoHistoryPanel.cpp
    # The Watch window, for test_hc_watch_ui.cpp: same AppContext, same per-file
    # HE_IMGUI_ENABLED. It reads HcExecTrace and HcWatch (both already here).
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/HcWatchPanel.cpp
    # The Stamp Heightmap window's strokes and file (no ImGui), for test_stamp_heightmap.cpp.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/StampHeightmap.cpp
    test_stamp_heightmap.cpp
    # The Task Board's data core and link chips (the window is the Planner's now):
    # same AppContext, same per-file HE_IMGUI_ENABLED. It reads TaskBoard,
    # EditorCommands and the thumbnail cache, all already here.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/TaskBoardPanel.cpp
    # And its footer widget, for test_taskboard_footer_ui.cpp.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/TaskBoardFooter.cpp
    # The Planner tab, for test_planner_ui.cpp: same AppContext, same per-file
    # HE_IMGUI_ENABLED. It reads the Planner (already here) and the Task Board.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/PlannerBoardView.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/PlannerFontText.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/PlannerPanel.cpp
    # The recovery dialog, for test_scene_recovery_ui.cpp: same AppContext, same
    # per-file HE_IMGUI_ENABLED. It reads four callbacks and a RecoveryInfo.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/SceneRecoveryDialog.cpp
    # And the asset tabs' recovery dialog, for test_asset_recovery_ui.cpp.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/AssetRecoveryDialog.cpp
    # The Generate LODs dialog and runner, for test_auto_lod_ui.cpp (Thema 331 S3):
    # same AppContext, same per-file HE_IMGUI_ENABLED. HorizonImporters is linked.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/AutoLodDialog.cpp
    # The git-missing dialog and its remedy, for test_git_install_ui.cpp: same
    # AppContext, same per-file HE_IMGUI_ENABLED. It reads the probe and the
    # git-install callbacks; HorizonSourceControl is linked below.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/GitMissingDialog.cpp
    # The missing-tools dialog, for test_tool_setup_ui.cpp: same AppContext, same
    # per-file HE_IMGUI_ENABLED. It reads both probes and the two installers'
    # callbacks; HorizonScene (HcCodegen) and HorizonSourceControl are linked below.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/ToolSetupDialog.cpp
    # The export dialog's game-compile line (topic 222), for test_tool_setup_ui.cpp:
    # same AppContext, same per-file HE_IMGUI_ENABLED; ExportSdkBuild.cpp is above.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/ExportSdkGateUi.cpp
    # The Project Hub, for test_project_hub_ui.cpp: same AppContext, same per-file
    # HE_IMGUI_ENABLED. The open pipeline, the clone dialog, the tutorial and the
    # macOS menu it calls are link stubs in the test (see there).
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/ProjectHubPanel.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/ProjectThumbnail.cpp
    # The Clone from GitHub dialog's drawing half (GitCloneDialog keeps git and
    # the sign-in), for the same file's shot. Guarded by __has_include(<imgui.h>).
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/GitCloneView.cpp
    # The texture colour-space dialog, for test_texture_colour_space_ui.cpp: same
    # AppContext, same per-file HE_IMGUI_ENABLED. It calls the importers
    # (HorizonImporters, linked below) and CollabController (already here).
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/TextureColourSpaceDialog.cpp
    # The Mesh Viewer tab (Export bake column), for test_static_mesh_editor_ui.cpp: same per-file
    # HE_IMGUI_ENABLED; EditorViewportNav is what its 3D view navigates with.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/StaticMeshEditorPanel.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorViewportNav.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorInput.cpp
    # The reward moments it fires (EditorRewards.h), and test_editor_rewards.cpp:
    # same AppContext, same per-file HE_IMGUI_ENABLED.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorRewards.cpp
    # The footer bell, so test_editor_rewards.cpp can draw the real one and its
    # problem ring (V8) from a real NotificationStore (already here).
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/NotificationBar.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/NotificationPopups.cpp
    # The Build window and its footer cluster, for test_build_footer_ui.cpp: hide a
    # running build, the progress in the footer, the notification when it ends.
    # The test file itself was only ever in the per-file properties list below,
    # so it never compiled; listed here since topic 222 step 6.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/BuildProgressDialog.cpp
    test_build_footer_ui.cpp
    # The Project Settings tab, for test_project_settings_ui.cpp: same
    # AppContext, same per-file HE_IMGUI_ENABLED. It reads ProjectData and
    # writes Config/ProjectSettings.json through the ProjectManager.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/ProjectSettingsPanel.cpp
    # The icon/splash rows the settings tab draws (shared with the Export dialog).
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/AppMetadataRows.cpp
    # The UI widget designer, for test_widget_designer_ui.cpp (Thema 92): same
    # AppContext, same per-file HE_IMGUI_ENABLED. It brings the HorizonCode
    # canvas host along (the Graph view) and the per-tab state helper; the two
    # symbols those would pull whole panels in for are stubbed in
    # WidgetDesignerLinkStubs.cpp, which says which and why.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/UIEditorPanel.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/HcGraphHost.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/HcGraphClipboard.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorPanelState.cpp
    # The Pull on Construct block of its variable details (the drawing only;
    # HcPullUi::bindFrom is stubbed below).
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/HcPullUi.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/HcExtractUi.cpp
    WidgetDesignerLinkStubs.cpp
    # The texture viewer, for test_texture_viewer.cpp (Thema 92, Schritt 4): same
    # AppContext, same per-file HE_IMGUI_ENABLED; importer and ContentManager are
    # linked already.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/TextureViewerPanel.cpp
    # The Material Editor tab, for test_material_editor_ui.cpp (Thema 207): same
    # AppContext, same per-file HE_IMGUI_ENABLED. The canvas (GraphEditor), the
    # pickers, the thumbnail cache and the shader library are already here.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/MaterialEditorPanel.cpp
    # The profiler's Streaming tab and the editor's split/merge of streaming
    # cells, for test_streaming_view.cpp (Thema 153, Schritt 6). Its one
    # outside symbol, the Scene window's show flags, is stubbed in
    # WidgetDesignerLinkStubs.cpp. Its Bake Cell Proxies button calls CellProxyBake
    # (the editor's bake of the cells' distant proxies, which needs AppContext only as a type).
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/StreamingDebugView.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/CellProxyBake.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/vendor/imgui/imgui.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/vendor/imgui/imgui_draw.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/vendor/imgui/imgui_tables.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/vendor/imgui/imgui_widgets.cpp
    # InputText over a std::string — the editor panels compiled in here use it.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/vendor/imgui/misc/cpp/imgui_stdlib.cpp
    # The Planner's code blocks are the script editor's syntax-colouring editor.
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/vendor/ImGuiColorTextEdit/TextEditor.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/vendor/ImGuiColorTextEdit/LanguageDefinitions.cpp
)

set_source_files_properties(
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorTransformGizmo.cpp
    test_viewport_gizmo.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorShortcuts.cpp
    test_editor_shortcuts.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/ShortcutsPage.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/HardwarePage.cpp
    test_shortcuts_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/OutlinerPanel.cpp
    test_outliner_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/InspectorPanel.cpp
    test_inspector_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/TerrainTools.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/LandscapeWorldTools.cpp
    test_landscape_world_ui.cpp
    test_landscape_setup_rows_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/SplineTool.cpp
    test_spline_tool_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/AudioMixerPanel.cpp
    test_audio_mixer_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/UndoHistoryPanel.cpp
    test_undo_history_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/HcWatchPanel.cpp
    test_hc_watch_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/TaskBoardPanel.cpp
    # Builds an AppContext for TaskBoardPanel::board/edit: its layout must be
    # the one the panel was compiled with.
    test_mcp_tools_taskboard.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/TaskBoardFooter.cpp
    test_taskboard_footer_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/PlannerBoardView.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/PlannerFontText.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/PlannerPanel.cpp
    test_planner_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/SceneRecoveryDialog.cpp
    test_scene_recovery_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/AssetRecoveryDialog.cpp
    test_asset_recovery_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/AutoLodDialog.cpp
    test_auto_lod_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/GitMissingDialog.cpp
    test_git_install_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/ToolSetupDialog.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/ExportSdkGateUi.cpp
    test_tool_setup_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/ProjectHubPanel.cpp
    test_project_hub_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/TextureColourSpaceDialog.cpp
    test_texture_colour_space_ui.cpp
    test_static_mesh_editor_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/StaticMeshEditorPanel.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorViewportNav.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorInput.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorRewards.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/NotificationBar.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/NotificationPopups.cpp
    test_editor_rewards.cpp
    test_notification_popups_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/BuildProgressDialog.cpp
    test_build_footer_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/ProjectSettingsPanel.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/AppMetadataRows.cpp
    test_project_settings_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/UIEditorPanel.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/HcGraphHost.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/HcGraphClipboard.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorPanelState.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/HcPullUi.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/HcExtractUi.cpp
    WidgetDesignerLinkStubs.cpp
    test_widget_designer_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/TextureViewerPanel.cpp
    test_texture_viewer.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/MaterialEditorPanel.cpp
    test_material_editor_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/StreamingDebugView.cpp
    test_streaming_view.cpp
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorTabs.cpp
    test_editor_tabs.cpp
    PROPERTIES COMPILE_DEFINITIONS HE_IMGUI_ENABLED)

target_include_directories(he_tests PRIVATE
    vendor
    # The source-control module's private src/, so the log-redaction helper can
    # be covered directly — it is the last defence against a token reaching a
    # log file, so it is worth testing rather than trusting.
    ${CMAKE_SOURCE_DIR}/src/HE_SourceControl/src
    ${CMAKE_SOURCE_DIR}/src/HE_Rendering/include
    ${CMAKE_SOURCE_DIR}/src/HE_Editor
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/vendor/imgui
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/vendor/imguizmo
    ${CMAKE_SOURCE_DIR}/src/HE_Editor/vendor/ImGuiColorTextEdit
)
# The HorizonRendering sources above are compiled straight into the test exe
# instead of linking the DLL. Define HE_RENDERING_BUILD_DLL so HE_RENDERING_API
# resolves to dllexport (definitions are local to this exe) rather than dllimport,
# which would emit unresolved __imp_ references for those same locally-built symbols.
# HE_BACKEND_SOFTWARE: SoftwareRenderer.cpp is compiled in above, and WorldWidgetPlates.cpp draws with it.
target_compile_definitions(he_tests PRIVATE HE_RENDERING_BUILD_DLL HE_BACKEND_SOFTWARE)
if(HE_HAVE_ASSIMP AND HE_ASSIMP_TEST_MODELS)
    # test_assimpimport.cpp reads Blender files out of Assimp's sample models.
    target_compile_definitions(he_tests PRIVATE HE_ASSIMP_TEST_MODELS="${HE_ASSIMP_TEST_MODELS}")
endif()
# test_scene_serializer.cpp outgrew the 2^16 COFF sections of a Debug MSVC
# object (fatal error C1128); CI builds Windows in Release only and never saw it.
if(MSVC)
    target_compile_options(he_tests PRIVATE /bigobj)
endif()
# The documentation bundle the editor ships (EditorDeps is copied next to the
# executable at build time). Handed to the test as a path rather than found by
# walking up from the working directory, which differs between ctest, an IDE
# runner and a packaged test binary.
target_compile_definitions(he_tests PRIVATE
    HE_DOCS_BUNDLE_PATH="${CMAKE_SOURCE_DIR}/EditorDeps/Docs/he-docs.json")
# The deployed game runtime the export half of the Wave-1 acceptance copies into
# its packaged build (docs/he-apps-plan.md). Handed over as a path, like the docs
# bundle above: a configure without the deploy step simply has none, and the test
# says so and skips rather than failing.
target_compile_definitions(he_tests PRIVATE
    HE_TEST_GAME_RUNTIME_DIR="${DEPLOY_GAME}")
# The editor's own font, for the UI screenshots (test_ui_shot.cpp). Without it
# they still render, in ImGui's default font — but half of what a UI shot shows
# is line height and spacing, and those belong to the font.
target_compile_definitions(he_tests PRIVATE
    HE_EDITOR_DEPS_DIR="${CMAKE_SOURCE_DIR}/EditorDeps")
# Mirror the codec availability macros so hpak tests can assert compression
# actually happened (the writer silently falls back to Store when unavailable).
if(HE_HAVE_LZ4)
    target_compile_definitions(he_tests PRIVATE HE_HAVE_LZ4)
endif()
if(HE_HAVE_ZSTD)
    target_compile_definitions(he_tests PRIVATE HE_HAVE_ZSTD)
endif()
# Only the OpenSSL backend caps aesGcm* lengths at INT_MAX (test_game_build_config.cpp).
if(HE_HAVE_OPENSSL)
    target_compile_definitions(he_tests PRIVATE HE_HAVE_OPENSSL)
endif()
# hpak encryption tests run whenever a crypto backend (system OpenSSL or the
# fetched mbedTLS fallback) is compiled in — the round-trips go through
# HorizonCore's backend-agnostic Hpak::aesGcm* API.
if(HE_HAVE_OPENSSL OR HE_HAVE_MBEDTLS)
    target_compile_definitions(he_tests PRIVATE HE_HAVE_CRYPTO)
endif()
# astcenc for the ASTC cook round-trip test (encode → decode → compare).
if(HE_HAVE_ASTCENC)
    target_link_libraries(he_tests PRIVATE ${HE_ASTCENC_TARGET})
    target_include_directories(he_tests PRIVATE ${astcenc_SOURCE_DIR}/Source)
    target_compile_definitions(he_tests PRIVATE HE_HAVE_ASTCENC)
endif()
# BC7 / BC3 cook tests only need the HE_HAVE_* flag to gate on (the encoders live
# inside HorizonCore; the tests just check the cooked format/mip/size structurally).
if(HE_ENABLE_BC7)
    target_compile_definitions(he_tests PRIVATE HE_HAVE_BC7ENC)
endif()
if(HE_ENABLE_STB_DXT)
    target_compile_definitions(he_tests PRIVATE HE_HAVE_STB_DXT)
endif()
# Compile the Python scripting tests only when CPython is embedded. They dlopen
# the HorizonPython plugin through its public ABI, so he_tests still needs no
# libpython link of its own — but the plugin has to exist, and the test has to
# be told where it is: the engine finds it next to HorizonScene, and a test
# executable does not live there.
if(HE_HAVE_PYTHON)
    # The path the direct-ABI test loads the plugin from MUST be the same FILE
    # the engine's own loader resolves, or the plugin gets mapped twice. On
    # Windows the loader finds the copy beside he_tests.exe (HorizonScene.dll
    # is relocated there, see the POST_BUILD block below), and LoadLibrary
    # dedupes by path — two different paths mean two module instances, and the
    # second one dies in PyImport_AppendInittab() after Py_Initialize()
    # (CPython is process-global; the plugin must exist once per process).
    # On Unix TARGET_FILE already IS the beside-HorizonScene file, and dlopen
    # dedupes by inode anyway.
    if(WIN32)
        target_compile_definitions(he_tests PRIVATE
            HE_HAVE_PYTHON
            HE_PYTHON_PLUGIN_PATH="$<TARGET_FILE_DIR:he_tests>/$<TARGET_FILE_NAME:HorizonPython>")
    else()
        target_compile_definitions(he_tests PRIVATE
            HE_HAVE_PYTHON
            HE_PYTHON_PLUGIN_PATH="$<TARGET_FILE:HorizonPython>")
    endif()
    add_dependencies(he_tests HorizonPython)
endif()

# ─── HorizonCode → C++ parity fixtures (plan §10.1) ───────────────────────────
# hc_codegen builds the shared fixture graphs (fixtures/hcodegen/fixtures.h) and
# emits the compiled classes at BUILD time; they are compiled INTO he_tests so
# no compiler is needed at test runtime.
set(HCGEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/hcgen_fixtures)
# The generated class names: each fixture's file stem in PascalCase (fix/math_ops
# → MathOps, see classNameFor in HcCodegen.cpp), one hcgen_<Class>.h/.cpp each.
set(HCGEN_CLASSES
    FlowBranchSequence CoerceMatrix MathOps BitwiseOps VectorOps Variables FunctionsBasic
    FunctionsRecursive ForeachArrays EventsMulti WidgetProps LimitsSmoke
    FunctionsLocals EnginePureMultiout EngineExecCached AnimatorSync
    RefTarget RefsObjects DispatchOwner DispatchListener DispatchSink
    LatentFlow Enums Structs GameInstance GiCaller EngineEvents
    CastTarget Casts InheritBase InheritDerived
    InheritNovarsBase InheritNovars InputActions Containers Reroutes
    CheatEvent DatetimeDouble SequenceTransport InputRumble InputRebind PlayerSettings HardwareRows QualitySettings QualityLevels PlayerSlots
    PullConstruct PullSpawner BindTo
    ExtractDestruct ExtractDerived ExtractListener
    EngineWorld
)
set(HCGEN_SOURCES ${HCGEN_DIR}/hc_registry.cpp)
# The generated headers carry the classes themselves and are declared outputs
# too: deleting one has to re-run the generator, not fail the compile.
set(HCGEN_HEADERS ${HCGEN_DIR}/hc_registry.h ${HCGEN_DIR}/hcgen_types.h
                  ${HCGEN_DIR}/hcgen.h)
# One header per Struct/Enum the fixtures define (fixtures.h registerTypes) —
# a class includes only the definitions it uses, not the umbrella.
foreach(t E_FixMood E_FixDup S_FixInner S_FixStats)
    list(APPEND HCGEN_HEADERS ${HCGEN_DIR}/hcgen_type_${t}.h)
endforeach()
foreach(c ${HCGEN_CLASSES})
    list(APPEND HCGEN_SOURCES ${HCGEN_DIR}/hcgen_${c}.cpp ${HCGEN_DIR}/hcgen_${c}.reflect.cpp)
    list(APPEND HCGEN_HEADERS ${HCGEN_DIR}/hcgen_${c}.h)
endforeach()
add_custom_command(OUTPUT ${HCGEN_SOURCES} ${HCGEN_HEADERS}
    COMMAND hc_codegen --fixtures --out ${HCGEN_DIR}
    DEPENDS hc_codegen ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/hcodegen/fixtures.h
    COMMENT "hc_codegen: generating HorizonCode parity fixtures")
target_sources(he_tests PRIVATE ${HCGEN_SOURCES} test_horizoncode_codegen.cpp
                                test_hc_codegen_readable.cpp)
target_include_directories(he_tests PRIVATE ${HCGEN_DIR} fixtures/hcodegen)
# What the generated code looks like (Thema 211 step 7): byte-for-byte golden
# files of three fixtures, kept LF by .gitattributes.
set_source_files_properties(test_hc_codegen_readable.cpp PROPERTIES
    COMPILE_DEFINITIONS HE_TEST_HCGEN_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/hcodegen_golden")

# The same generated sources also become a REAL shared library with the C
# manifest export — test_hccompiled_loader.cpp loads it through
# CompiledClassTable, the exact path the shipped game takes (plan §10.4).
add_library(test_hcgen SHARED ${HCGEN_SOURCES})
target_compile_definitions(test_hcgen PRIVATE HCGEN_BUILD_DYLIB)
# he_tests compiles the SAME generated headers, so without hidden visibility the
# two binaries would coalesce their inline statics — and the loader test's
# dlclose would pull them out from under the in-process parity tests. The shipped
# project generateCMakeLists() writes does exactly this too.
set_target_properties(test_hcgen PROPERTIES
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
# HorizonScene, like generateCMakeLists' project: an Engine Call node is a direct
# HE::impl call (HorizonEngine/HorizonEngineApi.h), and HE::impl lives there.
target_link_libraries(test_hcgen PRIVATE HorizonScene)
target_include_directories(test_hcgen PRIVATE ${HCGEN_DIR})
add_dependencies(he_tests test_hcgen)
target_sources(he_tests PRIVATE test_hccompiled_loader.cpp)
target_compile_definitions(he_tests PRIVATE
    HE_TEST_HCGEN_LIB="$<TARGET_FILE:test_hcgen>")

# ─── Engine API for generated code (Thema 211 step 6) ─────────────────────────
# hc_codegen spells every HE::impl registry row as a direct C++ call through
# HorizonEngine/HorizonEngineApi.h; the file is compiled INTO he_tests, so a row
# whose cppCall/cppForm/params do not match its function fails this build, and
# test_engine_api_direct.cpp compares each call with the row's invoke. Depends on
# HorizonScene as well: the rows live there, and a changed registry must
# regenerate even if the hc_codegen binary itself comes out unchanged.
# Not named test_*, so the ctest loop does not register it.
set(HE_API_DIRECT_SRC ${CMAKE_CURRENT_BINARY_DIR}/engine_api_direct/engine_api_direct_gen.cpp)
add_custom_command(OUTPUT ${HE_API_DIRECT_SRC}
    COMMAND hc_codegen --api-direct ${HE_API_DIRECT_SRC}
    DEPENDS hc_codegen HorizonScene
    COMMENT "hc_codegen: generating the engine-API direct-call parity source")
target_sources(he_tests PRIVATE ${HE_API_DIRECT_SRC}
    test_engine_api_direct.cpp test_engine_api_header.cpp)
# engine_api_direct.h, which the generated file (in the build tree) includes.
set_source_files_properties(${HE_API_DIRECT_SRC} PROPERTIES
    INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR})

# Build profile probes (Thema 211 step 2): he_tests has one profile, so the same
# probe source is compiled once per profile into its own static library and
# test_build_profile.cpp compares what each copy saw. "default" deliberately
# skips he_target_build_profile to pin the header's fallback. Not named test_*,
# so the ctest loop below does not register them as tests of their own.
foreach(_probe dev release default override)
    set(_lib he_build_profile_probe_${_probe})
    add_library(${_lib} STATIC build_profile_probe.cpp)
    target_compile_features(${_lib} PRIVATE cxx_std_20)
    string(SUBSTRING "${_probe}" 0 1 _head)
    string(SUBSTRING "${_probe}" 1 -1 _tail)
    string(TOUPPER "${_head}" _head)
    target_compile_definitions(${_lib} PRIVATE HE_PROBE_FN=buildProfileProbe${_head}${_tail})
    target_include_directories(${_lib} PRIVATE ${CMAKE_SOURCE_DIR}/src/HE_Core/include)
    target_link_libraries(he_tests PRIVATE ${_lib})
endforeach()
he_target_build_profile(he_build_profile_probe_dev PROFILE dev)
he_target_build_profile(he_build_profile_probe_release PROFILE release)
he_target_build_profile(he_build_profile_probe_override PRIVATE PROFILE release
                        FEATURES TEST_HOOKS=1)
target_sources(he_tests PRIVATE test_build_profile.cpp)

# Compiled-in project configuration (Thema 211 step 4): the test includes the
# generator's checked-in output, so only its own TU gets the fixture directory.
target_sources(he_tests PRIVATE test_game_build_config.cpp)
set_source_files_properties(test_game_build_config.cpp PROPERTIES
    INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/game_build_config
    COMPILE_DEFINITIONS HE_TEST_GAME_BUILD_CONFIG_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/game_build_config/HEGameBuildConfig.h")

# EditorInput.cpp (compiled above) calls the Mac pinch hook, which is ObjC++ on APPLE only
# (the other platforms get the empty one inside EditorInput.cpp).
if(APPLE)
    target_sources(he_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorInputMac.mm)
    set_source_files_properties(${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorInputMac.mm
        PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(he_tests PRIVATE "-framework Cocoa")
endif()

# ─── Process-runner fixture ────────────────────────────────────────────────────
# A real child process, because every bug HE::Proc exists to avoid is invisible
# to a mock: exit codes mangled into wait statuses, streams merged, pipes
# deadlocking on volume, arguments corrupted by quoting, grandchildren surviving
# a kill. The test binary learns its path the same way the hcgen fixture above
# does, so nothing depends on the working directory.
add_executable(he_proc_child proc_child_main.cpp)
# Needs the project standard explicitly: without it MSVC compiled this at an
# older level where std::string::data() still returns const char*, which
# CreateProcessA rejects.
target_compile_features(he_proc_child PRIVATE cxx_std_20)
add_dependencies(he_tests he_proc_child)
target_sources(he_tests PRIVATE test_process_runner.cpp)
target_compile_definitions(he_tests PRIVATE
    HE_TEST_PROC_CHILD="$<TARGET_FILE:he_proc_child>")

# ─── Crash-handler fixture ─────────────────────────────────────────────────────
# A real child that installs CrashHandler and then really dies. What the handler
# does is only observable from outside the process it runs in: the .crash file
# it leaves, and the exit status the OS reports afterwards. A separate binary
# rather than a mode of he_proc_child, which is deliberately dependency-free —
# this one has to link HorizonCore. On Windows it lands next to he_tests, where
# the POST_BUILD step below has already copied the engine DLLs.
add_executable(he_crash_child crash_child_main.cpp)
target_link_libraries(he_crash_child PRIVATE HorizonCore)
target_compile_features(he_crash_child PRIVATE cxx_std_20)
add_dependencies(he_tests he_crash_child)
target_compile_definitions(he_tests PRIVATE
    HE_TEST_CRASH_CHILD="$<TARGET_FILE:he_crash_child>")

# ─── Native game-logic fixture ─────────────────────────────────────────────────
# A real game library of native classes, linked against the engine like a
# game's, loaded at runtime by test_gamelogic_loader.cpp to exercise
# GameLogicLoader end to end.
add_library(test_gamelogic SHARED fixtures/test_gamelogic.cpp)
target_link_libraries(test_gamelogic PRIVATE HorizonCore HorizonScene)
target_compile_features(test_gamelogic PRIVATE cxx_std_20)
add_dependencies(he_tests test_gamelogic)
target_compile_definitions(he_tests PRIVATE
    HE_TEST_GAMELOGIC_LIB="$<TARGET_FILE:test_gamelogic>")

# The engine checkout, for test_gamelogic_build.cpp: it runs the editor's own
# game-logic build against a scaffold CMakeLists, and that file wants exactly
# one thing — HORIZON_ENGINE_DIR. In a deployed editor the same value comes out
# of engineRootFromSdk(); here the build system already knows it.
target_compile_definitions(he_tests PRIVATE
    HE_TEST_ENGINE_ROOT="${CMAKE_SOURCE_DIR}")

# The "Compile HorizonCode" export with a real compiler (Thema 211 step 7): the
# test writes the he_sdk_config.json a development editor writes beside itself
# (src/HE_Editor/CMakeLists.txt), so it needs the same three values.
target_sources(he_tests PRIVATE test_hc_codegen_export_build.cpp)
# …and the native-class build of test_gamelogic_build.cpp needs the same three.
set_source_files_properties(test_gamelogic_build.cpp PROPERTIES
    COMPILE_DEFINITIONS "HE_TEST_GLM_DIR=\"${glm_SOURCE_DIR}\";HE_TEST_CORE_LIB_DIR=\"$<TARGET_FILE_DIR:HorizonCore>\";HE_TEST_SCENE_LIB_DIR=\"$<TARGET_LINKER_FILE_DIR:HorizonScene>\"")
set_source_files_properties(test_hc_codegen_export_build.cpp PROPERTIES
    COMPILE_DEFINITIONS "HE_TEST_GLM_DIR=\"${glm_SOURCE_DIR}\";HE_TEST_CORE_LIB_DIR=\"$<TARGET_FILE_DIR:HorizonCore>\";HE_TEST_SCENE_LIB_DIR=\"$<TARGET_LINKER_FILE_DIR:HorizonScene>\"")

# Real HorizonGame executable path, so the macOS .app-bundle test can exercise
# codesign against a genuine Mach-O (fake bytes cannot be signed).
if(TARGET HorizonGame)
    add_dependencies(he_tests HorizonGame)
    target_compile_definitions(he_tests PRIVATE
        HE_TEST_GAME_EXE="$<TARGET_FILE:HorizonGame>")
endif()

target_link_libraries(he_tests PRIVATE
    HorizonCore
    HorizonNet
    HorizonSourceControl
    HorizonScene
    HorizonImporters
    HorizonTools
    nlohmann_json::nlohmann_json
)

# The editor's SFTP self-update (src/HE_SelfUpdate). Present only when the root
# CMakeLists resolved libssh2, like HorizonContentSync it sits on, so the file is
# added only then (the ctest loop below registers every test_*.cpp source).
if(TARGET HorizonSelfUpdate)
    target_sources(he_tests PRIVATE test_selfupdate.cpp)
    # Help ▸ Check for Updates' session (Thema 186 Schritt 6): ImGui-free on
    # purpose so the editor's half of the update — what the takeover is started
    # with, and that it is not started on its own — runs here on every platform.
    target_sources(he_tests PRIVATE test_editor_selfupdate.cpp
        ${CMAKE_SOURCE_DIR}/src/HE_Editor/EditorSelfUpdate.cpp)
    target_link_libraries(he_tests PRIVATE HorizonSelfUpdate)
    if(WIN32)
        # No rpath on Windows: the two DLLs have to sit beside the test exe, as
        # the engine DLLs above do. HorizonContentSync is the one HorizonSelfUpdate
        # loads; he_tests never linked it before this.
        add_custom_command(TARGET he_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:HorizonSelfUpdate>  $<TARGET_FILE_DIR:he_tests>
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:HorizonContentSync> $<TARGET_FILE_DIR:he_tests>
            VERBATIM
        )
    endif()

    # ─── Takeover fixture: a real HorizonUpdater against a real child process ──
    # test_selfupdate_apply.cpp proves the swap/rollback/relaunch state machine
    # (SelfUpdateApplyCore.cpp) by actually running it: HorizonUpdater as the
    # real executable Takeover.cpp would spawn, and he_fake_editor standing in
    # both for "the editor being waited on" and "the build being relaunched" —
    # none of what this exercises (CreateProcess/posix_spawn, directory rename,
    # a health-watch timeout) is visible to a mock.
    add_executable(he_fake_editor helpers/fake_editor.cpp)
    target_compile_features(he_fake_editor PRIVATE cxx_std_20)
    add_dependencies(he_tests he_fake_editor HorizonUpdater)
    target_sources(he_tests PRIVATE test_selfupdate_apply.cpp)
    target_compile_definitions(he_tests PRIVATE
        HE_TEST_FAKE_EDITOR_EXE="$<TARGET_FILE:he_fake_editor>"
        HE_TEST_UPDATER_EXE="$<TARGET_FILE:HorizonUpdater>")
endif()

# The EngineContent manifest regression test (Thema 187, Schritt 3): drives the
# real EngineContentSync refresh, so it needs HorizonContentSync (present only
# with libssh2, like HorizonSelfUpdate) and its private src/ for CsRename.h. Its
# ctest entry gets its own HOME/APPDATA below — see the ENVIRONMENT after the loop.
if(TARGET HorizonContentSync)
    # test_sftp_connection.cpp: SftpConnection's session reuse (CSY-101); its live
    # case runs only with HE_TEST_SFTP pointing at a throwaway server.
    target_sources(he_tests PRIVATE test_engine_content_manifest_refresh.cpp test_sftp_connection.cpp)
    # LandscapeFoliageLayer through publish scan / manifest / passive pull, no server (Thema 327)
    target_sources(he_tests PRIVATE test_landscape_foliage_sync.cpp)
    # a cached EngineContent file the server replaced is dropped (CacheFreshness.h)
    target_sources(he_tests PRIVATE test_content_cache_freshness.cpp)
    # Thema 194 step 3: the new HTTP content-server client (manifest + file fetch), against a
    # real loopback server — no SFTP, no EngineContentSync singleton, see the file's own comment.
    target_sources(he_tests PRIVATE test_content_server_client.cpp)
    target_link_libraries(he_tests PRIVATE HorizonContentSync)
    target_include_directories(he_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/HE_ContentSync/src)
    if(WIN32)
        add_custom_command(TARGET he_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:HorizonContentSync> $<TARGET_FILE_DIR:he_tests>
            VERBATIM
        )
    endif()
endif()

# Shared material shader layer (CPU-only: glslang + SPIRV-Cross under the hood) — lets
# the material-graph tests validate that GENERATED GLSL cross-compiles through the REAL
# path (standard vertex + lighting preamble + fragment) for the Metal + GL targets.
target_link_libraries(he_tests PRIVATE he_materialshader)
# test_upscaler_fallback.cpp: Intel XeSS's jitter sequence (XessSr::jitter, pure; a stub without the SDK elsewhere).
target_link_libraries(he_tests PRIVATE he_xess)
# test_fsr1.cpp: AMD FSR 1's constant setup and the embedded header text (HE::Fsr1).
target_link_libraries(he_tests PRIVATE he_fsr1)
# test_sky_shader.cpp calls he::shaderc directly, as the Vulkan/D3D sky passes do
# (he_materialshader links it PRIVATE, so its header does not come along).
target_link_libraries(he_tests PRIVATE he_shadercompiler)
# The TARGET is always there now (A3b Teil 2 — without glslang it is built against the
# stub), so "can I link it" stopped being the question. The question these cases ask is
# "can this build actually cross-compile", and only HE_HAVE_SHADERC answers that: a
# -DHE_ENABLE_SHADERC=OFF build compiles every one of them into a guaranteed failure.
if(HE_HAVE_SHADERC)
    target_compile_definitions(he_tests PRIVATE HE_TESTS_HAVE_SHADERC=1)
    # On Windows the material-graph tests go one step further than emission and
    # run the emitted HLSL through the REAL D3DCompile (vs_5_0 / ps_5_0), the
    # call D3D11Renderer and D3D12Renderer make for every graph material. FXC
    # is the only judge of register limits (X4509) and intrinsic spelling that
    # SPIRV-Cross's "ok" says nothing about. d3dcompiler_47.dll ships with
    # Windows, so no SDK component beyond the headers is needed. d3d12 + dxgi:
    # the Thema-56 cases build the material root signature and a real PSO on a
    # WARP device (CreateGraphicsPipelineState is the only judge of "does the
    # root signature cover every register the bytecode binds"); WARP ships with
    # Windows too, so a runner without a GPU still gets the verdict. d3d11: the
    # Thema-57 case draws a wired Landscape Layer Blend on a D3D11 WARP device
    # through the same per-draw bindings D3D11Renderer uses (t14 + s0) and reads
    # the pixel back — the only D3D11 execution this tree gets without a GPU.
    if(WIN32)
        target_link_libraries(he_tests PRIVATE d3dcompiler d3d12 d3d11 dxgi)
    endif()
    # SPIRV-Cross reflection (Thema 117): the Vulkan material cases ask which
    # descriptors a node shader's SPIR-V STATICALLY uses and hold them against
    # VulkanMaterialLayout.h — the one Vulkan check without a device in CI.
    # he_shadercompiler links it PRIVATE, so its headers do not come along.
    target_link_libraries(he_tests PRIVATE spirv-cross-core)
    # glslang itself (Thema 117, Schritt 6): the GL 4.3 case parses the emitted
    # GLSL 4.30 in plain OpenGL mode and links vertex + fragment — the one GL 4.3
    # check without a GL 4.3 context.
    target_link_libraries(he_tests PRIVATE glslang glslang-default-resource-limits)
endif()

# The D3D11/D3D12 shader managers (Thema 62): compiled straight into the test
# exe like the other HorizonRendering sources above — RendererD3D11/D3D12 would
# drag the whole backends in, and neither renderer instantiates these classes
# anyway. The test drives them on a WARP device and reads COM refcounts across
# cleanup(). Independent of HE_HAVE_SHADERC: D3DCompile needs no glslang. Added
# BEFORE the per-file ctest registration below so the test gets its own entry.
if(WIN32)
    target_sources(he_tests PRIVATE
        test_d3d_shader_manager.cpp
        ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/Backends/D3D11/D3D11ShaderManager.cpp
        ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/Backends/D3D12/D3D12ShaderManager.cpp)
    target_link_libraries(he_tests PRIVATE d3dcompiler d3d11)
    # The FXC bytecode cache both renderers start from (Thema 196): header-only
    # under src/Backends/D3D_Shared, driven through timedD3DCompile.
    target_sources(he_tests PRIVATE test_d3d_shader_cache.cpp)
    target_include_directories(he_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src)
endif()

# The Vulkan shader manager (review 4, findings 385/386): compiled straight into
# the test exe, same reasoning as the D3D managers above — load() needs no
# VkDevice to exercise its id allocation and file-to-SPIR-V-bytes path, so this
# runs without a Vulkan driver, CI included.
if(HE_VULKAN_ENABLED)
    target_sources(he_tests PRIVATE
        test_vulkan_shader_manager.cpp
        ${CMAKE_SOURCE_DIR}/src/HE_Rendering/src/Backends/Vulkan/VulkanShaderManager.cpp)
    target_link_libraries(he_tests PRIVATE Vulkan::Vulkan)
endif()

# One ctest entry per test SOURCE FILE, not one for the whole binary.
#
# The suite is wait-bound, not CPU-bound: it spawns real git processes, kills
# child processes, shakes hands over loopback sockets and polls with sleeps.
# Measured on an M-series Mac: one serial process needs ~430 s (CI: 442 s),
# while the test bodies themselves sum to ~31 s and the same 1893 cases spread
# over eight processes finish in 11 s. Splitting the registration is what lets
# `ctest -j` turn that waiting into overlap; nothing about the tests changes.
#
# Each entry gets its OWN temp directory. Several tests write fixed file names
# into temp_directory_path(), which is harmless in sequence and a race the
# moment two processes do it at once.
#
# The root has to sit OUTSIDE this repository, not under the build directory:
# the git tests assert that a plain directory is NOT a repository, and
# findRepoRoot walks upwards — a temp directory inside the checkout finds
# HorizonEngine's own .git and the assertion flips.
if(WIN32)
    set(_he_tmp_root "$ENV{TEMP}/he_tests")
elseif(DEFINED ENV{TMPDIR})
    set(_he_tmp_root "$ENV{TMPDIR}/he_tests")
else()
    set(_he_tmp_root "/tmp/he_tests")
endif()
# Windows hands back backslashes, which CMake would read as escapes inside the
# ENVIRONMENT property.
file(TO_CMAKE_PATH "${_he_tmp_root}" _he_tmp_root)

get_target_property(_he_test_sources he_tests SOURCES)
foreach(_src IN LISTS _he_test_sources)
    get_filename_component(_name "${_src}" NAME)
    # main.cpp and proc_child_main.cpp carry no test cases (the latter is the
    # helper binary's entry point, compiled in but never a test on its own).
    if(NOT _name MATCHES "^test_.*\\.cpp$")
        continue()
    endif()
    get_filename_component(_stem "${_name}" NAME_WE)
    set(_tmp "${_he_tmp_root}/${_stem}")
    file(MAKE_DIRECTORY "${_tmp}")
    add_test(NAME ${_stem} COMMAND he_tests --source-file=*${_name})
    # TMPDIR is what std::filesystem::temp_directory_path() reads on macOS and
    # Linux, TMP/TEMP on Windows. Set all three so the isolation holds anywhere.
    set_tests_properties(${_stem} PROPERTIES
        ENVIRONMENT "TMPDIR=${_tmp};TMP=${_tmp};TEMP=${_tmp}")
endforeach()

# EngineContentSync writes the cached manifest into GlobalState::engineContentCacheDir(),
# which resolves once per process from HOME (macOS), XDG_CONFIG_HOME (Linux) or
# APPDATA (Windows) — on a developer machine, the real catalogue. Point all three
# into the test's own temp dir; the test refuses to run without
# HE_TEST_ENGINE_CONTENT_HOME. set_tests_properties REPLACES the ENVIRONMENT set
# in the loop, so the TMPDIR trio is repeated.
if(TARGET HorizonContentSync)
    set(_tmp "${_he_tmp_root}/test_engine_content_manifest_refresh")
    set(_home "${_tmp}/home")
    file(MAKE_DIRECTORY "${_home}")
    set_tests_properties(test_engine_content_manifest_refresh PROPERTIES
        ENVIRONMENT "TMPDIR=${_tmp};TMP=${_tmp};TEMP=${_tmp};HOME=${_home};XDG_CONFIG_HOME=${_home};APPDATA=${_home};HE_TEST_ENGINE_CONTENT_HOME=${_home}")
endif()

# ── "Does every control explain itself?" ─────────────────────────────────────
# A missing tooltip is invisible: nothing fails to build and nothing fails a
# test, the user just hovers and gets nothing. The audit walks the panels'
# SOURCE for labelled widgets and holds them against the help table, which is
# why it is a script rather than a doctest — C++ cannot read its own call sites.
# It fails when an area gains an uncovered control, against the baseline
# recorded in the script itself.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    add_test(NAME editor_help_audit
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/scripts/editor_help_audit.py" --check)
endif()

# ── The stdio MCP shim ───────────────────────────────────────────────────────
# scripts/he_mcp.py is what an MCP client actually starts; the editor's bridge
# is on the far side of a socket. It is Python, so it is tested in Python — and
# as a SUBPROCESS over real pipes, because the three ways it can break a client
# (something other than JSON-RPC on stdout, an answer to a notification, a
# missing flush) are invisible from inside the process. The editor side is a
# fake TCP server in the test, so this needs no editor, no GUI and no build.
if(Python3_Interpreter_FOUND)
    add_test(NAME he_mcp_shim
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tests/test_he_mcp.py")
endif()

# ── "Does a double-click on a .heproj open the editor?" ──────────────────────
# macOS registers the type in Info.plist; Windows and Linux ship a ZIP / tarball with
# no installer, so the registration is files inside the package (FileTypes/, from
# scripts/windows_assets and scripts/linux_assets). This holds those files to ONE
# name for the type on all three platforms, validates them, and on a POSIX machine
# runs the Linux installer for real against a throwaway XDG_DATA_HOME. Python, because
# what it checks is files and a shell script, and because the Windows half of the
# same question is answered on the Windows runner by check_heproj_registration.ps1.
# CI additionally passes --package to prove the deployed package carries the files.
if(Python3_Interpreter_FOUND)
    add_test(NAME heproj_file_types
             COMMAND ${Python3_EXECUTABLE}
                     "${CMAKE_SOURCE_DIR}/tests/test_heproj_file_types.py")
endif()

# ── "Does a game build against the engine SDK?" (Thema 211 steps 5 and 9) ───
# Installs this tree's HorizonSDK component (its lib set of the one SDK), moves
# it, checks that only compiler input is in it, and builds two projects that see
# nothing of this tree: a probe (one call into each library, the profile it was
# handed, a missing lib set and a stale header stamp refused) and the shipped
# template, i.e. HorizonGame from the SDK with the golden HEGameBuildConfig.h
# compiled in. Both lib sets in one SDK: run the driver by hand with
# -DHE_BUILD_DIR_2=<release tree> -DHE_PROFILE_2=release. Same
# generator and compilers as this tree; the work dir sits in the build tree, not
# in /tmp. Needs the engine libraries built (an ordinary full build).
add_test(NAME sdk_example_project
         COMMAND ${CMAKE_COMMAND}
                 "-DHE_BUILD_DIR=${CMAKE_BINARY_DIR}"
                 "-DHE_SOURCE_DIR=${CMAKE_SOURCE_DIR}"
                 "-DHE_WORK_DIR=${CMAKE_BINARY_DIR}/sdk-test"
                 "-DHE_PROFILE=${HE_BUILD_PROFILE}"
                 "-DHE_CONFIG=$<IF:$<BOOL:$<CONFIG>>,$<CONFIG>,Release>"
                 "-DHE_GENERATOR=${CMAKE_GENERATOR}"
                 "-DHE_GENERATOR_PLATFORM=${CMAKE_GENERATOR_PLATFORM}"
                 "-DHE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
                 "-DHE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
                 "-DHE_OBJCXX_COMPILER=${CMAKE_OBJCXX_COMPILER}"
                 -P "${CMAKE_SOURCE_DIR}/tests/sdk_example/run_sdk_example.cmake")
set_tests_properties(sdk_example_project PROPERTIES TIMEOUT 1500 LABELS sdk)

# The socket tests bind ephemeral ports, but they also probe the LAN (SSDP
# multicast) and hand sessions between two live endpoints. Letting two of them
# run at the same instant makes a failure depend on the scheduler, which is the
# one thing a test may never do. They share a lock, so they serialise against
# each other while the other hundred files still run in parallel.
set(_he_net_tests test_net_tcp test_net_relay test_net_team test_team_ui test_team_sync test_team_sync_ui test_net_udp test_net_secure test_net_discovery test_net_collab
                  test_net_directory test_collab_controller test_net_game_session
                  test_mcp_tools_collab)
foreach(_t IN LISTS _he_net_tests)
    if(TEST ${_t})
        set_tests_properties(${_t} PROPERTIES RESOURCE_LOCK he_net)
    endif()
endforeach()

# The two-endpoint collaboration test is the one that measures time rather than
# just using it: it pumps both ends until a deadline and fails if the handshake
# has not landed by then. Under a full -j load it missed that deadline once in
# four runs — a scheduler-dependent failure, which is worse than a slow test.
# RUN_SERIAL gives it the machine for the four seconds it needs.
if(TEST test_collab_controller)
    set_tests_properties(test_collab_controller PROPERTIES RUN_SERIAL TRUE)
endif()

# Same story, one case deep: every gameplay-session test but one runs on an
# injected transport and a simulated clock, and that one brings up host() and
# joinDirect() over real localhost UDP against a five-second deadline. Under a
# full -j load a deadline is a race against the scheduler unless the test has
# the machine.
if(TEST test_net_game_session)
    set_tests_properties(test_net_game_session PROPERTIES RUN_SERIAL TRUE)
endif()

# On Windows the test binary is in tests/ but the engine DLLs are in per-target
# subdirectories. There is no rpath equivalent, so copy the DLLs next to the exe
# via POST_BUILD (mirrors he_deploy_dll). SDL3.dll is needed transitively by
# HorizonCore.dll even though tests don't use it directly.
if(WIN32)
    add_custom_command(TARGET he_tests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:HorizonCore>  $<TARGET_FILE_DIR:he_tests>
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:HorizonNet>   $<TARGET_FILE_DIR:he_tests>
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:HorizonSourceControl> $<TARGET_FILE_DIR:he_tests>
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:HorizonScene> $<TARGET_FILE_DIR:he_tests>
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:HorizonTools> $<TARGET_FILE_DIR:he_tests>
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:SDL3-shared>  $<TARGET_FILE_DIR:he_tests>
        VERBATIM
    )
    # The Python plugin must sit NEXT TO HorizonScene.dll — and on Windows the
    # copy above relocates HorizonScene beside the test exe, so the loader's
    # thisLibraryDir() points HERE, not at src/HE_Scene. Without this copy the
    # ScriptContext-path Python tests fail with "No Python plugin at …" while
    # Linux/macOS pass (their rpath loads HorizonScene from its build dir,
    # where the plugin already is).
    if(HE_HAVE_PYTHON)
        add_custom_command(TARGET he_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:HorizonPython> $<TARGET_FILE_DIR:he_tests>
            VERBATIM
        )
    endif()
endif()
