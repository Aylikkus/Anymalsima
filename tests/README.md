# Gameplay logic tests

The `world_logic_tests` target runs production generation, meshing, chunk
management, raycasting, sunlight, item registry, and model-resolution code. It
links the headless engine subset needed by item model import and animation, but
does not link the game/UI/renderer libraries, initialize devices, open a
window, or load runtime assets. Normal project configuration still requires
vendored dependencies and Intl/Gettext. Synthetic asset definitions live in
`support/test_assets.hpp`. The separate `animation_tests` and
`model_import_tests` targets cover the ozz runtime and CPU glTF/OBJ pipeline
without a GPU.

From the repository root:

```bash
cmake -S . -B build -DBUILD_TESTING=ON -DCMAKE_BUILD_TYPE=Debug
cmake --build build --target world_logic_tests --parallel 4
ctest --test-dir build -L gameplay --output-on-failure --no-tests=error
```

The suite registers each case as its own CTest process; `ctest -N` lists the
current count. Checks remain active in Release.
Failures exit nonzero and report failed conditions or expected/actual values,
including voxel coordinates for lighting. See [RESULTS.md](RESULTS.md) for the
latest verification and the original failures that motivated these regressions.

Run lighting, one case, or the last failed cases:

```bash
ctest --test-dir build -R sunlight --output-on-failure --no-tests=error
ctest --test-dir build -R '^game.world.sunlight_cross_three_axis_corner$' -V
ctest --test-dir build --rerun-failed --output-on-failure
```

Run an individual case in a debugger:

```bash
gdb --args build/tests/world_logic_tests sunlight_cross_barrier_edit
```

Build Release separately:

```bash
cmake -S . -B build/tests-release -DBUILD_TESTING=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build/tests-release --target world_logic_tests --parallel 4
ctest --test-dir build/tests-release -L gameplay --output-on-failure --no-tests=error
```

Build with both address and undefined-behavior sanitizers (GCC or Clang, with
both runtimes installed):

```bash
cmake -S . -B build/tests-sanitized -DBUILD_TESTING=ON \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo -DANYMALSIMA_TEST_SANITIZERS=ON
cmake --build build/tests-sanitized --target world_logic_tests --parallel 4
ctest --test-dir build/tests-sanitized -L gameplay --output-on-failure --no-tests=error
```

The sanitizer option instruments the executable and production algorithms
compiled into it. Vendor libraries are not instrumented. UBSan errors terminate
the test instead of merely printing a recoverable warning. LeakSanitizer needs an
execution environment that permits process inspection; it cannot run under the
restricted sandbox used by some coding tools. Set `BUILD_TESTING=OFF` to omit
project tests.

## Coverage

- Tile classification, terrain/rock-layer transitions, sea-level water filling,
  generation seams, reused chunks, repeatability, and layer depth/error rules.
- Chunk lookup boundaries, negative/missing coordinates, shared ownership after
  unregister, and monotonic top-height bounds.
- Nearest ray hits, range limits, water, negative directions, chunk crossings,
  and normalized camera directions.
- Empty/isolated meshes, greedy merging and area, neighbor face culling, world
  positions, material/light tint, and triangle winding.
- Direct sunlight, opaque roofs including stale initial light, partial opacity,
  water, slab seams, late chunks, raised bounds, and generated shallow oceans.
- Exact indirect attenuation across both directions of all three chunk axes,
  bends crossing three axes, opaque barriers, partial opacity, water, competing
  sources, maximum range, and passage closure/reopening.
- Neighbor arrival, unknown upper slabs, source unload/reload, replacement at the
  same coordinates, stale results, worker/load order, and pending-work teardown.
- Default and explicit block opacity deserialization.
- Cavern planning on Torus and Sphere: dedicated density seeding, seam-aware
  candidate bounds and IDs, single-owner cross-region connections, empty-region
  owner queries, slab skipping, and order/worker-count independence.
- Cavern shaping on Torus and Sphere: disjoint/stacked air intervals, roof and
  window bounds, walkable entrance descents to the lowest band, junction and
  dead-end checks, wet-bed/bank and blocked-site buffers, chunk/region/topology
  seams, and order/worker-independent chunk fields.
- Distant cave LOD: convex planner-derived patch meshes keep inward winding,
  bounds and materials on both topologies; patch selection covers the surface
  far field past 6 km at High range.

## Lighting contract and fixtures

