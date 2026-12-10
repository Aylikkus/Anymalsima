add_subdirectory(physics)

add_library(game
    game.cpp
    states/main_menu_state.cpp
    states/create_or_load_state.cpp
    states/create_world_state.cpp
    states/gameplay_state.cpp
    states/load_world_state.cpp
    states/world_entry.cpp
    world/world.cpp
    world/topology/sphere_octahedral.cpp
    world/topology/surface_topology.cpp
    world/generation/world_generator.cpp
    world/generation/world_generation_task.cpp
    world/preview/preview_stage.cpp
    world/preview/preview_river_clip.cpp
    world/preview/preview_raster.cpp
    world/preview/preview_surface.cpp
    world/preview/preview_trees.cpp
    world/preview/preview_regional.cpp
    world/preview/preview_site.cpp
    world/preview/preview_atlas.cpp
    world/preview/preview_planet.cpp
    world/preview/preview_build.cpp
    world/preview/preview_symbols.cpp
    world/generation/location_generator.cpp
    world/generation/terrain_sampler.cpp
    world/generation/soil_quality.cpp
    world/generation/landforms.cpp
    world/generation/natural_shape.cpp
    world/hydrology/lava_flow.cpp
    world/hydrology/reservoirs.cpp
    world/hydrology/fluid_cell.cpp
    world/hydrology/generated_hydrology.cpp
    world/hydrology/generated_rivers.cpp
    world/generation/surface_sampler.cpp
    world/lod/terrain_lod.cpp
    world/lod/terrain_lod_manager.cpp
    world/lod/structure_lod.cpp
    world/voxels/tile_shape.cpp
    world/voxels/tile_piece.cpp
    world/weather/snow_settlement.cpp
    world/weather/snow_cover.cpp
    world/hydrology/surface_ice.cpp
    world/chunk/chunk.cpp
    world/grounded_probe.cpp
    world/physics/voxel_collision.cpp
    world/physics/falling_payload.cpp
    world/chunk/chunk_mesher.cpp
    world/chunk/chunk_lava.cpp
    world/chunk/chunk_manager.cpp
    world/lighting/sunlight_propagator.cpp
    world/lighting/block_light_propagator.cpp
    world/lighting/light_sources.cpp
    world/climate/thermal_sources.cpp
    world/climate/thermal_source_tracker.cpp
    world/climate/local_temperature.cpp
    world/climate/room_air.cpp
    world/lighting/light_renderer.cpp
    world/lighting/light_shadows.cpp
    world/lighting/lod_light_map.cpp
    world/sky/sky_occlusion_map.cpp
    world/sky/sky_column.cpp
    world/sky/sky_height_map.cpp
    world/lighting/light_volume.cpp
    world/lighting/voxel_light.cpp
    world/lighting/light_volume_manager.cpp
    world/editing/world_editor.cpp
    world/editing/terrain_edits.cpp
    world/editing/terrain_edit_tracker.cpp
    world/chunk/location_manager.cpp
    world/save/chunk_codec.cpp
    world/save/flora_codec.cpp
    world/flora/flora_generator.cpp
    world/flora/flora_mesh_builder.cpp
    world/flora/flora_simulation.cpp
    world/trees/tree_skeleton.cpp
    world/trees/tree_rasterizer.cpp
    world/structures/structure_voxels.cpp
    world/structures/structure_overrides.cpp
    world/trees/tree_wood_lod.cpp
    world/trees/tree_generator.cpp
    world/flora/flora_renderer.cpp
    world/weather/weather_renderer.cpp
    world/trees/tree_foliage_builder.cpp
    world/trees/tree_renderer.cpp
    world/trees/tree_simulation.cpp
    world/save/region_file.cpp
    world/save/region_store.cpp
    world/save/world_map_codec.cpp
    world/save/world_meta.cpp
    world/save/save_catalog.cpp
    world/save/terrain_edits_codec.cpp
    world/save/light_sources_codec.cpp
    world/save/thermal_sources_codec.cpp
    world/save/trees_codec.cpp
    world/save/structures_codec.cpp
    world/save/falling_codec.cpp
    world/save/sky_codec.cpp
    world/save/items_codec.cpp
    world/save/placeables_codec.cpp
    world/save/loose_drops_codec.cpp
    world/save/actions_codec.cpp
    world/placeables/item_presentation.cpp
    world/placeables/world_items.cpp
    world/placeables/placed_item_store.cpp
    world/placeables/full_cell_overlay.cpp
    world/placeables/loose_drops.cpp
    world/placeables/placement.cpp
    world/placeables/item_collider.cpp
    world/placeables/picking.cpp
    world/placeables/placed_item_collision.cpp
    world/placeables/construction.cpp
    world/placeables/composites.cpp
    world/placeables/support_loss.cpp
    world/placeables/loose_drop_physics.cpp
    items/soil.hpp
    items/soil_validation.hpp
    scripting/item_script_loader.cpp
    items/item_registry.cpp
    items/item_store.cpp
    items/carry.cpp
    actions/interaction.cpp
    actions/action_service.cpp
    actions/world_action.cpp
    world/generation/soil_generator.hpp
    world/generation/layers_generator.hpp
)

# These CPU samplers run millions of times while deriving a default world.
# Keep Debug diagnostics elsewhere, but compile this hot, deterministic
# generation path with optimization so loading a saved map does not stall.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(
        world/generation/terrain_sampler.cpp
        world/generation/natural_shape.cpp
        world/hydrology/generated_hydrology.cpp
        world/hydrology/generated_rivers.cpp
        PROPERTIES COMPILE_OPTIONS "$<$<CONFIG:Debug>:-O2>"
    )
endif()

target_include_directories(game
    PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(game PUBLIC EnTT::EnTT)
target_link_libraries(game PUBLIC engine ui physics)
target_link_libraries(game PRIVATE Luau.VM Luau.Compiler)

if(DEV_BUILD)
    target_sources(game PRIVATE states/dev_panel.cpp)
    target_link_libraries(game PUBLIC imgui_dev)
endif()
