# Compile the real CPU algorithms without linking game, engine, UI or starting
# any devices. The asset API exposes bgfx handles, so headers are still needed.
find_package(Threads REQUIRED)
add_library(world_logic_cpu STATIC
    ${PROJECT_SOURCE_DIR}/src/game/world/world.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/topology/sphere_octahedral.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/topology/surface_topology.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/topology/surface_field.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/generation/features/definition.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/generation/features/catalog.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/generation/features/ice_profile.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/generation/features/regional.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/generation/features/spatial.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/generation/features/load.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/generation/features/soil_effects.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/generation/features/effects.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/generation/location_generator.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/generation/terrain_sampler.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/generation/soil_quality.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/generation/landforms.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/generation/landform_conflicts.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/generation/landmark_topology.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/generation/natural_shape.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/hydrology/lava_flow.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/hydrology/reservoirs.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/hydrology/fluid_cell.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/hydrology/generated_hydrology.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/generation/world_generator.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/generation/sphere_generation.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/generation/world_generation_task.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/preview/preview_stage.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/preview/preview_river_clip.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/preview/preview_raster.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/preview/preview_surface.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/preview/preview_trees.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/preview/preview_regional.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/preview/preview_site.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/preview/preview_atlas.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/preview/preview_planet.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/preview/preview_sphere.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/preview/preview_build.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/preview/preview_symbols.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/hydrology/generated_rivers.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/generation/surface_sampler.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/lod/terrain_lod.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/voxels/tile_shape.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/voxels/tile_piece.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/weather/snow_settlement.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/weather/snow_cover.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/hydrology/surface_ice.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/chunk/chunk.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/grounded_probe.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/physics/voxel_collision.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/physics/falling_payload.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/chunk/chunk_mesher.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/chunk/chunk_lava.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/chunk/chunk_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/lighting/sunlight_propagator.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/lighting/block_light_propagator.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/lighting/light_sources.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/climate/thermal_sources.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/climate/thermal_source_tracker.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/climate/local_temperature.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/climate/room_air.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/lighting/lod_light_map.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/sky/sky_occlusion_map.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/sky/sky_diffuse_map.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/sky/sky_column.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/sky/sky_height_map.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/lighting/light_volume.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/lighting/voxel_light.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/lighting/diffuse_skylight.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/lighting/diffuse_volumes.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/editing/world_editor.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/editing/terrain_edits.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/editing/terrain_edit_tracker.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/chunk/location_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/save/chunk_codec.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/save/flora_codec.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/flora/flora_generator.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/flora/flora_mesh_builder.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/flora/flora_simulation.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/trees/tree_skeleton.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/trees/tree_rasterizer.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/structures/structure_voxels.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/structures/structure_overrides.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/trees/tree_wood_lod.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/trees/tree_generator.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/trees/tree_foliage_builder.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/trees/tree_simulation.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/save/region_file.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/save/region_store.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/save/feature_codec.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/save/world_map_codec.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/save/world_meta.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/save/save_catalog.cpp
    ${PROJECT_SOURCE_DIR}/src/game/states/world_entry.cpp
    ${PROJECT_SOURCE_DIR}/src/game/scripting/item_script_loader.cpp
    ${PROJECT_SOURCE_DIR}/src/game/items/item_registry.cpp
    ${PROJECT_SOURCE_DIR}/src/game/items/item_store.cpp
    ${PROJECT_SOURCE_DIR}/src/game/items/carry.cpp
    ${PROJECT_SOURCE_DIR}/src/game/actions/interaction.cpp
    ${PROJECT_SOURCE_DIR}/src/game/actions/action_service.cpp
    ${PROJECT_SOURCE_DIR}/src/game/actions/world_action.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/save/terrain_edits_codec.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/save/light_sources_codec.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/save/thermal_sources_codec.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/save/trees_codec.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/save/structures_codec.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/save/falling_codec.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/save/sky_codec.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/save/items_codec.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/save/placeables_codec.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/save/loose_drops_codec.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/save/actions_codec.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/placeables/placed_item_store.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/placeables/full_cell_overlay.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/placeables/loose_drops.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/placeables/placement.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/placeables/item_collider.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/placeables/picking.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/placeables/placed_item_collision.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/placeables/construction.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/placeables/composites.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/placeables/support_loss.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/placeables/loose_drop_physics.cpp
    ${PROJECT_SOURCE_DIR}/src/engine/serialization/binary_stream.cpp
    ${PROJECT_SOURCE_DIR}/src/engine/serialization/compression.cpp
    ${PROJECT_SOURCE_DIR}/src/engine/serialization/section_container.cpp
    ${PROJECT_SOURCE_DIR}/src/engine/serialization/file_io.cpp
)
target_include_directories(world_logic_cpu PUBLIC
    ${PROJECT_SOURCE_DIR}/src/game
    ${PROJECT_SOURCE_DIR}/src/engine
)
target_include_directories(world_logic_cpu SYSTEM PUBLIC
    "$<TARGET_PROPERTY:bgfx,INTERFACE_INCLUDE_DIRECTORIES>"
)
target_link_libraries(world_logic_cpu PUBLIC
    BS_thread_pool nlohmann_json i18n Threads::Threads libzstd_static bx physics
    Luau.VM Luau.Compiler engine
)
add_executable(world_logic_tests
    support/test_main.cpp
    unit/game/world/feature_definition_tests.cpp
    unit/game/world/feature_atlas_tests.cpp
    unit/game/world/feature_mod_tests.cpp
    unit/game/world/feature_regional_tests.cpp
    unit/game/world/tile_shape_tests.cpp
    unit/game/world/tile_piece_tests.cpp
    unit/game/world/snow_settlement_tests.cpp
    unit/game/world/fluid_cell_tests.cpp
    unit/game/world/surface_ice_tests.cpp
    unit/game/world/climate_tests.cpp
    unit/game/world/weather_tests.cpp
    unit/game/world/thermal_tests.cpp
    unit/game/world/room_air_tests.cpp
    unit/game/world/chunk_piece_tests.cpp
    unit/game/world/tile_interaction_tests.cpp
    unit/game/world/generation_tests.cpp
    unit/game/world/landform_tests.cpp
    unit/game/world/landmark_topology_tests.cpp
    unit/game/world/hydrology_tests.cpp
    unit/game/world/liquid_cadence_tests.cpp
    unit/game/world/soil_tests.cpp
    unit/game/world/soil_quality_tests.cpp
    unit/game/world/vegetation_tests.cpp
    unit/game/world/coral_tests.cpp
    unit/game/world/terrain_tests.cpp
    unit/game/world/lod_tests.cpp
    unit/game/world/mesh_tests.cpp
    unit/game/world/terrain_edit_tests.cpp
    unit/game/world/light_volume_tests.cpp
    unit/game/world/world_editor_tests.cpp
    unit/game/world/world_tests.cpp
    unit/game/world/world_wrap_tests.cpp
    unit/game/world/sphere_projection_tests.cpp
    unit/game/world/sphere_topology_tests.cpp
    unit/game/world/sphere_world_tests.cpp
    unit/game/world/sphere_generation_tests.cpp
    unit/game/world/sphere_chunk_tests.cpp
    unit/game/world/sphere_physics_tests.cpp
    unit/game/world/sphere_items_tests.cpp
    unit/game/world/sphere_render_tests.cpp
    unit/game/world/sphere_scope_tests.cpp
    unit/game/world/preview_transform_tests.cpp
    unit/game/world/preview_navigation_tests.cpp
    unit/game/world/preview_planet_tests.cpp
    unit/game/world/preview_sphere_tests.cpp
    unit/game/world/preview_stage_tests.cpp
    unit/game/world/preview_river_clip_tests.cpp
    unit/game/world/preview_raster_tests.cpp
    unit/game/world/preview_regional_tests.cpp
    unit/game/world/preview_site_tests.cpp
    unit/game/world/preview_atlas_tests.cpp
    unit/game/world/world_dimensions_tests.cpp
    unit/game/scripting/item_script_loader_tests.cpp
    unit/game/items/item_registry_tests.cpp
    unit/game/items/item_store_tests.cpp
    unit/game/items/carry_tests.cpp
    unit/game/items/interaction_tests.cpp
    unit/game/items/action_service_tests.cpp
    unit/game/world/placeable_store_tests.cpp
    unit/game/world/full_cell_obstruction_tests.cpp
    unit/game/world/placement_tests.cpp
    unit/game/world/picking_tests.cpp
    unit/game/world/item_collision_tests.cpp
    unit/game/world/construction_tests.cpp
    unit/game/world/composite_tests.cpp
    unit/game/world/support_loss_tests.cpp
    unit/game/items/block_tests.cpp
    integration/world_lighting_tests.cpp
    integration/diffuse_skylight_tests.cpp
    integration/sunlight_boundary_tests.cpp
    integration/lighting_priority_tests.cpp
    integration/region_persistence_tests.cpp
    integration/block_light_tests.cpp
    unit/game/items/light_emission_tests.cpp
    unit/game/world/light_shadow_tests.cpp
    unit/engine/serialization/binary_stream_tests.cpp
    unit/game/world/save_codec_tests.cpp
    unit/game/world/start_tile_tests.cpp
    unit/game/world/ground_cover_tests.cpp
    unit/game/world/flora_tests.cpp
    unit/game/items/flora_data_tests.cpp
    unit/game/items/tree_data_tests.cpp
    unit/game/world/tree_tests.cpp
    unit/game/world/structure_voxels_tests.cpp
    unit/game/world/sky_tests.cpp
    unit/game/world/physics_tests.cpp
    unit/game/world/falling_payload_tests.cpp
)
target_compile_definitions(world_logic_tests PRIVATE
    SELECTOR_ROOT="${PROJECT_SOURCE_DIR}")
add_executable(lighting_benchmark benchmarks/lighting_benchmark.cpp)
add_executable(falling_benchmark benchmarks/falling_benchmark.cpp)
option(ANYMALSIMA_TEST_SANITIZERS "Instrument logic tests with ASan and UBSan" OFF)
# Compile only the two placement units with trace hooks. Their ordinary
# static-library definitions remain available to all other headless targets.
# Asset-free geometry probes still execute the shipped placement rules.
set_property(SOURCE ${PROJECT_SOURCE_DIR}/src/game/world/generation/world_generator.cpp
    APPEND PROPERTY COMPILE_DEFINITIONS ANYM_SELECTOR_FIXTURE
    SELECTOR_ROOT="${PROJECT_SOURCE_DIR}")
