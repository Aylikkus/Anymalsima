# Liquid revision performance baseline

The December 1 marsh trace is available as historical evidence. The three
current routes below still need a gameplay capture on the reference machine.
An SDL window could not be created in the test sandbox, and it exposed no
hardware Vulkan device. The terrain checks used the generator-55 map for the
seed below.

## Capture setup

Use seed `5879475522308527843`, 384 × 192 regions, temperature range −40 to
50 °C, and the default start date of day 0 at 08:00. Generate fresh worlds
for each build. Save format 4 requires a new world for older slots. Keep
profiles and edits from the two builds in separate world directories.

Build with `RelWithDebInfo`, `DEV_BUILD=ON` and `TRACY_PROFILING=ON`.
Keep terrain detail, window size, VSync, frame cap and worker count fixed.
Use Low detail, a 960 × 540 window, VSync off, an uncapped frame rate, and the
same Vulkan device for each pass. Record the commit, CPU, GPU, driver and
actual worker count with each capture. Set the clock to Normal (1×) in
the F3 panel's **Time & environment** tab. Leave the panel closed during
timed movement. Use the free camera at normal movement speed (20 m/s,
with no Shift).

The waypoints below are camera pivot positions in world tiles. To start
at an exact point, exit to the menu, set `camera.position`, `camera.yaw`,
`camera.pitch` and `camera.distance` in the fresh slot's `world.json`, and
reload it. Use pitch −0.45 and distance 10 throughout. Yaw 0 looks toward
positive Z, π toward negative Z, and −π/2 toward negative X. Keep Y fixed
along each leg. The F3 panel shows the camera coordinates.

Warm up at the start for 20 seconds. Travel straight between waypoints,
then hold at the end for 20 seconds. Record the gameplay interval from
the first movement frame. For each excavation scene, capture that route
before touching terrain. In a separate fresh slot, use the F3 Build tools
to remove the stated blocks and replace the final opening with a full
slate cube. Time the work in separate windows for opening, delivery and
closure. Start the route again with the same pose and visit the same
waypoints. Record the water and mesh queues when the plug goes in and
the time until they return to the pre-cut range.

## Routes and edits

| Route | Camera waypoints (X, Y, Z) | Edit and observation |
| --- | --- | --- |
| Marsh breach | (9652.5, 414, 159.5) → (9588.5, 414, 159.5), yaw −π/2 | Standing water occupies (9620, 402, 159). Remove (9619, 402, 159). The receiving ground at (9618, 159) is at Y 401. The sampled dry hollow has 43 connected columns below the cut. Observe both sides for 20 seconds, then plug the cut. |
| Large depression | (9438.5, 435, 62.5) → (9438.5, 435, 126.5), yaw 0 | Standing water occupies (9438, 423, 94). Remove (9438, 423, 95). The receiving ground at (9438, 96) is at Y 422, with at least 1,024 face-connected dry columns below Y 423 in the terrain sample. Observe the receiving front for 20 seconds, then plug the cut. |
| Ice Grave crossing | (6080.5, 558, 176.5) → (6080.5, 558, 24544.5), yaw π, across Z=0 | The land-to-frozen approach crosses the regional boundary at Z=128. At Z=64, the sampled bed is at Y 534 and the generated water surface at Y 538. Capture the untouched crossing in both directions. On a fresh copy, break the surface at X 6080, Z 64 and record whether the excavated cell has a mobile water connection. |
| Dry control | (28480.5, 395, 10584.5) → Z=10648.5 for the excavations, or Z=10792.5 for the Ice Grave, yaw 0 | All 209 sampled columns along the longer route are dry. Use the same camera speed, warm-up and hold times as on the paired wet or frozen route. |

Confirm the candidate terrain and the selected voxel in the tile inspector
on a fresh world before recording. Both excavation sites use the current
plain-tile wetland water. They exercise the existing local-water path.

## Reporting

Export the capture with the repository's [Tracy capture workflow](../../.agents/skills/tracy-game-profiling/references/analyzing-captures.md).
Use consecutive `Frame/Game update` start times, excluding any frame that
crosses a window boundary. Record frame count, nearest-rank p50, p95, p99 and
maximum in milliseconds for each route and edit window. For main-thread
costs, report total and peak wall time for calls that start within the
window. Groups include nested zones, so use the parent for the overall total.