Direct sunlight starts at 15 and crosses air vertically without distance loss.
A cell receives incoming light before its opacity reduces transmission through
it. Indirect sunlight spreads through all six face neighbors, transmitting
`max(0, incoming - max(1, current_cell_opacity))`. An opaque cell receives light
on its surface but transmits none. The strongest contribution wins. Water
opacity is one level for every occupied cell. Combined block/liquid opacity is
their maximum.

Direct sources are separate from final sunlight. Indirect jobs solve a target
chunk and a 14-tile halo from fresh direct sources, and publish only that target.
This permits removal of obsolete light without neighboring jobs overwriting one
another. Unknown chunks are closed boundaries, not sky sources. Missing required
registered slabs are requested and consumed through normal chunk generation.

Synthetic lighting fixtures map local Y=0 to sea level, keeping their explicitly
carved air and roofs above the generated ocean bound. `WorldFixture` retains
absolute coordinates for generation and ocean integration tests. Darkness tests
can preload 15 deliberately to check replacement of stale values.

Workers use owned snapshots. Main-thread publication validates revisions and
invalidates neighbors on geometry/source changes, arrival, and removal. The
scheduler permits 1–8 lighting jobs in flight based on worker count, with a
2 ms dispatch/snapshot budget checked between jobs. Fixture pumping uses `isIdle()`
with a five-second deadline and three-second pool waits rather than arbitrary
update counts or sleeps. CTest also applies per-process timeouts.

These tests do not establish full planetary-generation correctness, race-detector
coverage, every data catalog/seed, or GPU appearance. Add a `TEST(case_name)`
function under `unit/` or `integration/` and register its name in CMake.

## Device targets (GPU and display)