set_property(SOURCE ${PROJECT_SOURCE_DIR}/src/game/world/generation/world_generator.cpp
    APPEND PROPERTY INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/support")
add_library(feature_trace_units OBJECT
    ${PROJECT_SOURCE_DIR}/src/game/world/generation/world_generator.cpp
    ${PROJECT_SOURCE_DIR}/src/game/world/generation/sphere_generation.cpp)
target_link_libraries(feature_trace_units PRIVATE world_logic_cpu)
add_executable(feature_export integration/feature_export.cpp)
add_executable(feature_climate integration/feature_climate.cpp)
add_executable(feature_performance benchmarks/feature_performance.cpp)
foreach(target feature_trace_units feature_export feature_climate)
    target_compile_definitions(${target} PRIVATE ANYM_FEATURE_EXPORT
        ASSET_ROOT="${PROJECT_SOURCE_DIR}"
        SOIL_CONTENT_DIR="${PROJECT_SOURCE_DIR}/assets/data")
endforeach()
foreach(target feature_export feature_climate)
    target_link_libraries(${target} PRIVATE feature_trace_units)
endforeach()
target_compile_definitions(feature_performance PRIVATE
    FEATURE_BENCH_CATALOG ASSET_ROOT="${PROJECT_SOURCE_DIR}"
    SOIL_CONTENT_DIR="${PROJECT_SOURCE_DIR}/assets/data")
add_test(NAME game.world.feature_performance
    COMMAND feature_performance --check)
set_tests_properties(game.world.feature_performance PROPERTIES
    LABELS "unit;gameplay;world" TIMEOUT 120)
foreach(shape torus sphere)
    add_test(NAME game.world.feature_climate_${shape} COMMAND feature_climate ${shape})
    set_tests_properties(game.world.feature_climate_${shape} PROPERTIES
        LABELS "integration;gameplay;world" TIMEOUT 30)
endforeach()

foreach(target world_logic_cpu feature_trace_units feature_export feature_climate feature_performance world_logic_tests lighting_benchmark falling_benchmark)
    if(NOT target STREQUAL "world_logic_cpu" AND NOT target STREQUAL "feature_trace_units")
        target_link_libraries(${target} PRIVATE world_logic_cpu)
        target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support)
    endif()
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    if(ANYMALSIMA_TEST_SANITIZERS)
        if(NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            message(FATAL_ERROR "Test sanitizers require GCC or Clang")
        endif()
        target_compile_options(${target} PRIVATE
            -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(${target} PRIVATE -fsanitize=address,undefined)
    endif()
endforeach()

set(world_cases
    feature_atlas_schema_and_revision
    feature_atlas_errors
    feature_atlas_base_raster_parity
    feature_atlas_texture_sprite_orientation_and_alpha
    feature_atlas_single_view_ownerless_clamp_and_styles
    feature_atlas_owner_dedup_priority_layer_and_clipping
    feature_atlas_spatial_scan_and_cancellation
    feature_atlas_preview_build_stage_world_and_save_roundtrip
    feature_atlas_inspection_labels_keep_legacy_order
    feature_mod_roundtrip
    feature_landform_relief
    feature_landform_clusters
    feature_landform_cone
    feature_landform_strip
    feature_landform_ridge
    feature_landform_ice
    feature_water_wetlands
    feature_water_results
    feature_water_climate
    feature_polar_profile
    feature_water_composite
    feature_landform_snapshot
    feature_schema
    feature_terrain_role_binding
    feature_footprint_limits
    feature_set_capture
    feature_key_filters
    feature_humidity
    feature_noise_samples
    feature_noise_errors
    feature_tags
    feature_tag_errors
    feature_regional_evaluation
    feature_selector_tree
    feature_spatial_cells
    feature_spatial_footprints
    feature_spatial_errors
    feature_shipped_thresholds
    feature_shipped_override
    feature_regional_errors
    feature_stage_rolls
    feature_effect_writes
    feature_stage_conflicts
    feature_stage_errors
    feature_vegetation_membership_errors
    feature_soil_binding
    feature_soil_errors
    feature_soil_operations
    feature_soil_surface_writes
    feature_effect_schema
    feature_effect_errors
    feature_effect_parity
    feature_effect_runtime
    feature_effect_mod_world
    feature_effect_snapshot_defaults
    feature_effect_material_errors
    feature_material_roles
    feature_material_errors
    feature_material_runtime
    feature_world_material_runtime
    feature_world_context
    feature_snapshot_defaults
    feature_extension_barriers
    feature_context_reload
    feature_map_validation
    feature_snapshot_reload
    feature_permafrost_columns
    feature_schema_errors
    feature_compile_order
    feature_compile_errors
    feature_manifest
    feature_beach_parity
    feature_catalog_replacement
    tile_shape_profiles
    tile_shape_seams
    tile_shape_intersections
    tile_shape_storage
    tile_shape_snapshots
    tile_piece_layers
    tile_piece_complementary_profiles
    tile_piece_wall_and_layer
    tile_piece_clipping_and_rejection
    tile_piece_free_volume
    tile_piece_free_space_between
    snow_settlement_ramp_wedge
    polar_pack_generation_excavation_and_reload
    polar_pack_exposure_saturation_and_thaw
    polar_pack_refill_stops_at_the_local_seasonal_surface
    polar_snow_flat_excavation_uses_direct_capped_refill
    polar_pack_starting_climate
    polar_pack_direct_baseline_work
    polar_pack_shelf_near_a_steep_slope
    snow_weather_starts_a_pack_above_the_floor
    snow_save_normalizes_ramp_support_roundoff
    seasonal_snow_blends_at_old_latitude_cutoff
    seasonal_snow_has_no_region_step
    snow_local_edit_and_loose_excavation_roundtrip
    seasonal_snow_fills_deep_ramps
    polar_pack_exterior_and_partial_projection
    snow_roof_proxy_survives_unload
    snow_settlement_ramp_wedge_incremental
    snow_settlement_draining_ramp
    snow_settlement_blocked_toe
    snow_settlement_equal_outlets
    snow_settlement_diagonal_ramp_split
    snow_settlement_opposed_slopes
    snow_settlement_stacked_ledges
    snow_settlement_cross_region
    snow_settlement_bounded_pending
    snow_settlement_closed_map_edge
    snow_settlement_top_sink
    snow_settlement_gentle_slope_pocket
    polar_pack_excavates_projected_pieces
    snow_cover_projects_settlement
    snow_cover_refreshes_only_changed_resident_columns
    snow_settlement_serialization
    surface_ice_stage_progression_and_balance
    surface_ice_sliced_sweep_matches_full_update
    surface_ice_shallow_bank_freezes_through_first
    surface_ice_thaw_restores_liquid_and_substage_progress
    surface_ice_flowing_reach_forms_ice_slower
    surface_ice_projects_a_fractional_lid_and_distant_top
    surface_ice_fractional_lid_supports_weather_snow
    surface_ice_regional_features_supply_deep_and_sea_ice
    surface_ice_drained_lid_thaws_once_after_reload
    surface_ice_seasonal_cover_uses_water_source
    surface_ice_fractures_do_not_freeze_runoff_films
    surface_ice_loads_under_one_metre
    surface_ice_break_restores_only_the_contacted_patch
    climate_calendar_dates
    climate_year_curve_continuous
    climate_opposite_seasons_and_latitude
    climate_position_continuity
    climate_daily_range_and_elevation
    climate_map_less_fallback
    climate_clock_pause_and_midnight_save
    weather_field_reproducible_and_seeded
    weather_x_seam_is_continuous
    weather_presentation_sphere_region_images_agree
    weather_cloud_window_survives_flight
    weather_cloud_drift_survives_sphere_turn
    weather_time_is_continuous
    weather_condition_thresholds
    weather_temperature_and_rate_bounds
    weather_storms_cover_many_regions
    weather_opposite_seasons
    weather_exposure_closed_roofs_and_cave
    weather_exposure_roof_edge_above_ramp_and_wrap
    weather_snow_hatch_timing
    weather_snow_and_melt_interval_accounting
    weather_melt_uncovers_vegetation
    weather_snowmelt_converts_into_the_water_ledger
    weather_rain_on_liquid_reaches_the_water_boundary
    weather_history_shelter_travel_and_reload
    weather_history_dated_exposure_change
    weather_history_full_year_skip_visit_order
    weather_history_saves_require_current_format
    weather_history_dated_cells_wrap_and_clamp
    weather_history_pending_transfer_survives_checkpoint
    weather_presentation_fixture_wrap_and_handoff
    weather_presentation_dated_reload_and_lod_cache
    thermal_registry_lifecycle
    thermal_local_temperature_attenuation
    thermal_barrier_and_opening
    thermal_regional_dated_handover
    thermal_x_wrap
    thermal_tracker_block_lifecycle
    thermal_carried_source_save_roundtrip
    thermal_target_controller_schema_and_hysteresis
    room_air_detects_sealed_and_leaky_rooms
    room_air_walls_store_heat_and_door_leakage_cools_air
    room_air_thermostat_saturates_with_an_open_door
    room_air_store_roundtrip
    room_air_records_reject_bad_room_sections
    weather_melt_uses_local_temperature_offset
    chunk_piece_storage
    chunk_piece_border_snapshot
    chunk_piece_mesh_revision
    compound_mesh_materials_and_seam
    compound_build_pick_walk
    environment_snow_pick_walk_mesh
    polar_pack_editor_removes_only_the_picked_interval
    loose_snow_editor_removes_the_picked_cell
    compound_sky_and_save
    tile_classification
    generation_surface_layers
    generation_sea_level
    generation_feature_ice_and_snow_blocks
    generation_chunk_seam
    generation_reused_chunk
    generation_repeatable
    layers_cover_depth
    layers_depth_limit
    layers_missing_rock
    layers_shared_absolute_strata_agree_across_regions
    layers_strata_form_regional_clusters
    glacier_layout_and_selection
    glacier_spacing_and_coastal_preference
    glacier_columns_and_snow
    glacier_snow_and_lod_edges
    glacier_natural_seed_sites
    volcano_avoids_wide_relief
    volcano_shape_and_control
    volcano_natural_seed_sites
    volcano_wrapped_columns_match
    volcano_version_gate_keeps_legacy_surface
    volcano_lava_pool_and_vent_column
    volcano_molten_lod_tracks_volume_and_cooling
    volcano_lava_mesh_exposes_top_and_sides
             volcano_release_through_world_edit_and_reload
             volcano_finite_lava_sill_cooling_and_water_contact
             volcano_lava_catches_up_after_clock_jumps
    volcano_height_classes_and_cluster_core
    volcano_overlapping_cones_merge_by_max
    volcano_lower_flank_keeps_real_soil
    volcano_vent_heat_is_local
    volcano_vent_registers_and_removes_thermal_source
    soil_quality_baseline_distribution
    soil_quality_cover_curve
    soil_quality_world_lookup_and_wrap
    soil_quality_growth_preserves_lifespan
    soil_quality_regrowth_rate
    soil_quality_generated_cover
    vegetation_flags_quality_cap_floor_and_dead_core
    vegetation_flags_mangrove_water_habitat_and_roots
    vegetation_flags_burned_area_places_sparse_ash_and_bumps
    vegetation_flags_change_tree_candidate_counts
    vegetation_flags_natural_seed_mangrove
    liquid_revision_no_retired_features
    coral_aquatic_site_rules
    coral_mesh_recipe
    coral_generation_accepts_shallow_sea_and_rejects_controls
    coral_natural_seed_probe
    landform_oasis_pocket_water_bank_and_ledger
    landform_swamp_and_marsh_have_open_water
    landform_wetland_edges_keep_soil
    landform_wetland_break_adopts_local_water
    landform_wetland_ice_adopts_a_local_cell
    landform_wetland_mosaic_and_adjacent_regions
    landform_lod_natural_seed_halo
    landform_wetland_pools_yield_to_the_river
    landform_wetland_version_gate_keeps_legacy_water
    landform_salt_crust_rejects_ordinary_trees
    landform_surface_profiles_and_materials
    landform_wide_relief_profiles
    landform_wide_relief_sites_do_not_overlap
    landform_version_gate_keeps_legacy_surface
    landform_generated_ramp_shares_cell_with_water
    landform_wet_ground_generates_ramps_with_water
    landform_natural_seed_probe
    landform_ravine_natural_seed_probe
    landform_dry_lowlands_clear_coral
    landform_lowland_rivers_keep_depression_label
    landform_depression_salt_pan_replays_as_bare_crust
    landform_depression_shoulders_mix_soil_and_rock
    landform_cliff_natural_seed_probe
    landform_wetland_pools_stay_shallow_on_relief
    landform_dune_lake_is_an_oasis_bank
    landform_global_water_lookup_matches_halo
    landform_oasis_bank_supports_palms
    landform_badlands_clusters_raise_and_join
    landform_salt_clusters_share_one_pan_level
    landform_badlands_cluster_meets_its_shore_smoothly
    landform_salt_clusters_form_a_flat_dent
    landform_delta_spreads_distributaries
    landform_global_exclusion_removes_later_footprints
    landform_global_exclusion_generated_worlds
    chunk_lookup_boundaries
    chunk_missing
    chunk_unregister_lifetime
    chunk_top_bound
    ray_first_hit
    ray_distance_limit
    ray_liquid_hit
    ray_chunk_seam
    ray_negative_direction
    ray_shape_volume
    ray_shape_placement
    ray_shape_junction_facets
    probe_stays_on_thin_floor_during_collider_changes
    probe_ramp_runs
    probe_corner_approaches
    probe_obstacles_and_gap
    probe_and_ray_chunk_seams
    camera_direction
    mesh_empty
    mesh_isolated_block
    mesh_greedy_prism
    mesh_chunk_seam
    mesh_material_light
    mesh_merges_across_light
    mesh_winding
    mesh_shape_surfaces
    mesh_partial_rim_depth
    mesh_shape_chunk_interfaces
    mesh_skips_hidden_chunks
    mesh_local_positions_overlap
    mesh_river_step_edges
    mesh_water_side_joins_partial_blocks_across_chunk_edge
    mesh_waterfall_covers_partial_cliff_face
    mesh_excavated_river_drop_joins_across_slabs
    mesh_graded_river_joins_across_chunk_edge
    mesh_liquid_shared_motion_and_pool_edges
    mesh_liquid_ramps_follow_transfers_and_preserve_volume
    mesh_water_top_clips_to_rotated_ramp
    light_volume_encoding shaped_light_shared_face_and_volume
    light_volume_neighbor_borders
    light_volume_missing_neighbor
    light_volume_shared_face
    light_volume_signals
    editor_place_remove
    editor_raises_column_top
    editor_bulk_statuses
    editor_shape_changes
    editor_relights_column
    ray_reports_face
    editor_relight_keeps_indirect
    sunlight_open_column
    sunlight_opaque_roof
    sunlight_partial_opacity
    sunlight_water
    sunlight_slab_seam
    sunlight_late_slab
    sunlight_horizontal
    sunlight_dirty_column
    sunlight_stale_result
)
list(APPEND world_cases
    edit_natural_ground_shape_is_baseline    edit_dig_pit_lowers_ground
    edit_structure_overhang
    edit_structure_crosses_region
    edit_unloaded_slab_keeps_structure
    edit_detected_from_save edit_ground_shape_rebuild edit_generated_castle_damage edit_generated_castle_revision
    structure_revision_rebases_saved_and_ready_chunks
)
foreach(case physics_box_drop_restart physics_contact_records_and_layers
             physics_releases_collider_slots falling_one_block_settles
             falling_block_damages_only_soft_targets falling_checkpoint_resumes_and_retires
             falling_mesh_wood_hits_actor_once_without_voxel_damage
             falling_waits_for_unloaded_impact_slab
             falling_trunk_accepts_one_body_per_source
             falling_trunk_spends_fracture_on_first_impact
             falling_gentle_contact_preserves_the_terrain_strike
             falling_supported_trunk_retires_while_sliding
             falling_wide_trunk_tips_off_a_horizontal_cut
             falling_trunk_does_not_settle_when_it_tips_on_a_stump
             falling_mesh_tree_remains_visible_after_coming_to_rest
             falling_settlement_is_budgeted_and_resumes_after_reload
             falling_impact_breaks_a_bounded_number_of_cells)
    add_test(NAME game.physics.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.physics.${case} PROPERTIES
        LABELS "unit;gameplay;physics" TIMEOUT 30)
endforeach()
list(APPEND world_cases
    full_cell_overlay_projects_store_seams_and_persists
    full_cell_overlay_sky_columns_darken_below_and_clear
    full_cell_overlay_sunlight_relights_when_removed
    full_cell_overlay_fluid_profile_closes_at_world_seams
    full_cell_placement_rejects_unaccounted_liquid
)
foreach(case IN LISTS world_cases)
    add_test(NAME game.world.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.world.${case} PROPERTIES
        LABELS "unit;gameplay;world" TIMEOUT 15)
endforeach()
# Preview projection shared by drawing, hover and click
# (docs/handoff/world-preview.md, step 1).
foreach(case preview_transform_fit_roundtrip
             preview_transform_high_dpi_matches_logical
             preview_transform_canonical_axes
             preview_transform_regional_center_stays_unwrapped
             preview_navigation_click_advances_one_view_per_gesture
             preview_navigation_drag_pans_only_regional
             preview_navigation_regional_wheel_zooms_about_the_pointer
             preview_navigation_scales_the_drag_threshold
             preview_navigation_right_click_and_back_restore
             preview_navigation_pin_and_hover_wrap_at_the_seam
             preview_navigation_sphere_regional_scrolls_forever
             preview_navigation_resize_reset_and_interaction_gate
             preview_planet_every_numbered_cell_is_visible
             preview_planet_texture_joins_and_open_centre
             preview_planet_trackball_crosses_either_pole
             preview_planet_preference_defaults_and_round_trips
             preview_planet_and_flat_map_pin_matching_seam_tiles
             preview_planet_artwork_repeats_at_both_texture_joins
             preview_planet_aspect_preserves_passage_scale
             preview_planet_zoom_picking_and_orbit_clearance
             preview_planet_relief_keeps_water_and_ice_level
             preview_sphere_mesh_octants_join_without_folds
             preview_sphere_every_region_is_pickable
             preview_sphere_poles_have_no_pickable_hole
             preview_sphere_landing_matches_flat_map_region
             preview_sphere_orbit_bodies_stay_clear
             preview_stage_publishes_coherent_milestones
             preview_stage_screen_bounded_summary_keeps_world_coordinates
             preview_stage_barrier_pauses_and_resumes
             preview_stage_cancels_during_hydrology
             preview_stage_generation_matches_without_sink
             preview_stage_task_delivers_on_the_update_thread
             preview_stage_task_rejects_stale_run
             preview_stage_task_context_replacement
             preview_stage_task_cancel_before_delivery
             preview_feature_snapshot
             preview_atlas_unavailable_shores_keep_the_continuous_stage
             preview_illustrated_atlas_uses_relief_and_omits_sea_ice
             preview_atlas_uses_the_shared_shallow_to_deep_water_gradient
             preview_illustrated_billboards_clip_continuously_at_tile_edges
             preview_atlas_derives_snow_from_temperature_alone
             preview_sphere_atlas_uses_sampled_snow
             preview_atlas_only_depressions_use_basin_paint
             preview_sphere_planet_thins_symbols_across_folds
             preview_regional_sphere_filters_snow_and_fold_lighting
             preview_atlas_marks_depressions_as_brown_lowland
             preview_atlas_ice_sheet_stays_white_and_interpolates
             preview_regional_uses_broad_shading_without_region_grid_ink
             preview_regional_glacier_uses_blue_ice
             preview_regional_palette_uses_terrain_and_climate_over_column_swatches
             preview_overhead_contours_join_tiles_and_wrapped_views
             preview_overhead_refines_a_narrow_channel_between_probes
             preview_overhead_uses_generated_columns_across_a_region_seam
             preview_sphere_atlas_mips_clamp_and_fold_symmetry
             preview_surface_sphere_columns_clamp_at_the_atlas_edge
             preview_sphere_stage_atlas_keeps_temperature_snow
             preview_river_clips_sample_distinct_wrapped_prefixes
             preview_river_clip_sphere_keeps_crops_inside_the_atlas
             preview_river_clip_sphere_publishes_at_the_hydrology_barrier
             preview_river_clip_uses_distance_keeps_the_dry_base_and_curves
             preview_river_clip_playback_waits_for_a_complete_clip_and_the_overview
             preview_river_clip_worker_discards_cancelled_and_incomplete_results
             preview_river_clip_atlas_requires_current_source_and_size
             preview_river_clip_capture_preserves_generated_world
             preview_raster_matches_tiled_assembly
             preview_raster_refines_feature_areas
             preview_raster_keeps_dry_depressions_dry
             preview_parallel_shoreline_matches_serial_pixels
             preview_raster_keeps_published_water_when_exact_mask_is_missing
             preview_raster_outlines_water_land_boundary
             preview_atlas_detail_policy_switches_at_512
             preview_atlas_refines_coastal_regions_across_the_frame
             preview_atlas_smooths_pocket_material_boundaries_without_lattice
             preview_atlas_keeps_planetary_volcano_icons_visible
             preview_raster_generated_shores_match_exact_columns
             preview_rivers_project_and_fade_with_scale
             preview_symbols_anchor_to_terrain_and_avoid_water
             preview_landmark_symbols_carry_species_shape_and_rotation
             preview_landmark_footprints_show_wood_not_leaves_and_seam_copies
             preview_wetlands_and_ice_draw_readable_marks
             preview_regional_tiles_cover_the_view_across_both_seams
             preview_regional_sphere_unfolds_infinite_blocks
             preview_build_sphere_reflected_tile_uses_the_canonical_window
             preview_regional_zoom_narrows_coverage_without_rebuilding_tiles
             preview_regional_partial_tiles_cover_repeated_world_seams
             preview_regional_workers_claim_distinct_visible_tiles
             preview_regional_backdrop_gutters_match_at_wrapped_seam
             preview_regional_cache_reuses_by_source_scale_and_bounds_bytes
             preview_regional_publishes_progressive_detail_levels
             preview_regional_visible_precedes_prefetch_and_reversal_reorders
             preview_regional_detail_spirals_clockwise_from_view_center
             preview_regional_center_prioritizes_visible_detail_across_the_wrap
             preview_regional_uses_flat_deep_ocean_and_samples_shallow_water
             preview_regional_samples_interpolate_a_continuous_coast
             preview_regional_narrow_rivers_stay_readable
             preview_regional_overhead_marks_center_on_terrain
             preview_regional_dense_samples_round_lakes_without_beach_flecks
             preview_regional_blurs_biome_boundaries
             preview_site_footprint_fits_panel_and_shrinks_on_small_windows
             preview_site_plan_refines_from_coarse_to_display_resolution
             preview_site_streamer_publishes_progressive_levels
             preview_site_pin_mapping_is_independent_of_pending_refinement
             preview_site_draws_individual_tree_billboards
             preview_site_edges_and_wrapped_corners_stay_reachable
             preview_river_stitch_indexes_open_endpoints
             preview_river_stitch_preserves_forks_mouths_and_seams
             preview_symbol_index_queries_only_the_visible_window
             preview_raster_honours_worker_cancellation
             preview_spatial_symbols_match_the_full_symbol_pass
             preview_atlas_publishes_latest_and_reuses_symbols
             preview_atlas_rebuilds_on_presentation_revision
             preview_atlas_coalesces_rapid_size_changes
             preview_atlas_failed_target_stays_terminal
             preview_atlas_cancels_slow_worker_and_drops_late_frames
             dimension_settings_lattice_and_square_defaults
             dimension_single_size_slider_stays_square_on_lattice
             dimension_seed_field_parses_reproducible_values
             dimension_generation_keeps_both_axes_independent
             dimension_world_map_round_trips_rectangular)
    add_test(NAME game.world.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.world.${case} PROPERTIES
        LABELS "unit;gameplay;world;preview" TIMEOUT 10)
endforeach()
set_tests_properties(game.world.preview_river_clip_capture_preserves_generated_world
    game.world.preview_river_clip_sphere_publishes_at_the_hydrology_barrier
    PROPERTIES TIMEOUT 90)
# The rectangular generation case runs a real small world through hydrology.
set_tests_properties(
    game.world.dimension_generation_keeps_both_axes_independent
    PROPERTIES TIMEOUT 30)
# Generates a real 8x8 world with hydrology and probes exact shoreline
# columns, so it needs more than the synthetic preview cases.
set_tests_properties(
    game.world.preview_raster_generated_shores_match_exact_columns
    PROPERTIES TIMEOUT 30)
# These probes generate natural worlds and refine their water footprints.
set_tests_properties(game.world.coral_natural_seed_probe
    game.world.landform_natural_seed_probe
    game.world.glacier_natural_seed_sites
    game.world.vegetation_flags_natural_seed_mangrove
    game.world.landform_salt_clusters_form_a_flat_dent PROPERTIES TIMEOUT 60)
# Both walk generated LOD halos and cliff candidates; they exceed the generic
# 15 s world budget on slower machines.
set_tests_properties(game.world.landform_lod_natural_seed_halo
    PROPERTIES TIMEOUT 90)
set_tests_properties(game.world.landform_cliff_natural_seed_probe
    PROPERTIES TIMEOUT 60)
add_test(NAME game.world.sunlight_generated_ocean
    COMMAND world_logic_tests sunlight_generated_ocean)
set_tests_properties(game.world.sunlight_generated_ocean PROPERTIES
    LABELS "integration;gameplay;world;threading" TIMEOUT 15)
set(boundary_cases
    sunlight_cross_pos_x sunlight_cross_neg_x
    sunlight_cross_pos_y sunlight_cross_neg_y
    sunlight_cross_pos_z sunlight_cross_neg_z
    sunlight_cross_three_axis_corner
    sunlight_cross_barrier_edit sunlight_cross_partial_opacity
    sunlight_cross_water sunlight_receding_water sunlight_cross_competing_sources
    sunlight_cross_late_neighbor sunlight_cross_load_order_workers
    sunlight_cross_source_unload sunlight_cross_stale_neighbor_result
    sunlight_missing_upper_slab sunlight_unknown_upper_slab
    sunlight_cliff_roof_removal_restores_sky
    sunlight_ready_above_bound
    sunlight_raised_bound sunlight_teardown_pending chunk_negative_coordinates
)
foreach(case IN LISTS boundary_cases)
    add_test(NAME game.world.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.world.${case} PROPERTIES
        LABELS "integration;gameplay;world;threading" TIMEOUT 15)
endforeach()
set(block_light_cases
    block_light_round_falloff block_light_wall_shadow
    block_light_soft_shadow_and_translucency block_light_chunk_seam
    block_light_late_neighbor block_light_removal_clears block_light_color
    block_light_spotlight block_light_far_registry
    block_light_far_registry_removed_with_block block_light_entity_source
    block_light_entity_crosses_wrapped_z_on_add_move_remove
    block_light_wraps_x far_light_selection
    block_light_additive block_light_spot_into_wall
    block_light_sealed_registry block_light_spot_sealed_by_front
    block_light_open_faces_neighbor_arrives light_registry_buckets
    block_light_shape_rotation_across_chunk_edge
    block_light_full_cell_item_blocks_and_relights
    shadow_face_mapping shadow_tile_layout shadow_reachable_faces
    shadow_guard_band
    lod_light_map_splat lod_light_map_wraps block_light_far_spreads_directly
)
foreach(case IN LISTS block_light_cases)
    add_test(NAME game.world.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.world.${case} PROPERTIES
        LABELS "integration;gameplay;world;threading;lighting" TIMEOUT 15)
endforeach()
foreach(case block_default_opacity block_explicit_opacity
             light_emission_defaults light_emission_rejects_invalid
             light_emission_curve light_chroma_encoding
             thermal_emission_defaults thermal_emission_rejects_invalid
             thermal_block_parsing thermal_item_parsing)
    add_test(NAME game.items.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.items.${case} PROPERTIES
        LABELS "unit;gameplay;data" TIMEOUT 10)
endforeach()
# Shared mine/chop/cook executor (docs/handoff/items.md, step 17).
foreach(case action_break_work_scales_with_power_and_hardness
             action_break_progress_rejects_wrong_tool_and_commits_once
             action_cook_consumes_inputs_and_produces_food_once
             action_cook_batching_and_handover_match
             action_save_resume_and_batching_match
             action_codec_roundtrip_and_corruption)
    add_test(NAME game.items.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.items.${case} PROPERTIES
        LABELS "unit;gameplay;items;actions" TIMEOUT 30)
endforeach()
set(priority_cases
    priority_progressive_near_first priority_camera_teleport
    priority_vertical_camera_move priority_arrivals_preserve_light
    priority_continuous_arrivals priority_background_progress
    priority_generation_bounded_teleport priority_sky_dependency_height
    priority_generation_replacement priority_worker_pool_urgent
    priority_dependency_camera_move
    priority_mesh_bounded_focus priority_lighting_submission_cap
    priority_queue_stable_age
)
foreach(case IN LISTS priority_cases)
    add_test(NAME game.world.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.world.${case} PROPERTIES
        LABELS "integration;gameplay;world;threading;priority" TIMEOUT 15)
endforeach()
# Save/load coverage. Scratch worlds live under the build tree.
target_compile_definitions(world_logic_tests PRIVATE
    TEST_SCRATCH_DIR="${CMAKE_CURRENT_BINARY_DIR}/scratch"
    ITEM_MANIFEST_PATH="${PROJECT_SOURCE_DIR}/assets/definitions.json"
    ASSET_ROOT="${PROJECT_SOURCE_DIR}")
foreach(case binary_stream_roundtrip binary_stream_truncation
             compression_roundtrip section_container_roundtrip
             section_container_rejects_bad_input)
    add_test(NAME engine.serialization.${case}
        COMMAND world_logic_tests ${case})
    set_tests_properties(engine.serialization.${case} PROPERTIES
        LABELS "unit;engine;save" TIMEOUT 10)
endforeach()
foreach(case chunk_codec_uniform chunk_codec_shapes chunk_codec_pieces chunk_codec_mixed_strips_light
             chunk_codec_wide_palette chunk_codec_rejects_corrupt
             region_file_roundtrip world_seed_derivation world_map_roundtrip
             save_generator_version_gate save_catalog_slots
             save_catalog_liquid_format_boundary
             start_tile_metadata_roundtrip start_tile_seams_share_the_camera_column
             start_tile_save_catalog_keeps_the_pin
             start_tile_generated_entry_samples_the_pin
             region_index_covers_world_height
             terrain_edits_roundtrip terrain_edits_rejects_corrupt
             structure_save_roundtrip structure_override_codec_versions
             light_sources_roundtrip light_sources_rejects_corrupt
             light_sources_versions
             thermal_sources_roundtrip thermal_sources_rejects_corrupt)
    add_test(NAME game.save.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.save.${case} PROPERTIES
        LABELS "unit;gameplay;save" TIMEOUT 10)
endforeach()
# The generated pin case builds a real hydrological world with landmarks.
set_tests_properties(game.save.start_tile_generated_entry_samples_the_pin
    PROPERTIES TIMEOUT 60)
foreach(case region_save_and_reload region_edit_persists region_shapes_persist
             region_reload_while_writing region_corrupt_file_regenerates
             region_unload_while_opening region_gradual_unload
             region_reload_while_unloading region_load_defers_while_unloading
             region_pieces_persist_across_wrapped_seam_and_rebase)
    add_test(NAME game.save.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.save.${case} PROPERTIES
        LABELS "integration;gameplay;save;threading" TIMEOUT 30)
endforeach()

if(ANYMALSIMA_TEST_SANITIZERS)
    get_property(logic_tests DIRECTORY PROPERTY TESTS)
    set_tests_properties(${logic_tests} PROPERTIES
        ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1")
endif()

target_compile_definitions(world_logic_tests PRIVATE
    SOIL_CONTENT_DIR="${PROJECT_SOURCE_DIR}/assets/data")
foreach(case soil_data_validation soil_loading_references_capacity
             soil_placement_priority soil_selection_order_topsoil
             soil_horizons_exposure soil_generation_seams_geology
             soil_runtime_content soil_streaming_profile)
    add_test(NAME game.world.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.world.${case} PROPERTIES
        LABELS "unit;gameplay;world;data" TIMEOUT 15)
    if(ANYMALSIMA_TEST_SANITIZERS)
        set_tests_properties(game.world.${case} PROPERTIES
            ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1")
    endif()
endforeach()

# Ground cover and flora data (docs/handoff/flora.md).
foreach(case flora_value_ranges ground_cover_parsing foliage_material_parsing
             flora_species_parsing flora_references_validated
             ground_cover_selection_rules flora_runtime_content)
    add_test(NAME game.items.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.items.${case} PROPERTIES
        LABELS "unit;gameplay;data;flora" TIMEOUT 10)
endforeach()
# Distant structure voxels (docs/handoff/structures.md).
foreach(case structure_voxels_plan_levels structure_voxels_plan_hysteresis
             structure_voxels_plan_wraps structure_voxels_plan_chunk_handover
             structure_voxels_plan_far_light_casters
             structure_voxels_slab_merge structure_stamp_only_fills_air
             structure_footprint_tops structure_footprint_incremental
             sky_occlusion_matches_sunlight sky_occlusion_by_height
             sky_occlusion_wraps sky_diffuse_map_geometry)
    add_test(NAME game.world.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.world.${case} PROPERTIES
        LABELS "unit;gameplay;world;structures" TIMEOUT 30)
endforeach()
add_test(NAME game.world.structure_chunk_stamping
    COMMAND world_logic_tests structure_chunk_stamping)
set_tests_properties(game.world.structure_chunk_stamping PROPERTIES
    LABELS "integration;gameplay;world;structures" TIMEOUT 10)
# Sky heightmap (docs/handoff/sky-light.md).
foreach(case diffuse_scenes diffuse_opening diffuse_geometry
             diffuse_partial_geometry diffuse_volume_publication
             diffuse_partial_volumes)
    add_test(NAME game.world.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.world.${case} PROPERTIES
        LABELS "integration;gameplay;world;lighting" TIMEOUT 60)
endforeach()
foreach(case sky_column_scan_and_direct sky_tile_build_sources
             sky_cliff_roof_blocks_direct_below
             sky_tile_overrides sky_codec_roundtrip sky_shape_transmission_and_overrides tree_wood_tops_match_raster
             sky_heightmap_matches_chunks sky_queries_and_far_shade_without_chunks
             sky_snow_compound_lighting
             sky_sunlight_without_upper_slabs
             sky_spread_without_waiting)
    add_test(NAME game.world.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.world.${case} PROPERTIES
        LABELS "unit;gameplay;world;lighting" TIMEOUT 60)
endforeach()
# Tree data (docs/handoff/trees.md).
foreach(case tree_species_parsing tree_size_classes tree_references_validated
             tree_runtime_content)
    add_test(NAME game.items.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.items.${case} PROPERTIES
        LABELS "unit;gameplay;data;flora;trees" TIMEOUT 10)
endforeach()
foreach(case tree_skeleton_deterministic tree_sizes_follow_species
             tree_growth_only_adds_wood tree_size_classes_in_blocks
             tree_height_cap tree_ground_pruning tree_cuts_and_regrowth
             tree_cut_flat_on_thick_trunks tree_regrowth_coherent
             tree_skeleton_cache tree_region_sets tree_column_wraps_seam
             tree_sphere_canonical_column_has_no_seam_duplicate
             tree_chunks_order_independent tree_chunks_air_and_tops
             tree_saved_chunks_not_edits tree_flora_avoids_trunks
             tree_landmarks tree_large_landmarks_avoid_sphere_seam
             tree_landmark_preview_requires_a_dry_footing
             tree_rotation_exact tree_foliage_meshes
             trees_codec_roundtrip tree_cuts_incremental tree_repeated_branch_cuts
             tree_cut_delta_local tree_cut_angled_branch tree_cut_slanted_slit
             tree_cut_relights_below
             tree_cut_and_regrowth tree_second_redwood_cut_only_detaches_remaining_wood
             tree_top_notch_does_not_fall
             tree_reload_catches_up tree_reload_same_day_cut
             tree_planted_indoors tree_billboards
             tree_wood_lod_slabs tree_wood_lod_occupancy tree_wood_lod_bark_edges
             tree_wood_lod_coarse_cells
             tree_wood_lod_cut_is_local tree_settle_closes_gap tree_settle_in_world
             tree_waiting_chunk_does_not_stall_streaming
             tree_dies_without_ground tree_dies_without_base_wood
             tree_trunk_foliage_on_stem tree_far_crowns_stay_attached
             tree_sets_wanted_by_renderer streaming_progresses_with_huge_queue
             streaming_withdraws_stale_requests tree_regrowth_starts_on_stump
             streaming_new_chunks_sky_lit tree_regrowth_takes_time
             tree_crown_mesh_never_ahead_of_wood tree_immortal_landmark
             tree_elder_undercut_is_excavation tree_landmark_wounds_persist_in_lod
             tree_wood_layers tree_saved_core_supports_cut
             tree_roots_wrap_and_preserve_substrate
             tree_live_roots_respect_edits_and_support)
    add_test(NAME game.world.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.world.${case} PROPERTIES
        LABELS "unit;gameplay;world;flora;trees" TIMEOUT 30)
endforeach()
foreach(case cover_generation_surface_only cover_dry_water_region_columns
             cover_submerged_columns_use_underwater_profile
             cover_cliff_lip cover_cliff_floor cover_wraps_seam cover_mesh_faces
             cover_shape_surfaces cover_sphere_folds
             cover_volume_dilation cover_cleared_by_edits
             cover_lod_matches_detail cover_tint_packing)
    add_test(NAME game.world.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.world.${case} PROPERTIES
        LABELS "unit;gameplay;world;flora" TIMEOUT 15)
endforeach()
foreach(case flora_growth_stages flora_generation_borders
             flora_generation_wraps_seam flora_edits flora_shaped_support
             flora_meshes
             flora_world_clock flora_world_clock_torus_reference_sky
             flora_life_cycle
             flora_catchup_uses_direct_sky flora_simulation_spread_harvest_regrow
             flora_rare_species
             flora_rare_species_persists)
    add_test(NAME game.world.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.world.${case} PROPERTIES
        LABELS "unit;gameplay;world;flora" TIMEOUT 30)
endforeach()
foreach(case flora_codec_roundtrip flora_streaming_persists)
    add_test(NAME game.save.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.save.${case} PROPERTIES
        LABELS "unit;gameplay;save;flora" TIMEOUT 30)
endforeach()
add_test(NAME game.save.cover_codec_versions
    COMMAND world_logic_tests cover_codec_versions)
set_tests_properties(game.save.cover_codec_versions PROPERTIES
    LABELS "unit;gameplay;save;flora" TIMEOUT 10)

foreach(case terrain_caps_repeatability terrain_shared_edges_corners
             terrain_relief_strength terrain_cliff_segments
             terrain_ravine_version_gate_drops_legacy_lift
             ravine_candidates_are_bounded_regions
             terrain_ravine_dent_line_and_grade_exit
             terrain_cliff_landmark_ridge
             terrain_cliff_arrow_attached
             terrain_cliff_overhang_recess
             terrain_cliff_overhang_water_gap
             terrain_cliff_version_gate_keeps_legacy_surface
             terrain_coast_dry_inland terrain_world_bounds
             terrain_surface_continuous_at_region_borders
             terrain_air_chunks_skip_jobs
             terrain_geology_erosion terrain_soil_transition
             terrain_streaming_cache terrain_column_inputs_seams
             terrain_height_profile terrain_coast_organic
             terrain_surface_ceiling terrain_mountain_relief
             terrain_natural_ramps terrain_natural_outer_corner
             terrain_natural_inner_corner terrain_natural_landing_is_not_cut
             terrain_natural_ramp_wraps_x
             terrain_natural_legacy_rule_keeps_blocks
             terrain_natural_ridge_pairs_meet
             terrain_natural_ramp_meets_higher_wall
             terrain_natural_diagonal_corner_ramp
             terrain_natural_shape_queries_are_order_independent
             terrain_natural_shapes_survive_chunk_codec
             terrain_generation_and_lod_apply_natural_shapes
             terrain_marine_rock_contacts_match_chunks_and_lod
             terrain_rock_contacts_blend_general_underground)
    add_test(NAME game.world.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.world.${case} PROPERTIES
        LABELS "unit;gameplay;world;terrain" TIMEOUT 15)
    if(ANYMALSIMA_TEST_SANITIZERS)
        set_tests_properties(game.world.${case} PROPERTIES
            ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1")
    endif()
endforeach()

foreach(case lod_detail_waits_for_streamed_snow lod_surface_matches_chunks lod_geology_order_independent
             lod_polar_snow_surface lod_ice_grave_refines_clipped_polar_root
             lod_stepped_surface_and_bands lod_smooth_skirts_cover_edges
             lod_seasonal_ice_hides_water_and_retains_snow
             lod_feature_ice_margin_curves_and_matches_generation
             lod_legacy_shelf_migrates_without_overwriting_edits
             lod_feature_ice_cap_matches_region_and_wrap
             lod_sphere_feature_ice_matches_chunks
             surface_ice_sphere_features_match_generation
             surface_ice_sphere_cold_columns_without_region_flags
             lod_partial_water_uses_volume_to_head
             lod_stepped_boundary_walls lod_water_and_bounds
             lod_selection_coverage_balance lod_selection_retains_detail_near_the_boundary
             lod_sphere_selection_covers_signed_seam_images
             lod_sphere_selection_is_invariant_across_a_seam_rebase
             lod_detail_coverage_sphere_admits_reflected_column
             lod_build_prioritizes_nearby_sibling_groups
             lod_cover_fallback lod_edits_lower_ground
             lod_loaded_water_mesh lod_detail_survives_refresh
             lod_local_water_keeps_drawable_detail_during_remesh
             lod_detail_hysteresis lod_detail_low_handoff_wraps
             lod_mesh_height_matches_triangles lod_cliff_cap_has_underside
             lod_natural_shape_geometry
             lod_shape_cube_gap_closed
             lod_sphere_upper_alias_samples_reflected_column
             lod_sphere_joins_cover_edges_and_corners
             lod_detail_sphere_joins_use_canonical_columns
             lod_detail_coarse_joins
             lod_camera_keeps_precision_at_far_world_corner)
    add_test(NAME game.world.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.world.${case} PROPERTIES
        LABELS "unit;gameplay;world;lod" TIMEOUT 30)
    if(ANYMALSIMA_TEST_SANITIZERS)
        set_tests_properties(game.world.${case} PROPERTIES
            ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1")
    endif()
endforeach()

add_executable(lod_benchmark EXCLUDE_FROM_ALL benchmarks/lod_benchmark.cpp)
target_link_libraries(lod_benchmark PRIVATE world_logic_cpu)
target_include_directories(lod_benchmark PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support)
target_compile_definitions(lod_benchmark PRIVATE
    ASSET_ROOT="${PROJECT_SOURCE_DIR}")

# Dev tool: cost of the water profile vs the per-face opening path lava
# uses for its crust neighbour checks (world/hydrology/fluid_cell.cpp).
add_executable(fluid_benchmark EXCLUDE_FROM_ALL benchmarks/fluid_benchmark.cpp)
target_link_libraries(fluid_benchmark PRIVATE world_logic_cpu)

# Dev tool: main-thread cost of the plant simulation over real generated
# chunks (world/flora/flora_simulation.cpp). No devices.
add_executable(flora_benchmark EXCLUDE_FROM_ALL benchmarks/flora_benchmark.cpp)
target_link_libraries(flora_benchmark PRIVATE world_logic_cpu)
target_include_directories(flora_benchmark PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support)
target_compile_definitions(flora_benchmark PRIVATE
    SOIL_CONTENT_DIR="${PROJECT_SOURCE_DIR}/assets/data")

# Dev tool: distant-terrain patch build cost against a real saved world
# (src/game/world/lod/terrain_lod.cpp). No devices.
add_executable(lod_save_benchmark EXCLUDE_FROM_ALL benchmarks/lod_save_benchmark.cpp)
target_link_libraries(lod_save_benchmark PRIVATE world_logic_cpu)
target_include_directories(lod_save_benchmark PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support)
target_compile_definitions(lod_save_benchmark PRIVATE
    SOIL_CONTENT_DIR="${PROJECT_SOURCE_DIR}/assets/data")

# Dev tool: shape-table and meshing cost of natural ramps against the legacy
# cube-only surface (docs/handoff/tile-shapes.md, step 7).
add_executable(shape_benchmark EXCLUDE_FROM_ALL benchmarks/shape_benchmark.cpp)
target_link_libraries(shape_benchmark PRIVATE world_logic_cpu)
target_include_directories(shape_benchmark PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support)
target_compile_definitions(shape_benchmark PRIVATE
    ASSET_ROOT="${PROJECT_SOURCE_DIR}")
if(ANYMALSIMA_TEST_SANITIZERS)
    target_compile_options(lod_benchmark PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(lod_benchmark PRIVATE -fsanitize=address,undefined)
endif()

# DEVICE TARGET (GPU + display): explicit opt-in, exercises real Vulkan
# resources and shader programs, without a window or audio device. Never
# registered in CTest, so the default suite stays headless.
add_executable(lod_render_smoke EXCLUDE_FROM_ALL benchmarks/lod_render_smoke.cpp)
target_link_libraries(lod_render_smoke PRIVATE render game)
target_include_directories(lod_render_smoke PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support)
target_compile_definitions(lod_render_smoke PRIVATE
    ASSET_ROOT="${PROJECT_SOURCE_DIR}")

# DEVICE TARGET: generated item icons need bgfx readback and a display. Never
# registered in CTest; see tests/README.md.
add_executable(item_icon_smoke EXCLUDE_FROM_ALL
    benchmarks/item_icon_smoke.cpp)
target_link_libraries(item_icon_smoke PRIVATE render game)
target_include_directories(item_icon_smoke PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/support)

# DEVICE TARGET: world item passes and shadow atlas with Vulkan and a display.
add_executable(item_world_smoke EXCLUDE_FROM_ALL benchmarks/item_world_smoke.cpp)
target_link_libraries(item_world_smoke PRIVATE render game)
target_include_directories(item_world_smoke PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support)

# Dev tool: PPM render of seeded terrain for inspecting coasts and mountains.
add_executable(terrain_heightmap EXCLUDE_FROM_ALL benchmarks/terrain_heightmap.cpp)
target_link_libraries(terrain_heightmap PRIVATE world_logic_cpu)
target_include_directories(terrain_heightmap PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support)

# Dev tool: reproducible generation baseline and representative sites for the
# world-creation preview (docs/handoff/world-preview.md, step 1).
add_executable(preview_baseline EXCLUDE_FROM_ALL benchmarks/preview_baseline.cpp)
target_link_libraries(preview_baseline PRIVATE world_logic_cpu)
target_include_directories(preview_baseline PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support)
add_executable(preview_pan_baseline EXCLUDE_FROM_ALL
    benchmarks/preview_pan_baseline.cpp)
target_link_libraries(preview_pan_baseline PRIVATE world_logic_cpu)
target_include_directories(preview_pan_baseline PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/support)
target_compile_definitions(preview_pan_baseline PRIVATE
    SOIL_CONTENT_DIR="${PROJECT_SOURCE_DIR}/assets/data")

foreach(case wrap_helper_math wrap_noise_periodic wrap_terrain_seam
             wrap_render_frame_at_million_tiles wrap_z_lod_detail_join
             wrap_lod_patch_local_at_million_tiles
             wrap_chunks_tiles_ray_editor wrap_sunlight_crosses_seam
             wrap_lod_selection_across_seam wrap_lod_build_has_no_seam_walls
             wrap_helper_math_rectangular wrap_world_versions_select_topology
             wrap_z_chunks_tiles_ray_editor wrap_z_sunlight_crosses_seam
             wrap_z_lod_partial_root wrap_z_surface_and_climate_continuous
             ice_grave_weight_margin ice_grave_deep_water_column
             ice_grave_feature_and_warm_world
             ice_grave_transition_strips_and_seasons wrap_z_edit_save_reload
             ice_grave_h300_core wrap_z_grounded_probe_crosses_pole
             wrap_z_hydrology_save_roundtrip)
    add_test(NAME game.world.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.world.${case} PROPERTIES
        LABELS "unit;gameplay;world;wrap" TIMEOUT 30)
    if(ANYMALSIMA_TEST_SANITIZERS)
        set_tests_properties(game.world.${case} PROPERTIES
            ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1")
    endif()
endforeach()

# Octahedral sphere projection and topology kernel
# (docs/handoff/sphere-world.md, step 1). CPU-only: no World, renderer,
# asset or worker is involved.
foreach(case sphere_projection_cardinal_points
             sphere_projection_round_trips
             sphere_projection_continuity_across_equator_and_octants
             sphere_projection_south_pole_representatives
             sphere_topology_tile_canonicalization
             sphere_topology_chunk_and_region_canonicalization
             sphere_topology_face_neighbors
             sphere_topology_side_midpoint_holonomy
             sphere_topology_south_sectors_and_corner_circuits
             sphere_topology_local_quadrants_at_side_midpoint
             sphere_topology_continuous_transforms
             sphere_topology_chunk_image_transforms
             sphere_topology_transform_algebra_and_frames
             sphere_topology_nearest_images
             sphere_topology_torus_delegation
             sphere_topology_north_south_routes
             sphere_landmark_owner_images
             sphere_landmark_region_coverage
             sphere_landmark_region_steps
             sphere_landmark_cell_partition
             sphere_landmark_field_noise
             sphere_landmark_torus_delegation
             sphere_landmark_baseline
             sphere_landmark_relief_baseline
             sphere_landmark_relief_selection_matches_shared_rules
             sphere_landmark_relief_surface_is_seam_consistent
             sphere_landmark_crater_surface_is_seam_consistent
             sphere_landmark_relief_ceiling_covers_canonical_neighbours
             sphere_landmark_small_world_crater_fallback
             sphere_landmark_relief_seam_queries_agree
             sphere_landmark_relief_overlap_rejects_seam_pair
             sphere_landmark_relief_avoids_rivers_and_marine_regions
             sphere_landmark_relief_lod_matches_detailed_columns
             sphere_landmark_relief_preview_keeps_canonical_flags
             sphere_landmark_relief_map_round_trip
             sphere_landmark_old_versions_have_no_relief_flags
             sphere_landmark_volcano_surface_is_seam_consistent
             sphere_landmark_volcano_selection_is_canonical
             sphere_landmark_volcano_vent_lava_and_dry_summit
             sphere_landmark_volcano_preview_matches_generated_centre
             sphere_landmark_volcano_lod_matches_detailed_columns
             sphere_landmark_old_versions_have_no_volcano
             sphere_landmark_cliff_baseline
             sphere_landmark_cliff_selection_is_canonical
             sphere_landmark_cliff_surface_is_seam_consistent
             sphere_landmark_cliff_lod_matches_detailed_columns
             sphere_landmark_cliff_map_round_trip
             sphere_landmark_old_versions_have_no_cliffs
             sphere_landmark_ravine_baseline
             sphere_landmark_ravine_selection_is_canonical
             sphere_landmark_ravine_surface_is_seam_consistent
             sphere_landmark_ravine_lod_matches_detailed_columns
             sphere_landmark_ravine_map_round_trip
             sphere_landmark_ravine_clipped_edge_cell
             sphere_landmark_old_versions_have_no_ravines
             sphere_landmark_badlands_selection_is_canonical
             sphere_landmark_badlands_surface_is_seam_consistent
             sphere_landmark_salt_selection_and_shared_level
             sphere_landmark_salt_pan_surface_is_seam_consistent
             sphere_landmark_cluster_lod_matches_detailed_columns
             sphere_landmark_cluster_map_round_trip
             sphere_landmark_old_versions_have_no_clusters
             sphere_landmark_salt_excludes_ordinary_plants
             sphere_landmark_wetland_bodies_and_replay
             sphere_landmark_wetland_yields_to_seam_reach
             sphere_landmark_wetland_aquifer_selection
             sphere_landmark_wetland_breach_survey_crosses_seam
             sphere_world_meta_shape_roundtrip
             sphere_world_meta_rejects_invalid_shape
             sphere_world_meta_rejects_invalid_camera
             sphere_world_requires_current_metadata
             sphere_world_topology_selection
             sphere_world_settings_shape_dimensions
             sphere_world_generation_produces_a_map
             sphere_world_save_catalog_shape_authority
             sphere_generation_produces_a_map
             sphere_generation_produces_dunes_and_dry_lowlands
             sphere_ice_grave_polar_candidates
             sphere_ice_grave_regions_weights_and_climate
             sphere_elevation_matches_the_torus_height_distribution
             sphere_generation_is_deterministic
             sphere_generation_climate_uses_spherical_latitude
             sphere_natural_ramps_reach_chunks_and_lod_across_seams
             sphere_terrain_sampling_is_seam_consistent
             sphere_surface_field_delegates_and_is_continuous
             sphere_daylight_helper_matches_sun_dot
             sphere_river_rechecks_stay_local_on_large_atlas
             sphere_parallel_river_grades_match_serial_generation
             sphere_hydrology_carves_reaches_and_publishes_preview_paths
             sphere_chunk_terrain_carves_generated_rivers
             sphere_preview_river_symbols_stay_in_the_canonical_atlas
             sphere_river_frames_round_trip_through_the_map_codec
             sphere_saved_map_round_trips_with_sphere_hydrology
             sphere_polar_snow_uses_direction_latitude
             sphere_sparse_ground_cover_reaches_cold_and_dry_land
             sphere_preview_snow_matches_generated_pack
             sphere_chunk_lookup_selects_canonical_images
             sphere_chunk_mesh_rotates_neighbour_cells
             sphere_chunk_mesh_culls_shared_side_midpoint_face
             sphere_chunk_raycast_and_edit_cross_side_midpoint
             sphere_chunk_sunlight_crosses_side_midpoint
             sphere_chunk_block_light_crosses_side_midpoint
             sphere_chunk_work_queue_uses_nearest_image_distance
             sphere_topology_region_rings_and_nearest_images
             sphere_render_image_transform_rotates_about_vertical_centre
             sphere_render_patch_images_use_signed_rotation
             sphere_render_chunk_images_keep_required_duplicates
             sphere_render_patch_images_keep_required_side_midpoint_images
             sphere_render_image_frame_maps_rotated_world_to_canonical
             sphere_render_nearest_point_image_reflects_local_offset
             sphere_render_point_images_keep_side_midpoint_pair
             sphere_render_sun_frame_radial_component_is_local_daylight
             sphere_render_sun_frame_at_north_pole_is_global
             sphere_render_foliage_sun_is_stable_across_an_image_turn
             sphere_render_sky_sun_rebase_keeps_the_screen_position
             sphere_render_sky_sun_eases_toward_the_local_target
             sphere_render_far_light_images_keep_side_midpoint_pair
             sphere_render_lod_view_limit_fits_one_atlas_copy
             sphere_physics_crosses_side_midpoints_and_corner
             sphere_physics_north_to_south_route_keeps_support_and_returns
             sphere_physics_off_axis_north_pole_crossing
             sphere_physics_rebase_preserves_canonical_cell_and_turn
             sphere_physics_camera_pose_round_trips_through_canonical_frame
             sphere_item_side_midpoint_keeps_one_record_and_two_images
             sphere_item_picking_and_placement_cross_the_seam
             sphere_item_free_pose_keeps_upper_alias_and_reflects_rotation
             sphere_item_reload_preserves_images_and_cells
             sphere_item_snapped_yaw_round_trips_an_image_turn
             sphere_item_south_corner_is_one_record_across_images
             sphere_loose_drop_keeps_one_body_per_signed_image
             sphere_item_support_resolves_the_rotated_supporter_image
             sphere_weather_is_continuous_across_edges_and_poles
             sphere_weather_wind_is_tangent_in_the_unwrapped_chart
             sphere_weather_daylight_uses_the_surface_direction
             sphere_weather_history_cells_use_joint_canonical_keys
             sphere_thermal_source_reaches_through_a_side_midpoint_image
             sphere_reservoir_local_flow_conserves_volume_across_a_seam
             sphere_snow_deposition_uses_joint_canonical_columns
             sphere_local_time_offsets_follow_longitude
             sphere_timezone_offset_is_continuous_across_seam
             sphere_polar_day_and_night_follow_declination
             sphere_local_climate_afternoon_uses_timezone
             torus_timezone_offsets_follow_major_angle
             torus_timezone_offset_is_continuous_across_seam
             torus_local_sun_matches_local_time
             torus_local_climate_and_weather_use_timezone
             torus_baseline_region_and_chunk_hashes)
    add_test(NAME game.world.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.world.${case} PROPERTIES
        LABELS "unit;gameplay;world;sphere" TIMEOUT 15)
endforeach()
set_tests_properties(game.world.sphere_river_rechecks_stay_local_on_large_atlas
    PROPERTIES TIMEOUT 180)
set_tests_properties(
    game.world.torus_baseline_region_and_chunk_hashes
    game.world.sphere_generation_produces_dunes_and_dry_lowlands
    game.world.landform_lowland_rivers_keep_depression_label
    PROPERTIES TIMEOUT 60)

# The elder as the tree optimization sample: break, cut, crown and voxel
# costs of one massive tree (docs/handoff/trees.md).
add_executable(tree_benchmark EXCLUDE_FROM_ALL benchmarks/tree_benchmark.cpp)
target_link_libraries(tree_benchmark PRIVATE world_logic_cpu)
target_include_directories(tree_benchmark PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support)
target_compile_definitions(tree_benchmark PRIVATE
    SOIL_CONTENT_DIR="${PROJECT_SOURCE_DIR}/assets/data")

# End-to-end item-system benchmark: a dense wrapped room and a synthetic large
# save with model, animation, spatial-index, codec, write and memory numbers
# (docs/handoff/items.md, step 20). Manual tool; no devices.
add_executable(items_benchmark EXCLUDE_FROM_ALL benchmarks/items_benchmark.cpp)
target_link_libraries(items_benchmark PRIVATE world_logic_cpu)
target_include_directories(items_benchmark PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support)
target_compile_definitions(items_benchmark PRIVATE
    ITEM_MANIFEST_PATH="${PROJECT_SOURCE_DIR}/assets/definitions.json"
    ASSET_ROOT="${PROJECT_SOURCE_DIR}"
    TEST_SCRATCH_DIR="${CMAKE_CURRENT_BINARY_DIR}/scratch"
    SOIL_CONTENT_DIR="${PROJECT_SOURCE_DIR}/assets/data")
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(items_benchmark PRIVATE -Wall -Wextra -Wpedantic)
endif()

foreach(case fluid_profile_bottom_slab_capacity_and_openings
             fluid_profile_elevated_lid_seals_the_upper_pocket
             fluid_profile_middle_slab_distinguishes_disconnected_pockets
             fluid_profile_closed_face_and_side_gap
             fluid_profile_ramp_shoreline_is_submerged_up_to_the_head
             fluid_profile_open_cell_is_uniform
             hydrology_basin_survey_admits_in_sections_and_stops_at_walls
             hydrology_incremental_survey_discards_on_plug
             hydrology_two_breaches_progress_and_pond_idles
             hydrology_reservoir_reconciles_saved_and_unloaded_water
             hydrology_valley_spills_to_river_until_plugged
             hydrology_draining_lake_mesh_heights
             hydrology_finite_lake_and_coastal_pool
             hydrology_still_local_pool_wakes_on_excavation
             hydrology_exposed_film_dries_after_supply_stops
             hydrology_local_flow_conserves_and_freezes_unknown_boundary
             hydrology_partial_cell_local_flow_uses_geometry_capacity
             hydrology_partial_cell_closed_face_blocks_local_flow
             hydrology_partial_cell_sealed_upper_pocket_stays_dry
             hydrology_partial_cell_projection_uses_geometry
             hydrology_water_phase_freeze_thaw_balance
             hydrology_water_input_once_and_remainder
             hydrology_water_input_full_destination_and_two_receivers
             hydrology_water_input_reaches_a_river_reach
             hydrology_thin_films_park_until_evaporation
             hydrology_standing_body_never_raises_a_local_column
             hydrology_natural_marsh_bank_does_not_drain
             hydrology_partial_lake_edge_generates_liquid
             hydrology_local_flow_falls_across_slab_and_wrap
             hydrology_local_water_animates_over_excavated_ledge
             hydrology_river_edits_feed_the_cut_before_falling
             hydrology_reload_stale_river_pool_tiles
             hydrology_river_pool_drains_through_removed_floor
             hydrology_local_flow_prefers_nearest_drop
             hydrology_local_flow_settles_saved_suspended_water
             hydrology_cavern_fills_up_from_submerged_tunnel
             hydrology_editor_connects_generated_water
             hydrology_editor_drains_removed_partial_shore
             hydrology_lod_snow_reaches_dry_shore
             hydrology_editor_water_crosses_ready_boundary
             hydrology_local_water_levels_with_river_pool
             hydrology_breach_return_restores_downstream_flow
             hydrology_broken_bank_fills_unloaded_valley
             hydrology_editor_seals_spring_and_restores_river
             hydrology_junction_refills_a_cut_after_spring_closes
             hydrology_junction_refills_plateau_branch
             hydrology_junction_backwater_tapers_into_deep_bed
             hydrology_editor_dam_backs_up_river
             hydrology_editor_staggered_dam_seals_deep_channel
             hydrology_editor_dam_across_diagonal_reach
             hydrology_dam_transit_balances_with_a_tributary
             hydrology_headwater_dam_responds_to_crest_and_floor_edits
             hydrology_bed_fast_seam_edit_stays_dry_on_reload
             hydrology_editor_reopens_saved_cut
             hydrology_time_speed_consumes_the_same_water_steps
             hydrology_water_time_budget_and_coarse_fast_forward
             hydrology_split_lake_drains_channel_at_7200
             hydrology_reopens_detached_lake_on_reload
             hydrology_channel_fast_forward_and_plug
             hydrology_ledgers_require_current_versions
             hydrology_sea_boundary_feeds_pond_and_stays_level
             hydrology_opening_and_head_limit_channel_delivery
             hydrology_competing_outlets_share_one_supply
             hydrology_shallow_notch_drains_only_its_layer
             hydrology_surface_runoff_reaches_the_sill
             hydrology_editor_certifies_dry_downspout
             hydrology_river_fractional_top_matches_detail
             hydrology_dam_pool_spills_at_crest
             hydrology_portal_drains_pocket_and_refills
             hydrology_outlet_keys_to_rock_site
             hydrology_runtime_state_round_trips
             hydrology_reservoir_river_budget
             hydrology_basin_outlets_and_wrap
             hydrology_desert_basins_are_sparse
             hydrology_saved_baseline_matches_new_chunk
             hydrology_generated_river_profile_cache
             hydrology_drainage_branch_reaches_wrapped_sea
             hydrology_wide_river_splits_across_full_delta_width
             hydrology_continental_preview_refines_small_lakes_on_demand
             hydrology_generated_drainage_replays_real_outlets
             hydrology_revised_outlets_share_water_faces_on_both_worlds
             hydrology_certified_delta_outlets_on_both_worlds
             liquid_water_cadence_survives_wake_and_reload
             liquid_water_cadence_limits_openings_across_frame_schedules
             liquid_crater_mouths_share_one_discharge_budget
             hydrology_parallel_lake_preview_matches_lazy_footprints
             hydrology_lod_fallback_refines_visible_water
             hydrology_wrapped_river_profiles_and_meshes
             hydrology_natural_reach_profiles_and_coastal_preview
             hydrology_river_banks_close_dry_faces
             hydrology_river_sediment_matches_local_soil
             hydrology_river_continues_from_lake
             hydrology_coastal_basin_fills_at_sea_level
             hydrology_ocean_crosses_the_coarse_shore_halo
             hydrology_sea_and_high_lake_share_region)
    add_test(NAME game.world.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.world.${case} PROPERTIES
        LABELS "unit;gameplay;world;water" TIMEOUT 30)
    if(ANYMALSIMA_TEST_SANITIZERS)
        set_tests_properties(game.world.${case} PROPERTIES
            ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1")
    endif()
endforeach()
set_tests_properties(game.world.hydrology_generated_drainage_replays_real_outlets
    game.world.hydrology_revised_outlets_share_water_faces_on_both_worlds
    game.world.hydrology_certified_delta_outlets_on_both_worlds
    PROPERTIES TIMEOUT 90)
# A split lake at 7200x runs the full local flow budget before it drains.
set_tests_properties(game.world.hydrology_split_lake_drains_channel_at_7200
    PROPERTIES TIMEOUT 150)

# Pinned dependency baseline (docs/handoff/items.md, step 1). This target
# compiles a typed Luau chunk, loads it into a sandboxed state, and builds an
# ozz skeleton.
add_executable(dependency_baseline_tests
    support/test_main.cpp
    unit/engine/dependency_baseline_tests.cpp
)
target_link_libraries(dependency_baseline_tests PRIVATE
    Luau.VM
    Luau.Compiler
    ozz_animation_offline
)
target_include_directories(dependency_baseline_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/support)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(dependency_baseline_tests PRIVATE
        -Wall -Wextra -Wpedantic)
endif()
add_test(NAME engine.dependencies.luau_ozz_baseline
    COMMAND dependency_baseline_tests luau_ozz_baseline)
set_tests_properties(engine.dependencies.luau_ozz_baseline PROPERTIES
    LABELS "unit;engine;dependencies" TIMEOUT 15)

# ozz runtime kernel (docs/handoff/items.md, step 2). Asset wrappers, pose
# sampling/blending, named-joint attachments, locomotion and root motion all
# run headless against synthetic clips.
add_executable(animation_tests
    support/test_main.cpp
    unit/engine/animation_tests.cpp
)
target_link_libraries(animation_tests PRIVATE engine)
target_include_directories(animation_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/support)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(animation_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
foreach(case skeletal_sampling_known_transforms
             skeletal_blend_normalizes_and_crossfades
             skeletal_named_joints_and_attachments
             skeletal_asset_validation
             locomotion_blend_weights_and_grounded_phase
             root_motion_extraction_and_fixed_step_delta
             root_motion_loopify_and_cycle_delta
             skeletal_sampling_is_worker_independent
             ui_tween_still_independent)
    add_test(NAME engine.animation.${case}
        COMMAND animation_tests ${case})
    set_tests_properties(engine.animation.${case} PROPERTIES
        LABELS "unit;engine;animation" TIMEOUT 15)
endforeach()
set_tests_properties(engine.animation.skeletal_sampling_is_worker_independent
    PROPERTIES LABELS "unit;engine;animation;threading")

# Validated glTF/OBJ import, authored collider helpers, mesh LODs, and glTF
# skin/clip conversion (docs/handoff/items.md, step 6). CPU-only fixtures.
add_executable(model_import_tests
    support/test_main.cpp
    unit/engine/model_import_tests.cpp
)
target_link_libraries(model_import_tests PRIVATE engine)
target_include_directories(model_import_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/support)
target_compile_definitions(model_import_tests PRIVATE
    TEST_SCRATCH_DIR="${CMAKE_CURRENT_BINARY_DIR}/scratch")
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(model_import_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
foreach(case model_import_static_gltf_bounds_and_colliders
             model_import_cylinder_support_disk
             model_import_rejects_invalid_collider_names
             model_import_rejects_mesh_less_and_sheared_colliders
             model_import_lods_are_valid_and_collision_independent
             model_import_skinned_two_bone_and_clip
             model_import_rejects_skeleton_mismatch
             model_import_textures_and_model_cache
             model_import_external_texture_and_cache_invalidation
             model_import_rejects_escaping_texture_and_invalid_accessor
             item_icon_fingerprint_tracks_external_texture
             model_import_rejects_oversized_marker_and_missing_marker_is_retained
             model_import_obj_static_and_axis_conversion
             model_presentation_selects_lod_by_projected_error
             model_presentation_skins_vertices_and_resolves_named_hand)
    add_test(NAME engine.model.${case} COMMAND model_import_tests ${case})
    set_tests_properties(engine.model.${case} PROPERTIES
        LABELS "unit;engine;model;animation" TIMEOUT 30)
endforeach()

# Generated item icons and their persistent cache (docs/handoff/items.md,
# step 7). CPU-only: fingerprinting, deterministic framing, PNG round-trip,
# atomic publication and corrupt/partial entry handling.
add_executable(item_icon_tests
    support/test_main.cpp
    unit/engine/item_icon_tests.cpp
)
target_link_libraries(item_icon_tests PRIVATE engine)
target_include_directories(item_icon_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/support)
target_compile_definitions(item_icon_tests PRIVATE
    TEST_SCRATCH_DIR="${CMAKE_CURRENT_BINARY_DIR}/scratch")
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(item_icon_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
foreach(case item_icon_sha256_known_vectors
             item_icon_camera_fits_visible_bounds
             item_icon_fingerprint_is_stable_and_invalidates
             item_icon_cache_roundtrip_and_reuse
             item_icon_cache_rejects_corrupt_and_partial_entries
             item_icon_explicit_sources_bypass_generation)
    add_test(NAME engine.model.${case} COMMAND item_icon_tests ${case})
    set_tests_properties(engine.model.${case} PROPERTIES
        LABELS "unit;engine;model;icons" TIMEOUT 30)
endforeach()

# Sandboxed built-in item scripts (docs/handoff/items.md, step 3). The loader
# runs one Luau state with per-script environments and budgets; failures
# produce diagnostics and leave saved-key placeholders inert.
foreach(case item_scripts_load_deterministically
             item_scripts_sandbox_forbids_native_access
             item_scripts_rejects_bytecode_and_escaping_paths
             item_scripts_budgets_disable_only_the_script
             item_scripts_bounded_state_conversion
             item_scripts_isolate_script_globals
             item_scripts_api_version_and_duplicates
             item_scripts_saved_key_placeholders
             item_scripts_json_static_and_linked_definitions
             item_scripts_json_rejects_escaping_and_duplicate_content
             item_scripts_shipped_manifest)
    add_test(NAME game.scripting.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.scripting.${case} PROPERTIES
        LABELS "unit;gameplay;scripting" TIMEOUT 30)
endforeach()

# Native item, placeable, capability and recipe catalog, including JSON
# authoring and support-role cleanup (docs/handoff/items.md, steps 4-5).
# Queries only read validated plain data; no Luau or NPC is needed.
foreach(case item_registry_core_content_loads
             item_registry_matches_rock_and_wood_targets
             item_registry_recipes_food_and_station_use
             item_registry_rejects_invalid_definitions
             item_registry_json_matches_lua_definition
             item_registry_json_linked_behavior_only
             item_registry_json_arrays_and_saved_keys
             item_model_light_probes_validate_local_positions
             item_registry_bounds_optional_and_construction_opt_in
             item_registry_manual_collision_support_roles
             item_registry_carry_and_equipment_profiles
             item_registry_preserves_saved_placeholders
             item_registry_resolves_shipped_models
             item_registry_shipped_workbench_requires_construction_and_strength
             item_registry_model_resolution_rejects_invalid_geometry
             item_registry_shipped_manifest_has_item_content)
    add_test(NAME game.items.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.items.${case} PROPERTIES
        LABELS "unit;gameplay;items" TIMEOUT 30)
endforeach()

# Stable item identity, weight-limited inventories, the single cargo slot,
# equipment/claim references and the world-scope items.dat codec
# (docs/handoff/items.md, step 8).
foreach(case item_store_stacks_and_unique_properties
             item_store_weight_capacity_and_cargo_slot
             item_store_equipment_claims_and_holder_loss
             item_store_construction_data_does_not_change_carry
             items_codec_roundtrip_preserves_ids_cargo_and_claims
             items_codec_preserves_unknown_content_keys
             items_codec_rejects_malformed_snapshots
             items_save_catalog_missing_file_is_empty)
    add_test(NAME game.items.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.items.${case} PROPERTIES
        LABELS "unit;gameplay;items;save" TIMEOUT 30)
endforeach()

# Actor weight load, anatomy equipment, cargo carrying and movement/stamina
# penalties (docs/handoff/items.md, step 12).
foreach(case carry_weight_inventory_uses_mass_not_slots
             carry_weak_actor_reports_mass_grip_and_reach
             carry_normal_actor_uses_cargo_and_blocks_tools
             carry_telekinesis_override_ignores_hands
             carry_equipment_respects_anatomy_and_conflicts
             carry_interrupt_and_reload_preserve_one_location)
    add_test(NAME game.items.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.items.${case} PROPERTIES
        LABELS "unit;gameplay;items;carry" TIMEOUT 30)
endforeach()

# Native interaction sessions and declarative local UI
# (docs/handoff/items.md, step 16). Range, line of sight, permission, revision,
# panel replacement and declared action requests are headless CPU logic.
foreach(case interaction_session_opens_validated_panel_and_events
             interaction_session_revalidates_range_revision_and_removal
             interaction_session_rejects_forged_and_script_requests
             interaction_session_native_station_and_storage_panels)
    add_test(NAME game.items.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.items.${case} PROPERTIES
        LABELS "unit;gameplay;items;interaction" TIMEOUT 30)
endforeach()

# Mandatory on-site construction, material delivery, staged work and
# deconstruction salvage (docs/handoff/items.md, step 12).
foreach(case construction_blueprint_reserves_without_direct_creation
             construction_accepts_partial_delivery_and_staged_work
             construction_completed_table_fits_only_a_capable_cargo_actor
             construction_deconstruction_returns_declared_salvage
             construction_partial_site_and_cargo_survive_reload)
    add_test(NAME game.items.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.items.${case} PROPERTIES
        LABELS "unit;gameplay;items;construction" TIMEOUT 30)
endforeach()

# Independently removable composite parts, group identity, seam-safe
# independent indexing, capability requirements and reload (docs/handoff/
# items.md, step 18).
foreach(case composite_definition_parses_group_parts_and_capabilities
             composite_pose_resolution_covers_snapped_and_free_parts
             composite_placement_is_atomic_and_seam_safe
             composite_part_removal_disables_only_its_capabilities
             composite_incomplete_group_and_links_survive_reload)
    add_test(NAME game.items.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.items.${case} PROPERTIES
        LABELS "unit;gameplay;items;placeable;composite" TIMEOUT 30)
endforeach()

# Support loss, drop/break behavior, cascade idempotence, loose-drop
# persistence and local Jolt bodies (docs/handoff/items.md, step 13).
foreach(case support_loss_removing_table_drops_book_once
             support_loss_can_pick_and_remove_each_fallen_book
             support_loss_terrain_wall_ceiling_and_floating
             support_loss_break_retires_item_without_a_drop
             support_loss_chain_and_batch_conserve_every_item
             support_loss_reload_during_fall_conserves_items
             support_loss_local_jolt_body_settles
             support_loss_codec_rejects_malformed_data)
    add_test(NAME game.items.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.items.${case} PROPERTIES
        LABELS "unit;gameplay;items;placeable;save" TIMEOUT 60)
endforeach()

# Placed-object store, wrapped spatial index, construction footprint
# reservations, residency and full-cell snapshots (docs/handoff/items.md,
# step 9).
foreach(case placeable_snapped_free_seam_queries
             placeable_rotated_free_touches_many_chunks
             placeable_construction_site_reserves_without_collision
             placeable_full_cell_snapshot_tracks_revision
             placeable_unload_reload_is_stable
             placeable_codec_rejects_malformed_data
             placeable_save_catalog_roundtrip)
    add_test(NAME game.items.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.items.${case} PROPERTIES
        LABELS "unit;gameplay;items;placeable;save" TIMEOUT 30)
endforeach()

# Placement validation, terrain and collider-face support, direct wall/ceiling
# attachment, the support graph and attachment persistence (docs/handoff/
# items.md, step 10).
foreach(case placement_floor_terrain_air_and_failure_parity
             placement_snapped_quarter_turns_rotate_geometry
             placement_shipped_table_floor_collider_supports_book
             placement_wall_and_ceiling_attachment
             placement_support_across_chunk_region_and_world_seams
             placement_overlap_cycle_and_attachment_persistence
             placement_chunk_terrain_adapter_uses_loaded_cells
             placement_aligns_free_and_snapped_poses_to_surfaces)
    add_test(NAME game.items.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.items.${case} PROPERTIES
        LABELS "unit;gameplay;items;placeable" TIMEOUT 30)
endforeach()

# Unified tile/item picking and static placed-item physics bodies
# (docs/handoff/items.md, step 11).
foreach(case picking_returns_nearest_tile_or_placed_item
             picking_reports_local_surface_and_support_role
             picking_resolves_x_z_and_region_seams
             picking_uses_convex_hull_colliders
             picking_uses_a_rotated_free_pose
             picking_shipped_table_hull_supports_a_floor_hit
             item_collision_blocks_a_character_but_allows_authored_gaps
             item_collision_reuses_bodies_and_follows_record_revisions
             item_collision_uses_each_wrapped_image_exactly_once
             item_collision_restores_without_duplicate_bodies
             item_collision_accepts_a_shipped_hull_collider)
    add_test(NAME game.items.${case} COMMAND world_logic_tests ${case})
    set_tests_properties(game.items.${case} PROPERTIES
        LABELS "unit;gameplay;items;placeable;physics" TIMEOUT 60)
endforeach()

find_package(Python3 3.9 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    # T64 exercises a hydrology retry. S64 includes clustered terrain and cones.
    # T64_flora and S64_fold cover generated plants, roots and signed images.
    # T513_4 crosses the Torus preflight threshold on a rectangular world.
    foreach(case T1 S1 T8 S8 T64 S64 T64_flora S64_fold T513_4)
        add_test(NAME game.world.feature_baseline_${case}
            COMMAND Python3::Interpreter
                "${CMAKE_CURRENT_SOURCE_DIR}/integration/feature_compare.py"
                --quick --controls --case ${case}
                --candidate $<TARGET_FILE:feature_export>
                --output "${CMAKE_CURRENT_BINARY_DIR}/feature-baseline")
        set_tests_properties(game.world.feature_baseline_${case} PROPERTIES
            LABELS "integration;gameplay;world" TIMEOUT 60)
    endforeach()
    add_test(NAME game.world.feature_variation_T8
        COMMAND Python3::Interpreter
            "${CMAKE_CURRENT_SOURCE_DIR}/integration/feature_compare.py"
            --quick --case T8
            --candidate $<TARGET_FILE:feature_export>
            --output "${CMAKE_CURRENT_BINARY_DIR}/feature-variation")
    set_tests_properties(game.world.feature_variation_T8 PROPERTIES
        LABELS "integration;gameplay;world" TIMEOUT 60
        ENVIRONMENT "ANYM_FEATURE_WORKERS=1;ANYM_FEATURE_REVERSE=1;ANYM_FEATURE_COLD_CACHE=1")
    add_test(NAME game.world.feature_variation_S8
        COMMAND Python3::Interpreter
            "${CMAKE_CURRENT_SOURCE_DIR}/integration/feature_compare.py"
            --quick --case S8
            --candidate $<TARGET_FILE:feature_export>
            --output "${CMAKE_CURRENT_BINARY_DIR}/feature-variation")
    set_tests_properties(game.world.feature_variation_S8 PROPERTIES
        LABELS "integration;gameplay;world" TIMEOUT 60
        ENVIRONMENT "ANYM_FEATURE_WORKERS=4;ANYM_FEATURE_REVERSE=1")
    foreach(case T8 S8)
        add_test(NAME game.world.feature_artwork_${case}
            COMMAND Python3::Interpreter
                "${CMAKE_CURRENT_SOURCE_DIR}/integration/feature_compare.py"
                --quick --case ${case}
                --candidate $<TARGET_FILE:feature_export>
                --output "${CMAKE_CURRENT_BINARY_DIR}/feature-artwork")
        set_tests_properties(game.world.feature_artwork_${case} PROPERTIES
            LABELS "integration;gameplay;world" TIMEOUT 60
            ENVIRONMENT "ANYM_FEATURE_ARTWORK=1")
    endforeach()
    add_test(NAME game.world.feature_cancel_restart_T8
        COMMAND Python3::Interpreter
            "${CMAKE_CURRENT_SOURCE_DIR}/integration/feature_compare.py"
            --quick --case T8
            --candidate $<TARGET_FILE:feature_export>
            --output "${CMAKE_CURRENT_BINARY_DIR}/feature-cancel")
    set_tests_properties(game.world.feature_cancel_restart_T8 PROPERTIES
        LABELS "integration;gameplay;world" TIMEOUT 60
        ENVIRONMENT "ANYM_FEATURE_CANCEL_CHECK=1;ANYM_FEATURE_WORKERS=4")
endif()