| Work | Tracy zones and counters |
| --- | --- |
| Topology and input | `Chunks/Water topology`, `Chunks/Water shore intake scan`, `Chunks/Water channel survey`, `Water/Pending shore checks`, `Water/Tracked edits` |
| Flow and reconciliation | `Gameplay/Water flow`, `Chunks/Water budget`, `Chunks/Water local flow`, `Chunks/Water reconcile`, `Chunks/Water chunk reconciliation`, `Water/Active cells`, `Water/Flow cell visits`, `Water/Clock backlog (s)` |
| Ice and snow | `Gameplay/Ice update`, `Gameplay/Ice projection`, `Ice/Publish cover`, `Ice/Pending projection columns`, `Ice/Phase visits`, `Gameplay/Snow advance and projection` |
| Mesh and light | `Water/Remesh requests per publication`, `Water/Light updates per publication`, `Chunks/Mesh queue`, `Chunks/Ready meshes`, `Gameplay/Lighting update`, `Sunlight/Pending columns`, `Sunlight/Pending chunks`, `Block light/Pending chunks` |
| Workers and uploads | `Worker/Chunk mesh`, `Worker/Chunk generation`, `Worker/Terrain LOD patch`, `Worker/Sunlight column sweep`, `Worker/Sunlight spread`, `Worker/Block light flood`, `Gameplay/Uploads`, `LOD/Upload patches` |

Sum publication samples inside each frame for per-frame remesh requests and
light updates. A remesh request counts a candidate, including neighbors,
and can coalesce with other requests in the mesh queue. Report queue maxima
and outstanding jobs alongside publication counts. Worker wall times sum
across concurrent jobs. Upload timings measure CPU submission.

Step 2 moved shore discovery out of streaming. A slab becoming ready no
longer scans its shoreline, so later captures have no
`Chunks/Water shore intake scan` or `Water/Pending shore checks`; recorded
player edits re-arm a cut when their surface loads. Treat the rows above as
historical for marsh captures from before that change.

For step 5, sum `Ice/Phase visits` and `Water/Flow cell visits` over
each crossing direction, including the untouched core and the dry cut.
Keep snow, chunk mesh and lighting timings separate. The headless seam
regression observes zero phase visits, local flow visits and pending
surveys on its frozen route before excavation, after excavation and
after slab reload.

## Historical marsh measurements

`01122026-v2.tracy`, gameplay at 20–44 seconds from capture start. The
64 complete frames have p50 **262.47 ms**, p95 **931.41 ms**, p99
**1194.28 ms** and a worst frame of **1194.28 ms**. With 64 frames the
nearest-rank p99 is the maximum.

| Zone | Total wall time (ms) | Peak call (ms) |
| --- | ---: | ---: |
| Water flow | 16097.05 | 922.948 |
| Water topology | 0.04 | 0.004 |
| Water channel survey | 372.80 | 81.834 |
| Water budget | 465.51 | 38.718 |
| Water local flow | 7421.35 | 281.819 |
| Water reconcile | 0.04 | 0.003 |
| Ice update | 4.46 | 0.146 |
| Ice projection | 1.78 | 0.850 |
| Lighting update | 66.98 | 3.628 |
| Worker chunk mesh | 9105.29 | 166.204 |
| Worker chunk generation | 3372.66 | 236.100 |
| Worker sunlight column sweep | 24.46 | 3.517 |
| Uploads | 27.76 | 1.711 |

The mesh queue reached 204, ready meshes 40, the generation queue 4,899,
and pending sunlight columns 54. The trace predates direct intake scan
and liquid publication counters. The [water handoff](water.md) records
the investigation that traced the historical marsh slowdown to repeated
intake discovery. This marsh trace has no Ice Grave crossing. The cause
of the current Ice Grave slowdown still needs a capture.

## Liquid revision v2, step 0

The baseline source is commit `74c8ad9` with the Release build, development
tools enabled and Tracy disabled. Current generated worlds use Torus generator
64 and Sphere generator 65. The screenshots in `/tmp/water` have no world seed,
position, camera or simulation metadata. The entries below pin independent
reference fixtures. They do not identify the worlds in those screenshots.

### Fixture matrix

Run the named cases from the repository root using CTest. Seeds refer to
synthetic worlds unless the row says full generation. Where a case chooses a
sample, its deterministic search in the test defines the coordinates.