For fixed-camera snow replay and projection timings, run the
`weather_clock_save` and `weather_clock` scenarios in `lod_render_smoke`.
They exercise normal gameplay rendering and update work across 1×, 7200×,
and return to 1×. The [weather handoff](../docs/handoff/weather.md#fixed-camera-performance-procedure)
has the launch commands and fixture coordinates. `SMOKE_CAPTURE=<prefix>`
writes one TGA per phase; `SMOKE_NO_ACCEL=1` omits the 7200x phase for a
control. If X11 window mapping is unresponsive, use
`SDL_VIDEODRIVER=wayland`, which bgfx supports for its Vulkan surface.

`lod_render_smoke` renders real frames through bgfx/Vulkan. It needs a GPU and
a display session, so it is built only on request (`EXCLUDE_FROM_ALL`) and is
never registered in CTest. Agents and CI without a display must not run it;
headless checks of the same logic belong in `world_logic_tests` or
`tree_benchmark`. Any future device test must stay out of the default suite
the same way, or carry a `device` CTest label and be excluded from default runs.

`item_icon_smoke` requests the shipped model-only and explicit item icons,
drives the real offscreen capture/readback path, and verifies that generated
PNGs land under `cache/item_icons/`, the second pass uses the cache, and berry
icons bypass it. It needs a GPU with texture readback and a display. Delete
`cache/item_icons/` first when checking first-use generation.

```bash
cmake --build build --target item_icon_smoke
rm -rf cache/item_icons
build/tests/item_icon_smoke
```

`item_world_smoke` exercises the world and shadow item shaders, wrapped
placement, moving and removed emitters, skinned drawing, and save/reload.
Pass a fresh output directory for its screenshot and temporary save.

```bash
cmake --build build --target item_world_smoke --parallel 8
build/tests/item_world_smoke /tmp/anym-item-smoke
```

```bash
cmake --build build --target lod_render_smoke
build/tests/lod_render_smoke /tmp/capture 900 lights
```

The cavern sweep exercises a mined shaft, stacked rooms, a blue lamp beyond
the detail radius, and the surface lip and cliff. It follows a generated
mountain entrance from above Y=512, toggles Night vision off/on/off, returns
to the mouth and dives to Y=66. The world uses seed 0, height seed 1234 and
feature seed 5678. Each stop writes a PPM and a CSV row with the camera,
topology, time, quality, detailed draw count, underwater state, vision and
magenta gap count. Keep each run in its own output prefix.

Run these separately from CTest on a Vulkan display. The checker expects
the full below/at/above sweep in both directions. It checks the blue light
across detail transitions, the waterline, the descent and a pixel-identical
return to darkness. Inspect the frames for other rendering defects.

```bash
cmake --build build --target lod_render_smoke --parallel 8
for scene in cavern cavern_sphere; do
  for quality in 0 2; do
    prefix="/tmp/$scene-$quality"
    SMOKE_FULL_SWEEP=1 SMOKE_SETTLE_LIGHTING=1 \
      SMOKE_TERRAIN=$quality SMOKE_QUALITY=$quality \
      build/tests/lod_render_smoke "$prefix" 80000 "$scene" &&
      python3 tests/benchmarks/check_cavern_sweep.py "$prefix.csv"
  done
done
```

Omit `SMOKE_FULL_SWEEP` for the main slab heights only. Set
`SMOKE_CAVERN_OCEAN=1` for just the dive or `SMOKE_CAVERN_DESCENT=1` for
the walk and dive. `SMOKE_SETTLE_LIGHTING=1` pumps additional diffuse updates
while paused. Leave it unset for frame timing comparisons.

For directional shadows, set `SMOKE_SUN` to a local fraction of a day
on the torus. Compare the same camera at 0.37 and 0.63. The crown and
trunk shadows should switch sides. The structure scene builds a pillar
with an overhanging platform, then backs away to show the terrain LOD.

```bash
SMOKE_SUN=.63 SMOKE_FOREST=tropical SMOKE_CAMERA="6144 6144 1.1 -0.61 47 3" \
  build/tests/lod_render_smoke /tmp/palms 1500 handover
SMOKE_SUN=.305 SMOKE_FOREST=tropical SMOKE_CAMERA="6144 6144 1.20 0.16 0 10" \
  build/tests/lod_render_smoke /tmp/glow 1500 handover
SMOKE_SUN=.62 build/tests/lod_render_smoke /tmp/tower 2000 structure
```

For sunset, check the same view at 0.746, 0.750 and 0.758. Long trunk
shadows should still be visible when the sun is halfway below the horizon
at 0.750. Once the disc has set, only the diffuse sky should light the grass.

```bash
SMOKE_FREEZE_ANIM=1 SMOKE_SUN=.746 SMOKE_FOREST=tropical \
  SMOKE_CAMERA="6144 6144 -1.56 -0.22 0 4" \
  build/tests/lod_render_smoke /tmp/sunset 1500 handover
```

Add `SMOKE_SUN_PAIR=1` to the palms command to freeze wind and water
and save two consecutive captures. The second advances the sun by one
60 Hz frame at normal game speed. Compare `/tmp/palms_before.ppm` with
`/tmp/palms.ppm`. Small changes along moving shadow edges are expected.
The whole pattern should stay steady.

The [diffuse skylight comparison](../docs/handoff/diffuse-skylight.md#reproduce-the-vulkan-comparison)
captures eight fixed views at noon, sunset and midnight, including a sealed
room before and after a lamp is added.

```bash
SMOKE_RADIUS=4 SMOKE_FREEZE_ANIM=1 build/tests/lod_render_smoke build/diffuse-stage3 4000 diffuse
```

The wrap scenes look across each boundary from both sides and count background
pixels below the horizon. `wrap` uses an older X-wrapped world and `wrap_z`
enables Z wrapping.

```bash
build/tests/lod_render_smoke /tmp/wrap-x 1600 wrap
build/tests/lod_render_smoke /tmp/wrap-z 1600 wrap_z
```

The `shapes` scene sets a grassy corner and ramp run against bare ramps
across an X chunk face. Check `/tmp/shapes.ppm` for continuous geometry at
the boundary and grass that follows the incline without spilling onto the
bare side.

```bash
build/tests/lod_render_smoke /tmp/shapes 1200 shapes
```

The river flyover starts at the mouth, crosses the X seam, approaches the
waterfall during a remesh, dives below the landing, then rises to the waterline.
Phase 4 should show air and underwater fog together. Phases 5 and 6
look across the submerged horizon and up through the sea surface.
Compare the PPM captures for missing or doubled water, submerged banks,
visible seams during handoff, and underwater fog.

```bash
for preset in 0 1 2; do
  SMOKE_TERRAIN="$preset" build/tests/lod_render_smoke "/tmp/river-$preset" 5000 river
done
```

Set `SMOKE_LIQUID_PAIR=1` to capture the same view at shader times 0 and
0.4 seconds. Compare each `_before.ppm` with the corresponding numbered
PPM. River phase 2 faces the falling sheet. The lava scenes isolate a
volcano at (6208, 6208) in a 96 by 96 region world. Phases 0 and 1 show
day and night. Near scenes also excavate a chamber beneath the pool and
advance the lava ledger for phase 2. Set `SMOKE_LAVA_STEPS=1` to keep two
ledges in the chamber and inspect the drop from each tread after 24 lava
steps. Use High for this edit because the
grouped terrain replacement can exceed the Low upload budget.

```bash
for scene in river lava_far lava_sphere_far; do
  SMOKE_LIQUID_PAIR=1 build/tests/lod_render_smoke "/tmp/$scene" 3000 "$scene"
done
for scene in lava lava_sphere; do
  SMOKE_TERRAIN=2 SMOKE_RADIUS=4 SMOKE_LIQUID_PAIR=1 \
    build/tests/lod_render_smoke "/tmp/$scene" 3000 "$scene"
done
```

The headless benchmark reports the build time and mesh size for the two
fallback patches that meet at the same seam.

```bash
cmake --build build --target lod_benchmark
build/tests/lod_benchmark --river
build/tests/lod_benchmark --sphere
```

To profile a real location, point the smoke test at a save. This reads the
world map and starts at its saved camera. It generates nearby chunks from
the map for repeatability, without writing to the save. A format-5 sphere save
is supported: near chunks are enumerated through the signed topology images
and use the same image frame and spherical sun uniforms as gameplay.

```bash
SMOKE_SAVE=/path/to/save SMOKE_TERRAIN=2   build/tests/lod_render_smoke /tmp/saved-view 850 saved
```

For a matching-size Torus device comparison, `torus_save` writes a synthetic
512x512-region save and prints its directory:

```bash
build/tests/lod_render_smoke /tmp/torus-save 1 torus_save
SMOKE_SAVE=/tmp/torus-save/<slot> SMOKE_TERRAIN=0 \
  build/tests/lod_render_smoke /tmp/torus-view 600 saved
```

## Weather comparison

The weather handoff's pre-weather fixture uses the normal chunk streaming,
editing, lighting, meshing and region save paths. Run the Vulkan capture
from the repository root on a device that supports the smoke harness.

```bash
cmake --build build --target app world_logic_tests lod_render_smoke shape_benchmark --parallel 4
mkdir -p build/weather-baseline
SMOKE_TERRAIN=0 build/tests/lod_render_smoke build/weather-baseline/weather-walk 2800 weather_walk
SMOKE_TERRAIN=0 build/tests/lod_render_smoke build/weather-baseline/weather-seam 1600 weather_seam
build/tests/shape_benchmark --legacy
build/tests/shape_benchmark
```

`weather_village` repeats the streaming route with four buildings using
two-piece wall cells. `weather` runs the ordinary chunk-face view alone.
`weather_walk` measures 60
frames after the view settles, moves the camera for 500 frames, then captures
the settled destination. Each step moves 2 m west and 1.5 m south, following
terrain at 24 m above the surface. `weather_seam` repeats the stationary view
at the world wrap. The camera and clock are printed at startup. Preset 0 is
Low with a four-chunk radius. Leave other `SMOKE_*` settings unset for
comparison.

The run writes captures and a dated save under the output prefix. It decodes
the saved ramp, plant layer, planted oak record and water after the checkpoints.
To inspect the save in the app, copy the dated folder into `saves/` and open
the copy through Load World. The smoke harness treats the quartzite roof as
fully light-transmitting. It has the regular opaque quartzite texture, and the
app copy uses the shipped block definition.

Frame times are wall-clock update, draw submission and flush time. The
measurement excludes the harness sleep, the stationary warm-up capture and
checkpoint writes. The queue peak is sampled immediately before submission and
after flush. The shape benchmark measures isolated CPU mesh builds with air
neighbors. The [weather handoff](../docs/handoff/weather.md#execution-log)
records the fixture coordinates and reference measurements.

### Ice-sheet shoreline replay

Copy the save to a disposable slot. Set the saved camera to the shoreline
view, then run the production gameplay camera approach and capture each
phase. The harness measures the distant view, the final 160 m of streaming
and the settled close view.

```bash
SMOKE_TERRAIN=0 SMOKE_CAPTURE=/tmp/shore build/tests/lod_render_smoke \
  /path/to/disposable/save 0 weather_shore
```

For a cold river, create a seed-2024 save and pass the dated directory
printed by the harness to the same camera approach.

```bash
build/tests/lod_render_smoke /tmp/cold-river 0 weather_frozen_river_save
SMOKE_TERRAIN=0 SMOKE_CAPTURE=/tmp/river build/tests/lod_render_smoke \
  /tmp/cold-river/<dated-save-folder> 0 weather_shore
```

### Regional weather fixture

Step 09 adds a session-only inspection fixture to the app. It does not change
the world or save file.

```bash
ANYM_WEATHER_FIXTURE=1 ./build/src/app/app
```

The two rows above the snow controls gain **WEATHER +6H**, **+1D**, **+30D**
and **+180D**, a **WEATHER FORCE** cycle (AUTO, CLEAR, CLOUDY, RAIN, SNOW) and
**WEATHER SITE** (START, NORTH POLE, EQUATOR, SOUTH POLE, X SEAM). The force
changes presentation only; the climate panel keeps the sampled temperature.
The tile panel shows the date, climate baseline, weather offset, resulting °C,
condition, cloud cover, physical precipitation rate, visual density, snow
fraction and wind speed. Rain and snow are near-camera world-space particles;
clouds drift with the sampled wind. Wait for streaming after a site jump. The
expected results and the step 09 replay are in the
[weather handoff](../docs/handoff/weather.md#step-09--2026-11-26).

### Weather at distance

`ANYM_WEATHER_DISTANCE_FIXTURE=1` starts gameplay paused and adds four
camera controls for a clear region beside heavy rain, snow and dry cloud.
The debug panel shows the eye coordinates, model date, summary rebuilds,
curtain draw count, particle count and frame time. The
[Playcheck E instructions](../docs/handoff/weather.md#playcheck-e--weather-from-afar)
give the save and positions.

On a Vulkan device, capture the paused ridge and seam crossing for every
terrain detail preset from the repository root.

```bash
cmake --build build --target lod_render_smoke --parallel 6
mkdir -p build/weather-distance-v2-check
for preset in 0 1 2; do
  SMOKE_TERRAIN="$preset" build/tests/lod_render_smoke \
    "build/weather-distance-v2-check/preset-$preset" 6500 weather_distance
done
SMOKE_TERRAIN=0 SMOKE_WEATHER_DRY=1 build/tests/lod_render_smoke \
  build/weather-distance-v2-check/dry 6500 weather_distance
SMOKE_TERRAIN=2 SMOKE_WEATHER_NATURAL=1 build/tests/lod_render_smoke \
  build/weather-distance-v2-check/natural 6500 weather_distance
```

The inland smoke scene uses seed 2024 at world day 1/3. It measures 32
stationary frames and 64 crossing frames, then captures the settled view
from inside the rain region. The dry run keeps the same regional clouds and
camera route and removes precipitation for image comparison. The natural
run looks east from X/Z 9800/10600 at a seeded storm beyond the dry
foreground. The harness draws distant terrain over the weather range plus
512 m. It uses a generated-surface query for near particle occlusion so it
can exercise both passes with zero voxel generation work. Gameplay uses
the loaded world and checks roofs and shapes.

### Cloud flight

Use `cloud_flight` to check the sky above the terrain with the same seed and
date. `SMOKE_FLIGHT` takes absolute eye X, Y, Z, yaw and pitch in radians, and
an optional weather override (0 natural, 1 clear, 2 cloudy, 3 rain, 4 snow).

```sh
SMOKE_FLIGHT="9800 2048 10600 0 -0.65 2" build/tests/lod_render_smoke build/above 6500 cloud_flight
SMOKE_FLIGHT="9800 1536 10600 0 0 3" build/tests/lod_render_smoke build/inside 6500 cloud_flight
```

Look for ground through gaps between the clouds in `above_0.ppm` and
diffuse mist without overhead rain in `inside_0.ppm`. With natural weather,
move several regions along Z looking back at the same bank. Its silhouette
should change with perspective while the weather over that bank stays fixed.

## Natural shape budget

`shape_benchmark` reports natural ramp coverage, column and mesh time,
resident sparse shape-table bytes, encoded chunk size and the dense
worst case (every cell shaped). It uses the scene in
`tests/support/lod_scene.hpp`; compare `--legacy` for the cube-only
baseline. The `--compound` run measures snapshot, edit and mesh costs for a
16 × 16 wall with two materials per tile. A `--stats` pass explains why cells stay whole blocks, and
`--map out.ppm` writes a shape map (red straight ramps, blue outer corners,
green inner corners, yellow diagonal corner ramps). `--sphere` samples the
same 8x8-chunk window from a square octahedral world; sphere natural ramps are
disabled, so it reports the cube-only path next to the Torus baseline.

```bash
cmake --build build --target shape_benchmark
build/tests/shape_benchmark
build/tests/shape_benchmark --sphere
build/tests/shape_benchmark --legacy
build/tests/shape_benchmark --compound
build/tests/shape_benchmark --stats
build/tests/shape_benchmark --map /tmp/shape-map.ppm
```

The natural device scene generates the hillside with generator 27, finds the
densest ramp cluster in region 45,45, streams chunks and draws near plus LOD
terrain. Use `SMOKE_CAMERA` for close-ups of a junction.

```bash
build/tests/lod_render_smoke /tmp/natural 900 natural
SMOKE_CAMERA="5793 5876 0 -0.28 12 4" \
  build/tests/lod_render_smoke /tmp/natural-close 700 natural
```

For a saved sphere, set `SMOKE_OVERHEAD=1` to put the sun above the camera
site. To inspect a fold, aim along the edge from half a tile inside it.
Compare with the reflected position and yaw turned by π. For example, on a
512-region sphere the east edge is at 65536 tiles.

```bash
SMOKE_SAVE=/path/to/save SMOKE_OVERHEAD=1 SMOKE_CAMERA="65535.5 15765 0 -0.46 0 8" \
  build/tests/lod_render_smoke /tmp/east-fold 1200 saved
```

Add `SMOKE_CLOUDS=normal` and repeat with `SMOKE_CLOUDS=turned` to compare
the sky through equivalent east-edge charts. Keep `SMOKE_OVERHEAD=1` and
use a positive pitch. This forces dry clouds with a fixed accumulated wind
offset and changes only the sky camera, leaving terrain streaming alone.

The walking variant halves the chosen terrain budget, moves the saved
camera through new regions for 500 frames and checks that the stationary
camera regains tile-spacing terrain and the terrain queue drains. Use
`saved_walk_full` for the same route with the full preset budget.

```bash
SMOKE_SAVE=/path/to/save SMOKE_TERRAIN=2   build/tests/lod_render_smoke /tmp/lod-budget-walk 2800 saved_walk
```

Massive tree approach (`docs/handoff/trees.md`, "Approaching massive trees"):
one elder in view, the game's chunk radius, the High terrain preset; it walks
from 1200 m to 40 m and prints per-section frame times and holes in the
distant tree wood.

```bash
SMOKE_TERRAIN=2 SMOKE_FOREST=elder SMOKE_ELDER_SPACING=3000 SMOKE_RADIUS=8 \
  SMOKE_APPROACH="1200 0.5 40" build/tests/lod_render_smoke /tmp/approach 9000 lights
```

Sunlight under a sawn elder limb: `SMOKE_LIMB_CUT=1` (same variables, no
`SMOKE_APPROACH`) settles on the thickest sideways limb, saws it, then logs
`limb_cut` sunlight samples on the ground under it; `SMOKE_LIMB_CUT=walk`
loads that ground first and stays at the cut.

Distant shade under structures (`docs/handoff/structures.md`, step 2): an
elder seen from 1 km, its limbs' shadows on distant terrain. Add
`SMOKE_NO_OCCLUSION=1` for the same frame without the sky occlusion map.

```bash
SMOKE_CAMERA="5857 6484 1.5708 -0.5 1000 0" SMOKE_TERRAIN=2 SMOKE_FOREST=elder \
  SMOKE_RADIUS=4 build/tests/lod_render_smoke /tmp/shade 3000 lights
```

## World-creation preview baseline

`preview_baseline` generates a complete world through the production CPU path
and reports elapsed time, peak resident memory, representative sites and an
optional region-atlas PPM. It uses the synthetic test asset definitions, so it
does not need a device or runtime assets.

```bash
cmake --build build --target preview_baseline --parallel 4
./build/tests/preview_baseline 90 512 512 build/preview-baseline/seed90-512.ppm
./build/tests/preview_baseline 90 512 512 build/preview-baseline/seed90-sphere.ppm sphere
```

The optional fifth argument `sphere` selects the square octahedral atlas; it
forces a square region count and skips the Torus hydrology pass.

The [world preview handoff](../docs/handoff/world-preview.md#step-1-baseline-2026-12-03)
records the current seed, dimensions and measurements. Manual tool; no CTest
threshold.

`preview_pan_baseline` generates the same world and replays a regional drag,
reversal and wrapped seam crossing through the production
`preview_regional` streamer. It reports cold/warm p50/p95/p99/max time until
the newly exposed visible tiles are ready.

```bash
cmake --build build --target preview_pan_baseline --parallel 4
./build/tests/preview_pan_baseline 90 512 512
```

Set `ANYM_MEASURE=1` on either benchmark or the app to print the phase table
(wall/CPU time, calls, work, counters, RSS snapshots) and the per-run creation
trace at exit. `anym::measure` is a no-op unless that variable is set. The
[world preview refinement handoff](../docs/handoff/world-preview-refinement.md#step-1-evidence-2026-12-03)
records the current results.

## Camera priority and streaming

Gameplay updates both schedulers' focus from the current camera position every
frame. Pending work is ordered by distance to chunk bounds, then request age and
coordinates. Every sixteenth dispatch favors the oldest pending work. Existing
worker jobs finish normally; unsent requests are immediately reranked when the
camera moves. Camera movement does not invalidate lighting data.

Indirect lighting waits only for its ready halo's direct-light dependencies,
not for unrelated distant columns. Direct light is published progressively.
Readiness notifications preserve existing valid light; changed direct sources
invalidate their dependent halos. Missing sky slabs inherit nearby beneficiary
priority, while a camera moving into the slab itself can raise its priority.

Chunk requests enqueue demand. `ChunkManager::update()` collects results and,
within a 2 ms main-thread budget, keeps up to `clamp(threads * 2, 4, 32)`
generation and `clamp(threads, 2, 16)` mesh jobs in flight. Chunks that
`LocationGenerator::isAirChunk` proves empty are published without a job, and
chunks with no visible geometry (all air, or solid and covered by solid
neighbour layers) finish meshing without one. Indirect sunlight is skipped
when it cannot change the direct light (all 15, or an opaque shell) and waits
while a neighbour is still queued for generation. Workers share a
priority-enabled pool: direct sunlight sweeps, generation prerequisites, and
urgent remeshes use the high tier; indirect spreads run at normal priority. Submitted jobs own snapshots, and identities
and revisions reject obsolete generation/mesh results after edits or replacement.
The existing uploaded mesh stays visible while its replacement is computed.

Priority regressions use a single controlled worker where exact ordering matters,
plus promise-based gates for worker queues. They cover near-first publication,
teleports, vertical movement, continuous arrivals, background progress, inherited
sky priority, caps, stable age, generation replacement, and mesh ordering.

```bash
ctest --test-dir build -L priority --output-on-failure --no-tests=error
```

## Plant simulation benchmark

```bash
cmake --build build --target flora_benchmark --parallel 4
./build/tests/flora_benchmark 10 300 4
```

Loads real generated chunks and plant layers through `ChunkManager`, resolves
them once, then advances the world clock and reports the main-thread cost of one
`FloraSimulation::update`. Arguments are days per update (default `0.02`),
measured updates and chunk columns per side. The clock moves further per frame
at higher game speeds, and the cost grows with the seeding cycles replayed, so
compare runs at a fixed value. `flora_update_us_per_layer` normalises to the
number of loaded plant layers.

The benchmark also reports generation time and how many soil columns needed
storage before any edits. After measuring growth it assigns 75% quality to
the loaded surface soil, then reports the number of rated blocks, change in
compressed save size and time for the edits and encoding. These numbers
depend on the distribution of soil and how well the values compress.
This manual benchmark has no CTest threshold.

## Fluid opening benchmark

```bash
cmake --build build --target fluid_benchmark --parallel 4
./build/tests/fluid_benchmark
```

Compares the 65-bucket `fluid::Profile::make` used by the water ledger with
the per-face `fluid::faceOpening` path lava uses for its crust neighbour
checks. Four representative geometries (slab, sealed middle, full cube, two
part crust) are built 50,000 times; the run prints both totals and the
speedup. The lava access layer also caches geometry, capacity and faces once
per update. Manual tool; no CTest threshold.

## Distant terrain patch benchmark

```bash
cmake --build build --target lod_save_benchmark --parallel 4
./build/tests/lod_save_benchmark saves/<slot> 2 8192 roots 2 1 warm 1
```

Reads a save's `world_map.dat`, `world.json` and `water.dat`, regenerates its
hydrology, and times `TerrainLod::build` for a fixed layout — the same
`SurfaceSampler` inputs gameplay's LOD jobs capture. Modes:

- `select` (default): the full layout `TerrainLod::select` returns for the
  saved camera.
- `roots [ring]`: only the coarse root patches around the camera, the class that
  dominated gameplay captures.
- `capture_probe`: isolates region-input capture, cached assembly and rock
  layers.

The trailing arguments are `[repeat] [nocache|warm] [threads]`. `nocache`
bypasses the shared `SurfaceInputCache`; `threads` runs the same layout on that
many CPU threads, which is how `TerrainLodManager` executes it. Reports total
and per-spacing cost, the slowest patches, peak resident memory, and the
`GeneratedHydrology` footprint cache counters (`hits`, `shared`, `produced`,
`evictions`) with the survey time split into lake, ocean and connected-ocean
work. Compare `threads=1` with the real worker count to see whether a survey
serialises the jobs. Manual tool; no CTest threshold.

## Falling payload benchmark

```bash
cmake --build build/tests-release --target falling_benchmark --parallel 4
./build/tests-release/tests/falling_benchmark log 100 8
./build/tests-release/tests/falling_benchmark log 200 10 50
```

The benchmark builds a headless flat floor, lays a `length x width x width`
trunk on its side like a tipped redwood, and reports the contact phase plus
each settlement slice (`settle_frames`, `settle_worst_ms`). The optional fourth
argument is joules per hardness; omit it to disable fracture. `slab` drops a
flat pancake instead. Streaming pumps run outside the measured falling work.
This benchmark is manual and has no timing pass/fail threshold in CTest.

## Lighting backlog benchmark

```bash
cmake --build build/tests-release --target lighting_benchmark --parallel 4
./build/tests-release/tests/lighting_benchmark
./build/tests-release/tests/lighting_benchmark teleport
./build/tests-release/tests/lighting_benchmark sphere
```

The optimized benchmark preloads a radius-eight cube (4,913 chunks), overwrites it
with explicit air, and isolates the production lighting scheduler with eight
workers and no mesher. Startup measures the central chunk. Teleport moves focus
to a corner at update eight and measures response from that point. Both report
first direct light, completed indirect light, and full backlog completion.
`sphere` uses a 2x2-region octahedral atlas with a 16x16-chunk footprint and
the same worker/preload contract.

Each update has a worker completion barrier; there is no artificial frame delay.
Reported frames are scheduler update opportunities, not measured rendering frames.
Target intervals start at zero for the initial dispatch or camera jump.
Elapsed times exclude preload/generation, rendering, mesh uploads, and user input.
The 2 ms dispatch budget makes counts hardware/load dependent. This benchmark is
manual and has no timing pass/fail threshold in CTest. Source supports
`LIGHTING_BASELINE` when compiled against saved pre-priority sources; it does not
contain a duplicate lighting algorithm. See `RESULTS.md` for the comparison.

## Item system benchmark

`items_benchmark` loads the shipped definitions and CPU models, builds a dense
wrapped placed-object room and a synthetic large save, and reports the step-20
numbers: encoded and estimated spatial-index bytes, model and animation cache
and pose cost, query/residency/full-cell cost, visible instances and render
LODs, per-frame CPU percentiles, `items.dat`/`actions.dat` encode and atomic
write/read time, and peak RSS against the NPC plan's 6 GB ceiling. It is a
manual tool with no CTest threshold.

```bash
cmake --build build --target items_benchmark --parallel 8
build/tests/items_benchmark [room_records] [save_items] [frames]
```

Defaults are 1024 room records, 100000 save items (a quarter placed, a tenth
pending or settled drops and a fifth active actions) and 600 frames. The
arguments set the room population, total unique save items and frame count.
The frame figures are the same CPU store, model-selection and animation work
gameplay calls; they do not include GPU submission or draw time.

## Distant terrain

The default suite includes surface/material agreement, deterministic geology,
stepped terrain, mixed-resolution seams, stepped-to-smooth joins, water,
finite-world bounds, coverage transactions and stale completions. See
[LOD.md](LOD.md) for architecture, tuning, benchmarks and optional Vulkan captures.

### Lantern fern lighting

Run `SMOKE_CAVERN_FLORA=1 SMOKE_SETTLE_LIGHTING=1 build/tests/lod_render_smoke /tmp/ferns 8000 cavern`
from the project root on a Vulkan display. The camera selects a tall hall
with underground soil and captures the same view with night vision off and
on. Substitute `cavern_sphere` for the other topology. Check the light pools
on the floor, especially where detailed plants give way to coarse cave walls.