| Scene | Torus fixture | Sphere fixture | Baseline observation |
| --- | --- | --- | --- |
| Standing-water cut and ordinary chunk boundary | Seed 2024, 12 × 9 regions. In `hydrology_editor_connects_generated_water`, break the lake bed at X 448, Z 576, then advance one game second. `hydrology_editor_water_crosses_ready_boundary` repeats admission after the wrapped source slab becomes ready. | `sphere_landmark_wetland_breach_survey_crosses_seam`, seed 2026, 8 × 8, gate X 0, Z 172. Use the signed neighbor X −1 at the same Z. | Torus admits the cut and distinguishes the finite lake debit from fixed sea input. Sphere certifies the cross-seam route. The two-edit regression still needs an actual `WorldEditor` case on each shape. |
| Cold shore and partial water | `hydrology_partial_lake_edge_generates_liquid` uses the same seed 2024 basin layout and locates a wetted ramp in regions near (3, 4). `lod_polar_snow_surface` and `lod_seasonal_ice_hides_water_and_retains_snow` pin LOD snow and ice checks. | `sphere_preview_snow_matches_generated_pack` and `sphere_polar_snow_uses_direction_latitude` compare detailed and sampled cold surfaces. | The existing pack cases pass. Add an exact dry/wet edge comparison when correcting shoreline snow. |
| Dry depression and control | `landform_depression_salt_pan_replays_as_bare_crust` preserves the exposed pan interior. In the seed 2024 basin layout, region (6, 6) is the dry control in `hydrology_basin_outlets_and_wrap`. | `sphere_landmark_salt_pan_surface_is_seam_consistent` covers the pan and its folded image. | These fixtures pin dry and salt-crust behavior. The soil transition across the depression shoulder needs its own samples. |
| Still river, banks, lake outlet and delta | `hydrology_generated_drainage_replays_real_outlets` generates seed 2296655828246361127, 128 × 128, and follows a lake outlet into the sea. `hydrology_wide_river_splits_across_full_delta_width` uses seed 90, 12 × 12, trunk X 832, Z 960. | `sphere_hydrology_carves_reaches_and_publishes_preview_paths` generates seed 4242, 32 × 32, and samples the canonical spans. `sphere_landmark_wetland_yields_to_seam_reach` exercises the path across the west fold of an 8 × 8 seed 2026 atlas. | The Torus delta fixture has a 128 m trunk and several sea mouths. Sphere publishes wet reaches in the generated world. The wetland seam fixture reaches the wetland clearance but reports zero river-owned wet columns in its overlap. Sphere deltas have no baseline implementation. |
| Active moving water, drop and seams | `hydrology_local_flow_falls_across_slab_and_wrap` starts at (31, 16, 2) in a 32 m period and crosses Y 16 into an X wrap. | The same fixture runs on a 32 m Sphere test atlas and requires a rotated receiver image. | Existing local water drops the full 255 units on the first visit, then makes a positive lateral transfer across the correct seam on the next visit. The sum stays 255. Use this as the pre-rate-limit reference. |
| Lava breach, surface and dry summit | `volcano_finite_lava_sill_cooling_and_water_contact`, `volcano_lava_catches_up_after_clock_jumps` and `volcano_lava_mesh_exposes_top_and_sides`. | `sphere_landmark_volcano_vent_lava_and_dry_summit`, seed 20261212, 5 × 5, crater region (2, 2), plus `sphere_landmark_volcano_lod_matches_detailed_columns`. | The transport cases confirm finite release, cooling and water contact. Both shapes have detailed molten geometry. The Sphere fixture checks generated lava and a dry summit, with a simulated Sphere breach still to exercise in the timed transport step. |

For the gameplay runs, use the capture settings above and add stationary
20-second recordings at the untouched river, spill front, waterfall landing,
lava mouth and paired dry terrain. Record the actual seed, topology, generator,
camera, settings and edit coordinates alongside every capture. The CPU
fixtures use neither a gameplay clock rate nor camera settings. In this
session X11 and Wayland did not expose a usable game window and there was no
hardware Vulkan device. Gameplay frame times, light refreshes, GPU uploads and
visual agreement remain unmeasured here.

### Save boundary for feature removal

Adopt format 6 when the incompatible removals land in step 2. Activate the new
minimum format and the asset and serialized layout changes together. Formats
4 and 5 can contain mangrove tree and block IDs in region blobs, terrain edits,
tree overrides or placed data. The catalogue cannot prove an individual old
slot safe from its metadata. Require a new world for those slots without
reading their payloads. Keep their files intact and their entries visible in
Load World. A format 6 slot must also carry a new, recognized generator version
for its actual shape. Allocate those versions in step 2 alongside the actual
generator changes. Reserve the old feature bit positions 14 and 15.

Reuse `WorldMeta::supportsWorldLoad` and `save_catalog::requireSupported`. The
latter already guards world-map loading, ledger loading and gameplay startup.
Keep this format boundary distinct from invalidating the derived
`river_profiles.dat` cache. The cache is checked against the map, generator and
payload version. Never use a cache rebuild to migrate or discard `water.dat`.
Audit the Torus and Sphere creation paths, generation replay and loaded
region baselines together when reach IDs change. The existing
`save_catalog_liquid_format_boundary` test confirms the preexisting rejection
mechanism. In step 2, extend it with format 4 and 5 sentinel payloads and format
6 round trips on each topology.

### Headless results

The focused Release run passed 34 of 35 cases. The same Sphere wetland seam
assertion failed on the original test binary and in an isolated rerun. Keep the
case enabled and revisit it during channel and outlet grading. The revised
drop fixture passed on the Torus and on a rotated Sphere image.

On an AMD Ryzen 7 3700X, the CPU-only LOD benchmark produced these readings.
The synthetic landscape uses height seed 1234, feature seed 5678, 96 × 96
regions, a 4096 m range and a 1280 × 720 viewport. Each run built 244 patches.
The reported largest mesh size is a CPU estimate of the upload, and both
layouts exceed the Low-preset resident and per-upload budgets. The benchmark
therefore exits with status 1 on both. Record that outcome as the v2 starting
point.

| Topology | CPU build | Mesh data | Largest upload | Water vertices | Water triangles |
| --- | ---: | ---: | ---: | ---: | ---: |
| Torus | 9.05 s | 152.66 MiB | 13.81 MiB | 382,244 | 486,405 |
| Sphere | 9.33 s | 158.02 MiB | 14.77 MiB | 221,238 | 272,454 |

`lod_benchmark --river` built two Torus root patches at every quality with
1,616 water vertices and 1,188 water triangles. Low quality reported 831,024
bytes and 85.88 ms. `fluid_benchmark` timed 50,000 iterations over each of four
partial geometries at 34.44 s for volume profiles and 0.60 s for face openings.
These are single-run CPU baseline timings. Repeat on the same build and machine
when evaluating a performance change.

```bash
cmake --build build --target world_logic_tests fluid_benchmark lod_benchmark --parallel 8
ctest --test-dir build --output-on-failure -j 4 \
    -R 'game.world.(sphere_(landmark_(salt_pan|volcano|wetland)|hydrology|reservoir_local_flow|saved_map|snow|ice|polar_snow|preview_snow)|hydrology_(basin_outlets|editor_connects|partial_lake|local_flow_falls|wide_river_splits|generated_drainage|drainage_branch|still_local_pool|river_banks|sea_boundary|river_fractional|editor_water_crosses)|landform_depression|lod_(polar_snow|seasonal_ice)|volcano_(lava_mesh|finite_lava|lava_catches))|save_catalog_liquid_format_boundary'
./build/tests/lod_benchmark --river
./build/tests/lod_benchmark
./build/tests/lod_benchmark --sphere
./build/tests/fluid_benchmark
```

### Two-edit shoreline regression

`hydrology_editor_drains_removed_partial_shore` uses these generated shore
pairs. Each coordinate is X, Y, Z.

| Topology | World | Wet ramp | Adjacent bank |
| --- | --- | --- | --- |
| Torus | Synthetic seed 2024, 12 × 9, generator 64 | (15, 384, 33) | (15, 384, 32) |
| Sphere | Full generation seed 4242, 32 × 32, generator 65 | (895, 384, 66) | (894, 384, 66) |

The original Torus code left the first excavation wet but failed to deliver
water to the bank after the second break. The first excavation occupies the
same Y as the generated bed, so the standard source predicate excluded it.
The regression now reopens the edited slab from its encoded chunk before the
second break on each topology. Both newly opened banks receive water while
the source retains its sea level. The existing lake, ready-boundary, partial
geometry and slab/fold cases supplement this exact two-edit coastal fixture.
