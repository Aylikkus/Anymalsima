# World preview refinement and large-world generation

The three-view workflow from the [first preview handoff](world-preview.md) is in use. This follow-up covers the cost of creating the world, the geography of its rivers, and how each view draws the terrain. Keep the player's current pan speed, wrapped navigation, Back behavior and unrestricted exact-tile start. The regional view now starts at its closest zoom and can be wheeled out to the tuned base field of view.

## Acceptance targets

| Area | Observable outcome |
| --- | --- |
| 2048 × 2048, Release, on the maintainer's machine | From pressing Generate to a finished atlas that accepts a click within **300 seconds**. **60 seconds** is the stretch goal. The maintainer observed roughly 30 seconds before rivers, about 15 minutes in the rivers/lakes stage, and about 40 minutes overall. Separate UI labels from measured timings. |
| Memory | **3 GB peak resident memory for the whole game**, including the roughly 2 GB base. Use 3,000,000,000 bytes as the working ceiling and report bytes and GiB. Include snapshots, workers and resident mapped pages. Record GPU allocation separately. |
| Rivers | More long, branching major systems that can be followed on foot from the uplands through confluences to a lake or sea. Remove most clustered, isolated single-channel rivers in humid country. Preserve lakes, dry depressions, outlets and the ability to recognize the water seen on the map in gameplay. |
| World atlas | One readable illustrated world. Make mountain ranges and volcanoes prominent, landmark trees recognizable, and small-world coasts continuous. For worlds whose **longer side exceeds 512 regions**, skip the fine atlas shoreline pass. |
| Regional and site maps | Flat, outlined, cel-shaded overhead terrain. Fine contours on slopes, stronger ink at cliffs, crater rims and ravines, quiet flat grassland. The shapes and surface colors should reveal what the player can actually visit. Both views draw local geography at every supported world size. |
| World dimensions | Both sides stay in 128–6128 regions, in steps of 16. Accept `max(width, height) <= 2 * min(width, height)`. Exact 2:1 is valid, as in the agreed 1024 × 512 example. |

## Maximum world size

The creation cap is 6128 regions per axis. A maximum square contains
37,552,384 regions and measures 784,384 tiles (784.384 km) per side, for
about 615,258 km² at one metre per tile. The default is 512 × 512.

The maintainer reported about three minutes to generate seed
`12792224280713372383`, around 10 GB peak RAM during generation and play,
a successful X-seam crossing, and a successful save on exit. The region
data in that save occupies about 491 MB compressed, with about 496 MB for
the whole slot. A planned creation warning for worlds larger than
2048 × 2048 will recommend 16 GB of RAM.
These sizes are aimed at players who want more room to explore. With the
planned cap of roughly two million entities, larger worlds can be more
sparsely populated.

This save exposed the previous 1 GiB decompression ceiling. Its compressed
`RGNS` section declares 2,516,009,736 raw bytes. First entry used the world
already in memory, so the error appeared on reopening. The world-map codec
now allows up to 3 GiB for `RGNS` and keeps the existing on-disk format.
Other sections retain the 1 GiB limit. The 67-byte minimum per region puts
an 8192 × 8192 world beyond the container's 4 GiB format ceiling even
before entity records.

A headless run reopened the maintainer's save and prepared gameplay entry in
about 37 seconds, including hydrology. It wrote a byte-identical copy of the
map to a scratch directory and reopened the copy.

Camera metadata stores and reads double-precision positions in the existing
JSON fields. Tree streaming uses the same wrapped distances for request
retention and priority on X and Z. Legacy worlds retain their bounded Z axis.

## Progress and evidence

Design and source review completed 2026-12-03. Update a row when its verification has been run. Record build, hardware, seed, dimensions, command and evidence. Use visual captures at native size alongside timing data.

| Step | Work | State | Evidence |
| --- | --- | --- | --- |
| 0 | Review current source, seven screenshots and art references | Complete | Baselines and visual targets below |
| 1 | Measure full-app time, peak memory and pan latency | Complete | [Step 1 evidence](#step-1-evidence-2026-12-03): 512² full app 93.1 s generation + 23.5 s atlas, peak 3,135.8 MiB; 128² full app 30.6 s, peak 1,743.6 MiB; pan p95 195 ms / max 920 ms at 512²; 1024² generator 311.7 s, 4.94 GiB |
| 2 | Couple dimensions in the creation menu | Complete | [Step 2 evidence](#step-2-implementation-2026-12-03): pair rule and every gesture covered headlessly; Generate re-resolves and labels match; device drag and elongated-save check outstanding |
| 3 | Move atlas work off the UI thread and index its inputs | Complete | [Step 3 evidence](#step-3-implementation-2026-12-04): async atlas worker + coalescing/cancel; stitch 23.1 s → 1.92 s at 512², 1.00 comparison/span at 128²; 50/50 preview cases pass; device Back/resize check outstanding |
| 4 | Fit the generation working set within the process budget | Complete (2048² over budget) | [Step 4 implementation](#step-4-implementation-2026-12-04): dense region/hydrology/span/index storage compacted; 512² generator peak 1.305 → 0.636 GiB, 1024² 4.711 → 1.782 GiB; 2048² 4.015 GiB / 681 s, still 1.22 GiB over the 3 GB ceiling until step 5 thins rivers |
| 5 | Build long, branching drainage networks and reduce repeated surveys | Complete (headless) | [Step 5 implementation](#step-5-implementation-2026-12-04): v54 drainage, 82–91% fewer short humid outlets on tested seeds, 2048² generator 251.48 s / 1.692 GiB, 258 focused cases passed |
| 6 | Correct atlas coasts and enlarge illustrated ranges | Complete (headless) | [Step 6 implementation](#step-6-implementation-2026-12-04): smooth 512-or-smaller atlas surface, whole-frame coast refinement, zero probes at 528 x 512, 11 px volcano icons and ridge chains; 264 focused cases |
| 7 | Draw overhead surface materials, landmarks, snow and contours | Implemented (headless) | [Step 7 implementation](#step-7-implementation-2026-12-04) and [artwork follow-up](#preview-artwork-follow-up): generated terrain, cover, snow and tree billboards in all views, regional elevation palette without a region grid; 729 CTest cases; device comparison outstanding |
| 8 | Draw landmark tree silhouettes and actual crown footprints | Complete (headless) | [Step 8 implementation](#step-8-implementation-2026-12-04): reduced limb/crown shapes carried by species, variant, rotation and site hash; 316 focused cases; device comparison outstanding |
| 8.5 | Show depressions, snow and ice sheets on the illustrated atlas | Implemented (headless) | [Step 8.5 implementation](#step-85-implementation-2026-12-04): brown basin palette with hill shading and 12 m contours, temperature-driven snow, white interpolated ice sheets; 3 new preview cases |
| 9 | Optimize regional panning and final atlas delivery | Implemented (headless) | [Step 9 implementation](#step-9-implementation-2026-12-04) |
| 9.5 | Animate rivers during generation and final atlas preparation | Implemented, with playback revised in step 10 | [Step 9.5 evidence](#step-95-evidence-2026-12-04) |
| 10 | Refine seed input, regional detail and river playback, then verify the Release flow | Three Release sizes measured, sharper clip follow-up | [Step 10 implementation](#step-10-implementation-2026-12-04) |

### Reproduction inputs

- **Large world:** seed `6497486282703712928`, 2048 × 2048. The maintainer reported about 13 GB and 40 minutes in the app. The status text does not identify which allocation or routine dominated. The screenshot ending in `194828.png` records the settings.
- **Pocket:** seed `2296655828246361127`, 128 × 128. The screenshot ending in `204102.png` shows *Carving rivers and lakes* and a provisional image. Capture that stage and the finished image separately. The existing generator-only benchmark for this seed measured **8.44 s and 169,464 KiB peak RSS** with synthetic assets, generator 53. Useful sample regions in that run include volcano (37,43), marsh (46,83), swamp (46,85), and sea ice (65,110). Re-locate sites after a generator version change.
- **Historical comparison:** seed 90, 512 × 512, measured 81.44 s in the generator-only benchmark. Previous automated checks established navigation and save behavior. Add the full menu, shipped tree/material definitions and renderer to any claim about player-visible time or total memory. [Earlier measurements](world-preview.md#step-11-implementation-2026-12-03)
- **Visual comparison:** originals are in `/home/alikku/Загрузки/map_preview_out/`. In `201305.png` (filename suffix) green meets tan at a soft right angle. In `201134.png`, broad color steps obscure the shape of the slope. `194906.png` and `194920.png` show angular transitions adjoining ice. Use `/home/alikku/Загрузки/map-references/top-down (detailed map view)/preview.jpg` for the closer maps. Its rock faces form connected inked shapes around basins, water has a defined bank, and flatter land leaves room between marks. Use `images.jpg` and `images-1.jpg` under `top down but with icons angled view/` for grouped atlas ranges and landmark spacing.

## 1. Instrument the path the player actually waits for

1. In `CreateWorldState`, timestamp Generate, first visible relief, generator result delivery, first finished atlas submission, and first accepted drill-down with its resulting frame. Also time site entry and Choose. Record frame gaps while a large world is building. The existing `preview_baseline` calls the generator with synthetic assets and no preview sink. Keep it as a separate CPU baseline.
2. Add coarse profiling zones around coarse flow accumulation/routing, basin and ocean construction, river beds, lake surveys, detailed reach profiles, each rebuild, region relabeling, stage capture, landmark placement, river path stitching, atlas fill, shoreline probes, symbols, upload and presentation. Count work as well as time: regions, distinct reaches/spans, terrain samples, surveyed basins, retries, cache misses and peak active workers. A wall-time trace plus aggregate CPU time distinguishes serial work, contention and worker starvation.
3. Mark phase boundaries with current/peak RSS and live bytes by owner. Include `World::regions`, generation arrays, hydrology ground/body arrays, rivers and their indexes, survey scratch per worker, snapshots held by producer/queue/UI, atlas buffers, previous worlds retained for regeneration, and save/entry buffers. Count container capacities and temporary duplicates. Cross-check against process RSS using a Release build with the same assets. Use a separate profiled run if tracing changes the peak.
4. On the current regional map, record frame times and request-to-visible-tile latency during a repeatable drag, reversal, and seam crossing. Compare warm-cache and cold-cache movement. Keep map size, DPI, route and pointer speed with the capture.

**Verify:** Produce a phase table with wall time, total CPU time, worker counts, RSS and the largest simultaneous owners. Reconcile the visible final label with the actual last generator pass and subsequent UI work. Capture the expensive large-world baseline once where hardware permits, then iterate on pocket, 512² and 1024² before repeating the full-size run. The maintainer's observation remains the baseline until replaced by like-for-like measurements.

### Step 1 evidence (2026-12-03)

**Instrumentation added.** `src/engine/core/measurement.hpp` is an opt-in
(`ANYM_MEASURE=1`) recorder for aggregate wall/process-CPU time, call and work
counts, named counters/scalars, RSS snapshots and per-run wall-clock traces. It
is wired into `CreateWorldState` (Generate, first relief, result delivery,
drill-down, site entry, Choose, generation frame gaps), `WorldPreview` (world
symbols, landmark placement, river stitching, atlas raster/upload, first
regional/site frame), `WorldGenerator` and `GeneratedHydrology` (every pass,
each hydrology rebuild, flow accumulation/tracing, lake surveys, reaches,
relabeling, stage captures) and `preview_regional` (tile builds, cache bytes,
request-to-visible latency). Owner estimates are `World::memoryUsage()` and
`GeneratedHydrology::memoryUsage()`; they count container capacity, not only
size. The existing `preview_baseline` remains the synthetic-asset CPU baseline
and now prints the same table. A new `preview_pan_baseline` replays a drag,
reversal and wrapped seam crossing against the production `preview_regional`
streamer.

**Run conditions.** AMD Ryzen 7 3700X (8C/16T), 28 GiB RAM, Radeon RX 6600,
Linux 7.2.10, clang++, `RelWithDebInfo` (`-O2 -g -DNDEBUG`, not a pristine
`Release`), commit `4ec7203`, Vulkan renderer, X11 1280 × 720, shipped assets.
The app was driven at native size; captures are
[`preview-refinement-step1-512-atlas.png`](../../screenshots/preview-refinement-step1-512-atlas.png),
[`-regional`](../../screenshots/preview-refinement-step1-512-regional.png),
[`-site`](../../screenshots/preview-refinement-step1-512-site.png) and
[`-gameplay`](../../screenshots/preview-refinement-step1-512-gameplay.png).

**Full-app 512 × 512, seed `10535562060576218256`** (random seed shown by the
menu; `ANYM_MEASURE=1 ./build/src/app/app`):

| Event | Time from Generate |
| --- | ---: |
| First visible relief | 113.8 ms |
| Final preview stage delivered (label *Finalizing shores*) | 93,030.2 ms |
| Generator result delivered | 93,142.2 ms |
| Final atlas raster finished | 116,669.6 ms |
| Final atlas uploaded | 116,669.8 ms |
| Regional drill-down accepted → first regional frame | 201,387.3 → 201,421.3 ms (+34.0 ms) |
| Site drill-down accepted → first site frame | 233,773.2 → 234,912.1 ms (+1,138.9 ms) |
| Choose → world entry prepared → gameplay | +155.4 ms |
| Generation frame gap | max 108.0 ms; none over 500 ms |

| Phase | Wall s | CPU s | Calls | Work |
| --- | ---: | ---: | ---: | ---: |
| World generation/worker total | 93.142 | 431.021 | 1 | 262,144 regions |
| Hydrology build (including 3 salt-pan rebuilds) | 87.916 | 389.263 | 4 | 262,144 |
| Lake surveys | 22.704 | 223.839 | 4 | 6,552 basins |
| Reach profiles | 44.939 | 113.641 | 4 | 34,008 beds |
| Relabel water | 4.314 | 34.782 | 1 | 262,144 |
| Stage capture | 0.028 | 0.069 | 5 | — |
| Preview atlas/build | 23.825 | 26.042 | 6 | 2,973,696 px |
| Atlas rasterize | 0.521 | 2.732 | 6 | 2,973,696 px |
| World symbols | 23.302 | 23.307 | 1 | 72 landmarks |
| River stitching | 23.124 | 23.128 | 1 | 5,509,651 spans |
| Stitch river paths | 22.945 | 22.949 | 1 | 11,877,381 endpoint comparisons |
| Preview raster/symbols | 2.331 | 6.363 | 75 | 4,325,062 px |
| Shoreline probes | 0.087 | 0.455 | 6 | 2,973,696 px |
| Regional visible tile build | 2.509 | 6.567 | 36 | 589,824 px |
| Regional/draw | 1.635 | 3.072 | 109,275 | — |
| Site/draw | 1.538 | 1.957 | 226,228 | — |

**Full-app 128 × 128, seed `17382393559150061498`:** first relief 9.6 ms,
final stage 30,642.6 ms, generator result 30,675.0 ms, final atlas 30,763.6 ms;
Choose-to-gameplay 17.5 ms; maximum frame gap 40.0 ms. Generation was dominated
by hydrology (30.010 s wall / 99.389 s CPU over 3 builds, of which lake surveys
28.365 s / 95.241 s CPU). The first regional frame took 51.9 ms after the
drill-down; the first site frame 915 ms later. This seed rebuilt hydrology twice
and is much slower than the 8.44 s generator-only pocket benchmark, so rebuild
count — not dimensions alone — drives the small-world spike.

**Generator-only CPU baselines** (`preview_baseline`, synthetic assets,
generator 53):

| World | Generate | Peak RSS |
| --- | ---: | ---: |
| 128² seed 2296655828246361127 | 8.26 s | 174,668 KiB (0.167 GiB) |
| 512² seed 90 | 82.79 s | 1,368,348 KiB (1.305 GiB) |
| 1024² seed 90 | 311.66 s | 4,939,632 KiB (4.711 GiB) |

The 512² result reproduces the historical 81.44 s within 1.7%, so the added
instrumentation is not measurably distorting that path. The 1024² run owns
4,600.6 MiB after generation.

**Memory, 512 × 512.** Process peak was **3,135.8 MiB (3,288,109,056 bytes,
3.06 GiB)**. Generation peaked at 1,315.6 MiB; the delivered world owned
981.9 MiB, of which hydrology owned 921.6 MiB. During generation the largest
simultaneous owners were hydrology ground/body arrays, river beds and reaches,
22,038,604 distinct spans and their indexes; the atlas cached only 2.8 MiB of
RGBA and uploaded 1.9 MiB. The regional streamer high-water mark was 6.0 MiB
and the stage queue 9.4 MiB. Snapshots:

| Boundary | RSS MiB | Peak MiB | Owner MiB |
| --- | ---: | ---: | ---: |
| Generate pressed | 163.9 | 164.8 | 0.0 |
| After height | 200.0 | 200.0 | 26.0 |
| After features | 227.6 | 227.6 | 28.6 |
| Hydrology built (last of 4) | 1,239.6 | 1,315.6 | 921.6 |
| Generate complete | 1,304.1 | 1,315.6 | 981.9 |
| World delivered | 1,302.9 | 1,315.6 | 981.9 |
| Entry ready | 1,473.1 | 1,646.4 | — |

The **128 × 128** app peaked at 1,743.6 MiB (1,828,331,520 bytes, 1.70 GiB).
The **1024 × 1024** generator-only run
(`ANYM_MEASURE=1 ./build/tests/preview_baseline 90 1024 1024`) took
**311.657 s** and peaked at **4.94 GiB (5,058,183,168 bytes)**, owning
4,600.6 MiB after generation. The 512² app exceeded the 3 GB ceiling by about
136 MiB; the 1024² generator alone already exceeds it. GPU allocations are
**not** included in these numbers.

**Reconciling the label.** The menu shows *Finalizing shores* when the Final
stage is captured (93.03 s). The generator returns 112 ms later and
`onFinished` clears the status, but the final atlas is not uploaded until
116.67 s. The player therefore sees a blank status for **23.5 s** while the UI
thread runs landmark placement plus river stitching (23.3 s of the 23.8 s atlas
build). Landmark placement itself is 0.18 s; stitching is 23.1 s. This is the
step 3 target, now measured rather than inferred.

**Pan latency.** `preview_pan_baseline [seed] [width] [height]` replays ten
2-region steps right, ten back, then an 8-step wrap crossing from both sides,
cold and warm. It measures the time from `requestView` until every newly
exposed visible tile is present; steps where no new tile is exposed report 0.

| World | Route | Cold p50 | p95 | p99 | Max | Warm max |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| 128² seed 2296655828246361127 | drag/reversal | 0.0 | 33.8 | 33.8 | 201.5 ms | 0.0 |
| 128² seed 2296655828246361127 | seam crossing | 0.0 | 41.9 | 41.9 | 198.1 ms | 0.0 |
| 512² seed 90 | drag/reversal | 0.0 | 194.6 | 194.6 | 920.1 ms | 0.0 |
| 512² seed 90 | seam crossing | 0.0 | 174.4 | 174.4 | 997.0 ms | 0.0 |

The live 128² app additionally recorded a worst visible-tile latency of
**12,706 ms** while panning; the streamer built 128 tiles and the visible
batch took 14.9 s wall (59 builds, 38.3 s CPU). Regional cache high-water was
12.0 MiB in the app and 13.3 MiB in the benchmark. Warm-cache movement is
immediate. Cold movement and seam crossing can stall for 0.2–1.0 s at 512²,
and the app showed a multi-second outlier under load.

**Outstanding.** The reported 2048 × 2048 / 13 GB / 40 min baseline was not
rerun here; 1024² is the largest measured size. These are `RelWithDebInfo`
results, and GPU memory is separate. The app run used random seeds rather than
the named reproduction seeds because the menu drove the run; the 1024²
generator run used seed 90. The next steps should repeat the 2048² case in a
Release build with GPU allocation reporting.

## 2. Constrain the creation sliders as a pair

Superseded: world creation now uses one size slider that sets width and height
1:1 (all new worlds are square for Torus and Sphere). The companion pair
helpers and second slider were removed; existing rectangular saves and small
generator fixtures still use their stored dimensions.

Step 2 was implemented and measured at the original 2048-region cap. The
pair rule uses the current `WorldGenSettings::MaxRegions` as its upper bound.

Put the pair calculation beside `WorldGenSettings::snapRegions`. Start with the axis the player is dragging, snapped to the existing lattice. Its value determines the permitted range of the opposite axis:

```text
otherMin = max(128, ceilToMultipleOf16(edited / 2))
otherMax = min(2048, 2 * edited)
other    = clamp(previousOther, otherMin, otherMax)
```

Use integer arithmetic. Update both thumbs and numeric labels from the resolved pair in one operation. Keep the active thumb draggable across the global range. Recompute the companion's legal interval as the drag proceeds, including when the player switches axes. Avoid mutually fixed slider bounds that would prevent either thumb crossing 1024 from 512. `Slider::setRange` calls `setValue`, which can emit `onValueChanged`; handle programmatic changes without recursive snapping or oscillation. Use the same pair rule when capturing settings on Generate. Apply it to new-world creation. Existing rectangular saves and small generator fixtures use their stored dimensions.

| Gesture | Expected dimensions, width × height |
| --- | --- |
| From 512 × 512 drag width to 1024 | 1024 × 512 |
| Continue to 1040, then 1504 | 1040 × 528, then 1504 × 752 |
| Pointer indicates about 1512 | Existing half-step rounding yields 1520 × 768 |
| From 2048 × 1024 drag height down to 512 | 1024 × 512 |
| From 512 × 512 drag width down to 128 | 128 × 256 |

**Verify:** Test every legal active-axis step against representative companion values and repeat with axes reversed. Exercise drag, release, switching axes and rapid reversal through 2:1. Confirm seed and settings passed to generation match the labels. Load a pre-change elongated save. Replace only the creation-control expectations in the `dimension_*` tests that conflict with the new rule.

### Step 2 implementation (2026-12-03)

`WorldGenSettings` now owns the pair rule beside `snapRegions`:
`companionRange(edited)` returns
`[max(128, ceil16(edited / 2)), min(2048, 2 * edited)]`,
`companionRegions(edited, previousOther)` clamps a previous value into that
interval, and `resolveRegions(width, height, widthEdited)` resolves both axes
from the axis the player last touched. All three use integer arithmetic and
return values on the existing 128–2048 / 16 lattice; the edited axis keeps its
snapped value.

`CreateWorldState` tracks the last touched axis and guards programmatic slider
updates with `syncingDimensions`, so `setValue` → `onValueChanged` cannot
recurse or oscillate. Both sliders always stay on the same global 128–2048
track: the active axis determines the pair, and only the companion's *value* is
clamped to its legal interval. Narrowing the companion's slider bounds was
rejected because it rescaled that thumb between drag steps, making a correct
value appear to wander on the track. With a shared track the companion thumb
moves only when its clamped value actually changes, and either thumb can cross
1024 from 512. Every edit updates both thumbs and both numeric labels from the
resolved pair in one guarded operation. Generate re-resolves the pair from the
last touched axis, writes it back to the controls, and passes those labels to
`WorldGenSettings::fromSeed`. Loading a save and the small generator fixtures
still use their stored dimensions.

**Automated verification.** Build `RelWithDebInfo`, clang++, same machine and
commit tree as the step 1 runs. No display or GPU is available in the agent
environment, so the pointer gestures and the elongated-save load remain manual.

```bash
cmake --build build --target world_logic_tests app --parallel 4
ctest --test-dir build -R 'dimension_' --output-on-failure --no-tests=error
```

All six `dimension_*` cases passed:

| Case | Coverage |
| --- | --- |
| `game.world.dimension_settings_lattice_and_independent_axes` | Lattice endpoints and rounding; companion interval endpoints at 128, 1040 and 2048; a legal 144 × 272 pair survives; derived seeds are untouched |
| `game.world.dimension_pair_rule_matches_creation_gestures` | Every row of the gesture table, including 1040 → 528, 1504 → 752, 1512 → 1520 × 768, height 512 → width 1024 and width 128 → height 256, then the same gestures with axes reversed |
| `game.world.dimension_pair_rule_stays_legal_for_every_step` | 121 active-axis steps × seven representative companions × both axes: active value kept, lattice and global bounds, 2:1 ratio, companion interval, idempotent re-resolution and symmetric reversal; plus rapid 512/2048/128 reversals |
| `game.world.dimension_seed_field_parses_reproducible_values` | Seed parsing still round-trips |
| `game.world.dimension_generation_keeps_both_axes_independent` | The 8 × 12 small fixture still generates with its stored dimensions and X/Z periods |
| `game.world.dimension_world_map_round_trips_rectangular` | The 17 × 5 rectangular save still round-trips |

**Outstanding device check:** in the Release game, drag every row of the
gesture table, release, switch axes, and reverse rapidly through 2:1 while
confirming both labels and the dimensions in the run trace. Load a pre-change
elongated save and confirm it opens with its stored width × height instead of
being re-snapped.

### Step 3 implementation (2026-12-04)

The fitted atlas no longer builds inside `WorldPreview::draw`. A new
`preview_atlas::Streamer` owns one worker, immutable inputs and the published
`preview_raster::Image` plus world symbols. `WorldPreview` only requests a
target (generation, width, height), polls for a result, and performs the bgfx
upload and draw on the render thread. Only one build runs and only the latest
request is retained, so a viewport change or regeneration coalesces instead of
queueing old stages. The previous coherent texture stays on screen while the
next frame runs. A run/width/height identity and serial reject late frames;
`invalidate` joins the worker before the widget releases the world, stage or
asset pointers.

`preview_raster::Request` now carries an optional cancellation callback that
the row, probe, outline and symbol loops honour. This lets `Back`, resizing,
regeneration and widget destruction stop a large atlas promptly instead of
joining it to completion.

Landmark placement, river stitching and index construction run in the atlas
worker. `GeneratedHydrology::forEachPreviewRiverSegment` visits the published
spans directly, removing the two full span copies (`previewRiverSegments()`
plus a `RiverSegmentInput` vector). `preview_symbols::stitchRiverPathsFrom`
groups open endpoints by reach in canonical 8-tile buckets, searches only the
three-by-three neighbourhood covering the join tolerance, and keeps the stable
nearest/lowest-path tie break. Forks, delta mouths and wrapped seam joins keep
their previous topology.

Finished river paths and landmark anchors now carry a canonical region-bucket
index. Regional tiles and the site view set `spatialSymbols`, query the visible
region window plus a stroke/crown margin, then filter exact segment bounds with
the nearest wrapped image. The site view assembles only this local subset
instead of copying and re-anchoring the whole world collection. The fitted
atlas keeps its full-frame pass, so its existing seam composition is unchanged.

The measurement recorder also had a latent exit-order bug: its `atexit` dump
ran after the function-local singleton had been destroyed and read freed phase
records. The dump is now registered after the recorder, so it runs first.
`ANYM_MEASURE=1` completes again.

**Automated verification.** `RelWithDebInfo`, clang++, same machine and asset
set as step 1; no display or GPU is exposed to this agent session, so the app
was not driven.

```bash
cmake --build build --target world_logic_tests preview_pan_baseline app \
    --parallel 8
ctest --test-dir build -R 'preview_' --output-on-failure --no-tests=error
ANYM_MEASURE=1 ./build/tests/world_logic_tests \
    preview_river_stitch_indexes_open_endpoints
ANYM_MEASURE=1 ./build/tests/preview_pan_baseline \
    2296655828246361127 128 128
ANYM_MEASURE=1 ./build/tests/preview_pan_baseline 90 512 512
```

All 50 cases in the preview run passed, including nine new ones. The wider
focused run (`preview|dimension_|hydrology|river|lake|depression|start_tile`)
passed **128/128**.

| Case | Coverage |
| --- | --- |
| `game.world.preview_river_stitch_indexes_open_endpoints` | 1 vs 128 unrelated reaches; all endpoints join, and comparisons stay bounded per span |
| `game.world.preview_river_stitch_preserves_forks_mouths_and_seams` | Trunk, two tributary reaches, split delta mouths and a wrapped seam join |
| `game.world.preview_symbol_index_queries_only_the_visible_window` | River/landmark buckets, seam copies and exact nearest-image bounds |
| `game.world.preview_raster_honours_worker_cancellation` | Sampled and atlas raster paths return immediately for a cancelled frame |
| `game.world.preview_spatial_symbols_match_the_full_symbol_pass` | Indexed crop pixels match the full symbol pass |
| `game.world.preview_atlas_publishes_latest_and_reuses_symbols` | Same-generation symbol reuse; new generation drops old inputs |
| `game.world.preview_atlas_coalesces_rapid_size_changes` | Three queued sizes produce one build at the latest size |
| `game.world.preview_atlas_failed_target_stays_terminal` | A failed run/size is not retried every frame; a new size is attempted once |
| `game.world.preview_atlas_cancels_slow_worker_and_drops_late_frames` | Slow first build is cancelled, late frame dropped, latest size published, `invalidate` clears the result |

**Join work.** `ANYM_MEASURE=1` on the stitch test reports 8,256 spans and
8,127 endpoint comparisons over the one-reach and 128-reach runs combined,
**0.98 comparisons per span**; bucket probes were 8,631. A full scan of the
128-reach case would have compared each span with every accumulated path.

**Pocket full-pipeline sample, seed `2296655828246361127`, 128 × 128**
(`preview_pan_baseline`, synthetic assets): river stitching **0.054 s** over
203,951 spans and 203,689 comparisons (**1.00 per span**), 1,382 stitched paths,
1,864 index buckets; the spatial index took **0.006 s** and held **2.30 MiB**.
Peak process RSS **161.7 MiB**; the pan replay remained at the step 1 level
(p95 30.9 ms cold, 0 ms warm, max 201.5 ms for drag/reversal). Generator-only
time was unchanged at **8.39 s**, **166,636 KiB** peak in the separate
`preview_baseline` run.

**512 × 512 sample, seed 90** (`preview_pan_baseline`): stitching **1.92 s**
over 6,566,178 spans and 6,559,120 comparisons (**0.999 per span**), 22,770
stitched paths, 47,643 index buckets and **0.224 s** for the spatial index. The
step 1 implementation spent **23.1 s** in the same stitch pass. Peak process RSS
for the benchmark was **1,503.6 MiB**. This is the symbol/index path only, not a
full-menu app measurement. The index scales with published spans, so step 4's
2048² working set must include it alongside the stitched points.

**Outstanding device check:** in the Release game, inject a slow atlas build by
building a large world, then exercise Back, window resize and regeneration while
the worker runs. Confirm input and the last coherent image continue, late
frames never replace the current run, and the finished atlas accepts its first
click without a full-world job on the UI thread. Full-app Generate-to-click
timing and peak RSS for 128², 512² and 2048² remain step 10 evidence.

## 3. Bound the work between generator completion and the first click

- `WorldGenerator::generate` emits Final **after** hydrology and regional relabeling. `WorldPreview::draw → ensureRaster → buildRaster` then creates the frame image synchronously. Its final-world path calls `worldSymbols`, places landmark trees, copies river spans and stitches paths. Measure these separately. Removing atlas probes leaves the water needed by gameplay, regional and site views intact.
- In `preview_symbols::stitchRiverPaths`, every span currently scans every accumulated path for a compatible endpoint. Group by reach, index open endpoints by canonical tile buckets covering the join tolerance, and compare only nearby endpoints. Preserve stable tie breaks, wrap-aware distances, forks and mouths. Feed the existing span storage directly where lifetime permits. Build a spatial index of completed river segments and landmark bounds so closer views query only the visible rectangle plus stroke/crown reach. `siteSymbols` currently copies and reanchors the entire collection for each site.
- Publish compact immutable atlas inputs or pixels from workers. Run rasterization and landmark preparation away from draw/input callbacks. Limit outstanding work by bytes, coalesce old stages, and publish results with run/viewport identity. Leave texture upload and draw submission on the render thread. Keep the last coherent image during work, make terminal success/failure visible, and let generation progress without waiting for intermediate frames to draw. Own worker inputs through cancellation, viewport replacement, regeneration and exit.

**Verify:** On equivalent input compare old/new path connectivity, branch endpoints and seam joins. Double the number of **unrelated** reaches and report endpoint comparisons per span. Inject slow raster/landmark workers while clicking Back, resizing and regenerating. Input should continue, late frames must lose to the current run, and the completed atlas should accept its first click without a full-world job on the UI thread.

## 4. Budget resident memory before widening parallel work

At 2048² there are 4,194,304 regions. **Every additional 32 bytes per region costs 128 MiB.** With a measured base near 2 GB, roughly 1 GB remains for all incremental resident allocations. Size the working set against the measured base for that run. A 1 GB worker-cache limit by itself would consume the entire allowance.

- Rank simultaneous owners from step 1. Audit dense per-region storage and mostly empty containers first. Examples include the per-region entity vector, duplicated hydrology fields, stage snapshots with one `PreviewCell` per region, and multiple path/span representations. Measure `sizeof`, capacity, occupancy and lifetime. Generate screen-bounded stage summaries and retain sufficient detail only for the completed world and visible closer views.
- Reuse phase-local storage after its last reader, release large capacities at phase boundaries and remove overlapping full-world copies. Where profiling justifies a format change, use compact scalar arrays plus sparse payloads for exceptional regions. Enumerate all callers before changing authoritative region or water storage. Measure regeneration with an old world retained as well as a fresh launch.
- Give parallel surveys a shared **byte budget** for queued results, in-flight scratch and retained masks. Publish compact counts or outlet records as each batch completes. Admit jobs by estimated footprint, with a bounded path for one large basin. Use on-disk blocks only for a measured, cold or sequentially consumed owner still preventing the target. Measure read/write latency, resident mapped pages, cancellation cleanup and save/load behavior if this is needed.

**Verify:** Show before/after bytes for the largest simultaneous owners and a whole-process RSS timeline. Check deterministic output after eviction and retry. Run regeneration and cancellation at peak allocation. Repeat some seeds with one worker and several workers. More workers must fit the same memory budget. Record gaps against 3 GB even if the generator-only benchmark passes.

### Step 4 implementation (2026-12-04)

The step 1 owner ranking put two dense arrays and the river index first.
`Region` was 104 bytes because every one of up to 4,194,304 regions carried an
empty `std::vector<WorldEntity>`; generation places no entities, so the vector
was pure overhead. Regions now carry scalar fields only (64 bytes) and the
sparse `World::regionEntities` map owns the rare payload. The biome, land,
vegetation, crust and flow enums are one byte wide, and the region fields are
ordered to remove padding. The save codec keeps the same `RGNS` byte layout.

Hydrology is the other dense owner. `Ground` and `RegionWater` now pack their
classification flags and saturate heights at `int16`, and `Span` stores an
`int16` end offset plus its profile bytes instead of two full `Vec2i`
endpoints. The river index only inserts a span into bucket rectangles that
actually intersect the span's query capsule, uses 32-tile query buckets while
keeping the 16-tile span merge length, and adds the floodplain reach only at
the generator-version maximum (9 tiles after the revised floodplain, 20 for
older worlds). This cut the index entries by roughly five times without
changing point-query results.

Lake preparation publishes `Survey` results in batches of 64. The existing
64 MiB prepared-lake and 96 MiB reach-mask budgets stay in force, but queued
counts and compact masks no longer accumulate for every basin before the last
worker finishes. The creation menu also passes the map widget's pixel extent
into `PreviewStageSink`; stages from the app are sampled at screen resolution
while headless callers and tests still receive one exact cell per region.
`PreviewStage` keeps the world width and height for navigation, wrap and
labels, and maps a canonical region through `cellAt`.

The measurement table now reports river-index buckets, entries and bytes,
survey-batch count and the largest published stage. The 128² pocket run
produced the same sites, lake/delta/feature counts and 203,951 spans as step 3,
so the storage changes did not alter generated geography.

**Run conditions.** AMD Ryzen 7 3700X (8C/16T), 28 GiB RAM, Linux,
clang++, `RelWithDebInfo` (`-O2 -g -DNDEBUG`, not a pristine `Release`),
synthetic test assets for the generator-only benchmarks. GPU memory is not
included.

**Generator-only memory and time** (`preview_baseline`, same seed 90 for the
two larger sizes; step 1 values from the corresponding table above):

| World | Step 1 peak RSS | Step 4 peak RSS | Change | Step 1 time | Step 4 time |
| --- | ---: | ---: | ---: | ---: | ---: |
| 128² seed `2296655828246361127` | 174,668 KiB (0.167 GiB) | **145,376 KiB (148,865,024 B, 0.139 GiB)** | −16.8% | 8.26 s | 8.57 s |
| 512² seed 90 | 1,368,348 KiB (1.305 GiB) | **666,548 KiB (682,545,152 B, 0.636 GiB)** | −51.3% | 82.79 s | 85.71 s |
| 1024² seed 90 | 4,939,632 KiB (4.711 GiB) | **1,868,616 KiB (1,913,462,784 B, 1.782 GiB)** | −62.2% | 311.66 s | 386.87 s |

At 512² the completed world owned **419.7 MiB** (step 1 hydrology alone owned
921.6 MiB) and the river index was **173.0 MB**; step 1 did not isolate that
owner separately. At 1024² the completed world owned **1,632.0 MiB** and the
river index was **738.5 MB**. Peak process memory stayed under the 3 GB
working ceiling at 512² and 1024². The 1024² time is slower than the step 1
run; that seed performs three full hydrology rebuilds, which step 5 addresses,
and step 1 did not record the rebuild count for this generator-only run.

The dense-array reductions alone save about 160 MiB (168 MB) at 2048² from
`Region` (104 → 64 bytes) and about 32 MiB from the packed hydrology
ground/region arrays. The river index is now the largest non-span allocation,
so step 5's river thinning and step 6's atlas work remain the levers for the
2048² working set.

**2048², seed `6497486282703712928`** (the reported large-world case):
generation took **681.31 s** and peaked at **4,209,780 KiB
(4,310,814,720 bytes, 4.015 GiB)**. The completed world owned **3,411.5 MiB**;
the river index alone was **1,460.2 MB**, and the three hydrology builds held
**11.4 million** query buckets and **844.9 million** entries in total. This is
a reduction from the maintainer's roughly 13 GB / 40 min observation, but it
is still **1,310,814,720 bytes (1.22 GiB) over the 3,000,000,000-byte
ceiling** and **381.3 s over the 300 s target** (the 60 s stretch goal remains
separate). The remaining excess is the fine river span/index working set, not
the dense region arrays or stage snapshots; step 5 is the next lever.

**Automated verification.** `RelWithDebInfo`, clang++, same machine and
synthetic asset set as step 1; no display or GPU is exposed to this session,
so the app was not driven.

```bash
cmake --build build --target app world_logic_tests preview_baseline --parallel 8
ctest --test-dir build \
    -R 'preview|dimension_|hydrology|river|lake|depression|start_tile|save' \
    --output-on-failure --no-tests=error
ANYM_MEASURE=1 ./build/tests/preview_baseline 2296655828246361127 128 128
ANYM_MEASURE=1 ./build/tests/preview_baseline 90 512 512
ANYM_MEASURE=1 ./build/tests/preview_baseline 90 1024 1024
ANYM_MEASURE=1 ./build/tests/preview_baseline 6497486282703712928 2048 2048
```

All **171** focused cases passed. New coverage:
`preview_stage_screen_bounded_summary_keeps_world_coordinates` checks that a
bounded stage keeps the exact world dimensions, publishes only its sampled
grid, and maps every sample back to the canonical region it was copied from.
`save.world_map_roundtrip` now exercises the sparse entity map. Static
assertions pin `Region` at 64 bytes or less, `Ground` and `RegionWater` at 16
bytes or less, and `Span` at 24 bytes or less.

**Outstanding.** This run covers the generator-only process, not the full app
base or GPU allocations. Regeneration with the previous world retained was not
driven in the app; the previous world remains a full owner until the new result
arrives, so its cost must be added to these peaks. The 2048² result and the
remaining gap to 3 GB are recorded above; the device Back/resize and
first-click checks remain step 10 evidence.

## 5. Generate major river systems, preserve lakes and dry depressions

Implement this as a new generator version for new worlds. Trace `generateRivers`, `buildOcean`, `buildBasins`, `prepareLakes`, `buildRiverBeds` and `buildReaches` together. The existing coarse flow caps accumulation at 50 and uses a low source threshold. Increasing that threshold alone can erase feeders and leave short isolated channels. Lake preparation already uses up to 12 workers, while salt-pan decisions can force whole-hydrology rebuilds.

1. Prototype a compact drainage graph at region scale. Give connected catchments consistent receivers, spill elevations and stable tie breaks for flats/seams. Reuse the current basin/spill results where practical. Routing may need a *filled* elevation field to find outlets. Keep original ground elevations and closed-basin identities for lake and dry-depression classification. Route and accumulate catchment area/runoff once per graph edge. Use enough range to distinguish large systems.
2. Select major systems by catchment size, inland path length and distinct tributaries. Retain their connected tributary subtrees with a lower order/length threshold for branches that feed a major trunk. Strongly thin short independent outlets in the same humid area through catchment ranking and spatial spacing. Preserve outlets of genuine draining lakes, confluences and deltas at qualifying mouths. Store a shared reach once between junctions, even when several headwaters reach it.
3. Build fine channel profiles for retained reaches. Survey lake footprints and ocean connections in bounded batches. Parallelize independent catchments or profile sections with resolved boundary levels, then merge deterministically. Treat shared receivers, lakes and downstream stages as dependencies. Count full hydrology builds. Resolve landmark conflicts against stable water inputs or invalidate only the affected catchments and downstream connections. Verify spill changes before reusing cached water. If the stretch target requires simpler carving or lower-profile resolution, compare it on the same walkable river and lake fixtures.
4. Establish quality baselines on several fixed seeds and sizes. Define a *major system* once using connected trunk length and tributary count, then use that definition before and after. Report major-system count, longest connected trunk, branch-order distribution, proportion of river length in major systems, short isolated outlets per humid land area, actual lake count/area and surviving dry depressions. Count distinct bodies and reaches rather than flagged cells. The desired result increases well-branched long systems and removes most short isolated rivers in humid clusters. Preserve a comparable lake population over the seed set.

**Verify:** Follow a headwater through tributary junctions to its real receiver at tile level. Include a lake with an outlet, a closed lake, a dry lowland, a delta and a river crossing a world seam. Check continuous water stages, bank containment and downstream flow. Compare outputs for one and many workers. Load an older save with and without its optional river-profile cache and verify its established water geometry. Test new-version generation, save, reload, terrain LOD and chunk agreement. Report time and peak memory for the entire hydrology phase including retries.

### Step 5 implementation (2026-12-04)

Generator 54 builds a region-scale drainage forest before placing landmarks.
A priority flood starts at polar-connected sea candidates, ranks flats and
spill saddles with stable ties, and leaves the original elevation available to
the basin and ocean surveys. Each land edge contributes its region count and
runoff once. The outlet score uses catchment area, inland length and tributary
count. Small independent outlets compete for space, with wider spacing on
humid shores. Tributaries have a lower cutoff than trunks, and the feeder
cutoff increases with world size. Worlds wider or taller than 512 regions
admit whole ranked networks within a shared budget of 65,536 coarse edges.

Saved routes own each downstream segment once. The dominant branch continues
through its junctions and each feeder stops at the trunk. Profile workers
sample terrain in bounded batches. The merge resolves junction stages, lake
outlets and ocean contacts in saved downstream-first order. The existing
surveyed lake masks and carved spans still supply preview, LOD and chunks.
Delta eligibility comes from stable saved mouth discharge and the refined sea
contact. Reopening an older map uses its saved routes and version-specific
profile rules, including when its optional profile cache is missing.

Lake surveys publish in stable basin order within a bounded memory budget.
Inlet shelves reuse their terrain samplers. Salt crust on newly classified dry
depressions follows the existing ground, so adding it can reuse the final
water surveys. Removal of cliffs or clustered salt relief can change a spill
saddle and still triggers a fresh hydrology build.

The quality benchmark measures distinct published reaches and their actual
receivers. A major system has a continuous trunk of at least 1,536 m and at
least two tributaries. Trunk distance follows the receiver from the junction.
Short isolated humid systems reach a sea or lake within 1,024 m, have no
tributary, and start in a region with humidity of at least 0.55. Dry depressions
count as wrapped connected components. Lake coverage comes from the surveyed
masks, excluding coastal basins that resolve to sea.

Native coarse drainage comparison for pocket seed 2296655828246361127
(128 × 128 pixels per panel, v53 left, v54 right).
[Drainage comparison](../../screenshots/preview-refinement-step5-drainage.png)

| Seed and size | Major systems | Longest trunk | Length in major systems | Short isolated humid outlets | Actual lakes and wet tiles | Dry components |
| --- | ---: | ---: | ---: | ---: | --- | ---: |
| 2296655828246361127, 128² | 0 → 4 | 1.37 → 2.25 km | 0 → 11.4% | 149 → 25 per 3,068 humid regions | 69 → 70; 2,957,410 → 2,973,090 tiles | 10 → 6 |
| 17382393559150061498, 128² | 0 → 3 | 1.28 → 2.54 km | 0 → 9.2% | 126 → 16 per 3,331 humid regions | 85 → 89; 2,871,343 → 3,049,698 tiles | 3 → 10 |
| 90, 512² | 319 → 328 | 5.29 → 10.21 km | 24.3 → 29.1% | 1,107 → 103 per 39,830 humid regions | 997 → 1,008; 32,194,800 → 33,157,741 tiles | 154 → 1,079 |

| Seed and size | Reaches by order 1 / 2 / 3 | Lake outlet reaches | Closed lakes |
| --- | --- | ---: | ---: |
| 2296655828246361127, 128² | 438 / 27 / 0 → 225 / 21 / 0 | 9 → 27 | 15 → 16 |
| 17382393559150061498, 128² | 395 / 28 / 0 → 291 / 27 / 1 | 13 → 30 | 21 → 23 |
| 90, 512² | 9,262 / 1,019 / 32 → 7,140 / 794 / 25 | 149 → 338 | 125 → 128 |

Generator-only, AMD Ryzen 7 3700X, clang 22.1.8, RelWithDebInfo, synthetic
assets. Hydrology measurements include retries. The runs shared the host with
other validation work, so timing varies with contention.

| Seed and size | Generation wall time | Hydrology wall time | Hydrology builds | Process peak RSS, v53 → v54 |
| --- | ---: | ---: | ---: | --- |
| 2296655828246361127, 128² | 11.78 → 10.89 s | 10.78 → 9.53 s | 1 → 1 | 144,879,616 → 134,217,728 B (0.135 → 0.125 GiB) |
| 17382393559150061498, 128² | 32.01 → 28.88 s | 31.43 → 27.35 s | 3 → 2 | 159,440,896 → 157,114,368 B (0.148 → 0.146 GiB) |
| 90, 512² | 105.50 → 65.52 s | 100.33 → 56.70 s | 3 → 2 | 680,902,656 → 688,418,816 B (0.634 → 0.641 GiB) |

The 2048² reproduction seed 6497486282703712928 took **251.48 s** and
peaked at **1,816,371,200 B (1.692 GiB)**, compared with the step 4 baseline
of 681.31 s and 4,310,814,720 B (4.015 GiB). Hydrology took 222.76 s over
two builds, with 141.91 s surveying basins and 16.02 s building profiles.
Peak RSS through the end of hydrology was 977.1 MiB. The final water
relabel took 20.55 s. The graph used 65,527 of the 65,536 available edges,
and the two builds published 13,902,220 spans in total.

```bash
cmake --build build --target app world_logic_tests preview_baseline --parallel 8
ctest --test-dir build -j 2 \
    -R 'preview|dimension_|hydrology|river|lake|depression|start_tile|save|landform_|vegetation_flags_natural|generation_|lod_' \
    --output-on-failure --no-tests=error
ANYM_MEASURE=1 ANYM_DRAINAGE_METRICS=1 ./build/tests/preview_baseline 2296655828246361127 128 128
ANYM_MEASURE=1 ANYM_DRAINAGE_METRICS=1 ./build/tests/preview_baseline 17382393559150061498 128 128
ANYM_MEASURE=1 ANYM_DRAINAGE_METRICS=1 ./build/tests/preview_baseline 90 512 512
ANYM_MEASURE=1 ./build/tests/preview_baseline 6497486282703712928 2048 2048
```

All 258 focused tests passed in the final run. New coverage follows a
tributary across a wrapped trunk to the sea, checks wet columns and bank
heights, and verifies a generated lake outlet against terrain LOD and chunk
voxels. The generated fixture also checks a closed lake and rebuilds its
profiles with and without the save cache. Fixtures compare one and four
workers and cover v53 cache restore and fallback. A v53 fixture's encoded
profile matched the archived v53 build byte for byte. An earlier parallel test
run hit a region-unloading failure also reproduced with the v53 test link.

Full-app RSS, GPU allocation, first atlas click and the in-game river
walkthrough remain step 10 measurements. The 251.48 s result covers the
generator with synthetic assets.

### Wider, sparser rivers (generator 55)

Outlets are ranked before their feeders. Each proposed course checks a
wrapped corridor for repeated downstream stretches beside selected channels.
Close approaches are allowed at junctions. Wider worlds budget up to 18,000
retained coarse edges and reserve part of that budget for feeders. Unmapped
drainage still contributes runoff to its selected receiving course.

Runoff drives a 128 m maximum wetted width. The terrain, spatial index and
preview strokes use the same channel widths. At a qualifying sea mouth, the
trunk ends at a fork and the distributaries enter verified sea tiles at
evenly spaced positions across the incoming width. Save caches encode the
64 m radius in the existing profile byte. Versions through 54 continue to
use their original width and delta rules.

Continental generation screens dry relief against candidate shorelines and
river corridors before detailed surveys. It surveys coastal, larger and
river-adjacent lakes eagerly, and resolves small upland lakes when inspected on
the closer maps or in gameplay. Those lakes keep the same exact flood-fill
rules. A first wet tile answers the regional ocean presence check, while
detailed water queries still ask for the complete footprint.

For seed 6497486282703712928 at 2048 × 2048, the synthetic-asset
RelWithDebInfo generator benchmark on the Ryzen 7 3700X took **49.39 s** in
version 55, down from **251.48 s** in version 54. Peak RSS fell from
1,816,371,200 to **1,508,151,296 bytes (1.405 GiB)**. The world generated
303 coarse courses and 1,214,889 fine spans, reached 128 m maximum river
width, and completed one detailed hydrology build. Lake surveys took 20.88 s,
and water relabeling took 9.99 s. The atlas deferred 8,783 upland lake
surveys. These are generator-only timings.

The app built and all 200 focused CTest cases passed, including 128 m
channel carving, equally spaced sea outlets, wide profile cache replay and
on-demand lake refinement.

```bash
cmake --build build --target app world_logic_tests preview_baseline --parallel 8
ANYM_MEASURE=1 ./build/tests/preview_baseline 6497486282703712928 2048 2048
```

## 6. Make the world atlas legible at pocket and planetary scales

- For longer sides **above 512**, use the reduced terrain, water coverage and coastline summaries. Skip fine atlas shoreline probes at all viewport sizes. Keep lower-cost, screen-resolution coast outlines. At **512 or below**, allocate the available detail to *boundaries*: compare neighboring classifications, include known coast/lake regions even if one screen pixel sits wholly within one region, and sample the shoreline across the entire frame. The current scan-order allowance of 4,096 eligible pixels can miss these on an enlarged pocket map. Use the real terrain/water mask to place and antialias the land edge. Keep antialiasing local to the stroke.
- Draw provisional relief and waters with continuous coverage at frame resolution so the player also sees a coherent pocket world during generation. For ranges, group supported ridge maxima into readable chains. Exaggerate icon size in screen pixels, use a consistent lit/shadow face and thin less important peaks when symbols would crowd a coast. Volcanoes get a recognizable rim or caldera attached to their actual site. Use snow consistently with step 7. Run these passes from worker-published data.

**Verify:** Capture provisional and finished 128² frames at native size. Zoom the capture for diagnosis and check that the visible tile/region lattice disappears from coasts, interior material boundaries and water-depth bands. Compare several coast/island samples with gameplay. At 512 × 512 and 528 × 512 count fine atlas probes (eligible in the former, zero in the latter). Open the same coast in views 2 and 3 on both sizes and check local bank shape. On 2048², ranges and volcanoes should be identifiable at normal viewing distance.

### Step 6 implementation (2026-12-04)

`preview_raster::atlasDetail` now owns the fitted-atlas budget from the world
size. Worlds whose longer side is 512 regions or less interpolate a continuous
surface from the reduced cells; worlds above 512 keep the area-weighted
summary and request no exact shoreline samples. The old fixed 4,096-pixel
scan-order allowance is gone. A finished 512 x 512 atlas receives a
`pixelWidth x pixelHeight` budget, while 528 x 512 receives zero.

The small-world surface is a bilinear field of the reduced land palette,
snow, water coverage and seabed depth. The land side of a wet cell is filled
from its nearest dry cell, so a bank blends into the biome instead of exposing
a soil/beach fringe. A coast band comes from neighbouring water
classifications plus the known lake, oasis, swamp, marsh and beach features.
Every pixel in that band is refined against the real `tileAt` terrain mask
with the existing 3 x 3 samples, across the whole frame instead of only the
first eligible rows. Known lake regions without a ready exact footprint still
preserve their published water. Provisional generation stages use the same
continuous surface but skip exact probes, so a pocket world reads coherently
while hydrology is still running. All atlas work stays in the existing worker;
only upload and draw touch the render thread.

Atlas symbols now keep a screen-space floor at planetary scale. Peaks are at
least 4.2 px, are spaced 5-12 px apart, and connect to nearby supported ridge
maxima with repeated lit/shadow strokes when their gap is short. Volcanoes use
an 11 x 6 px minimum cone, keep the generated summit as their base anchor, and
retain the rim/caldera mark and snow cap. Both stay attached to their real
generated sites rather than a viewport-relative stamp.

**Automated verification.** `RelWithDebInfo`, clang++, AMD Ryzen 7 3700X,
same synthetic-asset and headless environment as step 5. The app built, but
this session has no display or GPU, so native captures and the 2048² visual
check remain manual.

```bash
cmake --build build --target world_logic_tests app --parallel 8
ctest --test-dir build -j 2 \
    -R 'preview|dimension_|hydrology|river|lake|depression|start_tile|save|landform_|vegetation_flags_natural|generation_|lod_' \
    --output-on-failure --no-tests=error
ANYM_MEASURE=1 ./build/tests/world_logic_tests \
    preview_atlas_refines_coastal_regions_across_the_frame
```

All **264** focused cases passed. New coverage:

| Case | Coverage |
| --- | --- |
| `preview_atlas_detail_policy_switches_at_512` | 128² and 512² smooth and refine; 528 x 512 and 512 x 528 request zero probes; provisional stages smooth without probes |
| `preview_atlas_refines_coastal_regions_across_the_frame` | A reduced water column whose exact mask is dry is removed through the full 512-pixel height; 163,840 pixels and 1,474,560 exact samples, including both sides of the wrapped seam and the lower edge, rather than stopping at 4,096 pixels |
| `preview_atlas_smooths_pocket_material_boundaries_without_lattice` | A grass/forest boundary steps by more than 20 green levels in the flat pass but less than 8 with smoothing; four identical regions leave no cross-shaped seam |
| `preview_atlas_keeps_planetary_volcano_icons_visible` | A real volcano owner on a 512² world projected to a fraction of a pixel still draws a land-anchored mark with its centroid on the generated summit |

**Outstanding.** Capture the provisional and finished 128² and 512² atlases at
native size, compare several coasts and islands with views 2 and 3 and with
gameplay, and confirm a 2048² atlas at normal viewing distance. GPU allocation
and full-app memory remain step 10 evidence.

## 7. Render the two closer maps from the actual surface

Start with a small vertical slice: capture a volcanic rim or crater, a grass-to-bare-soil transition and a snowy site in the current map and gameplay. Render those same footprints with the new sampler before tuning the global palette.

- Replace the land color from `classifySurface(PreviewCell)` and the regional palette blur in the detailed raster path. Build a batched, world-anchored sample tile carrying exterior ground height, top material, generated cover type/density/tint, resolved water/depth, ice, and starting-day settled snow. Use the inputs behind `TerrainSampler` and `SurfaceSampler` with worker-local reusable sampling state and bounded shared immutable inputs. Capture terrain halos for slopes and lines. Cache samples across adjacent tiles and refinement levels, with independent budgets for samples and pixels.
- Color exposed ground from its actual soil, rock, salt, ash or other top material. A small material palette baked from shipped albedo colors can provide consistent cel-shaded swatches. Apply the actual cover tint and density only where cover exists. Sample an uncovered crater floor, dead zone or burned patch beside covered ground of the same soil type. The underlying soil should remain recognizable across the transition. Draw snow from initial snow depth/coverage at the starting day, ranging from bare gaps through discontinuous thin white patches to continuous white with subtle shadow in deep snow. Distinguish land snow, sea ice over water and ice sheet edges. Test cold low ground and bare high rock to catch height- or temperature-only coloring.
- Construct elevation contours from continuous world-space heights on a shared lattice. Pick an interval by view scale and projected spacing, with stable levels and a shared tile halo. Merge connected segments, suppress visually insignificant relief on flat ground, and antialias the line at display resolution. Use stronger edges at changes in slope, cliff lips, crater rims and ravine walls. Remove peak/volcano stamps from both overhead views. When a narrow feature falls between regular probes, refine its projected footprint using the generator's actual bounds or cross-section.
- Draw landforms from their generated shape and material. Use the checks below as visual examples. Establish an unflagged control beside the feature as well as a seeded natural example. A whole region carrying a feature flag is insufficient evidence of its occupied area.

| Feature | What should be readable from above |
| --- | --- |
| Cliff, ravine | Break of slope at the lip, steep face or cut, and the lower floor along the real course |
| Plateau, crater | Broad top and escarpment for the plateau. Closed rim, depression and exposed floor for the crater |
| Salt flats, badlands | Pale low pan with its irregular margin. Banded exposed substrate and incised channels on badland slopes |
| Volcano | Actual apron, flanks, rim, summit bowl and exposed vent/lava where present |
| Marsh, swamp, floodplain, oasis and other surface features | Water/land mosaic, canopy openings, banks and cover at their real locations. Use the terrain-v1 fixtures to cover the remaining generated families |

**Verify:** Compare elevation transects, material IDs, cover and snow depth against gameplay samples across region and tile seams. Require identical contours along adjacent cached raster tiles and after a full wrapped pan. At native scale compare map and gameplay crops for each row. A flat uniform fixture spanning four regions should show no cross-shaped boundary at their junction. Preserve real sharp material or landform edges. Remove the square region hover wash from the map in favor of unobtrusive point feedback while preserving the existing hover information and exact pin.

### Step 7 implementation (2026-12-04)

The regional and site maps read exterior columns from the terrain and surface
samplers. They use albedo swatches averaged from the shipped textures, the
generated cover and its tint, the resolved waterline and ice, and the same
dated snow baseline as the game. Cliffs, ravines, summits and channels get
extra column probes where the generator's bounds intersect the sampling
lattice. Elevation lines use continuous world-space heights and a shared
halo. Closely spaced lines fade on steep faces, where slope shading and lip
ink carry the shape. The atlas keeps its illustrated peaks and volcanoes.
Hover uses a small pointer mark and the site retains its exact tile pin.

Keep the region grid out of the artwork. Sample across region and raster tile
boundaries and preserve sharp edges where the generated terrain or material
actually changes. On the small atlas, shoreline probes adjust the continuous
land and water blend. Where hydrology has no published footprint for a
sample, use the coarse coverage there. The fine-pass limit remains a longest
side of 512 regions.

Both detailed views build rasters on their workers. Each worker reuses
canonical column samples and both share bounded immutable terrain inputs.
The sample and image budgets are independent. The site keeps the same
progressive image levels and supports cancelling an obsolete raster.

**Verification.** RelWithDebInfo, clang++, AMD Ryzen 7 3700X. Headless
comparisons cover starting snow, material and cover IDs against generated
columns spanning a region seam, a narrow channel between regular probes,
identical contours across adjacent rasters and a full wrapped pan, and a
flat four-region junction. The atlas regression checks that an unavailable
shoreline mask preserves the provisional paint and wet coverage.

The screenshot seed `8836111236295749197` at 128 × 128 was rendered in the
headless rasterizer with shipped generation definitions and albedo swatches.
The 896 × 896 provisional and finished atlases kept smooth coasts. The
384 × 384 site crops included the volcano at (15, 18), cliff at (115, 103),
ravine at (101, 45), plateau at (108, 77), crater at (22, 13), salt pan at
(110, 91), marsh at (98, 48), swamp at (96, 50), floodplain at (12, 8), oasis
at (116, 76), and polar snow at (2, 127). Existing terrain fixtures exercise
badlands and the other bounded profiles.

The app built and all 311 selected cases passed in the serial CTest run.
The parallel run exposed a timing-sensitive region-unload assertion that
passed in isolation and in the serial suite.

```bash
cmake --build build --target world_logic_tests app --parallel 8
ctest --test-dir build -j 1 \
    -R 'preview|dimension_|landform_|volcano|surface_ice|snow_|ground_cover|hydrology|river|lake|depression|start_tile|save|lod_' \
    --output-on-failure --no-tests=error
```

**Device verification pending.** This session has no available game display.
Use the same seed and size to compare the generation stages, drill into the
listed footprints, and enter gameplay on the exact pin for side-by-side
captures. Check hover, Back and wrapped panning with the pointer.

### Preview artwork follow-up

The atlas uses elevation, moisture and shaded relief to tint the ground.
The small atlas draws a narrower bank transition over the continuous coast
field and keeps the hydrology refinement policy from step 6. Mountains and
volcanoes have curved profiles and lit and shaded flanks. The atlas omits
sea-ice hatching and tints land ice through the terrain palette.

The closer maps soften isolated changes in cover, material, snow and water
depth with a world-aligned sampling halo. Water and land keep their own
colors across the bank. The site keeps contours at column scale and fades
their ink on gentle and crowded slopes; the stronger lines follow breaks in
grade. The regional view replaces that linework with filled elevation tones
and soft hill shading, so grass, soil, sand and snow blend across regions.
Open water keeps one tone, and verified rivers keep a light stroke.

Ordinary trees in all three views use the species billboard mesh, leaf palette
and cutout textures from gameplay. Massive landmarks use the reduced
limb-and-crown shapes from step 8 instead of one generic billboard. The atlas
selects a sparse set of ordinary trees at generated anchors and caps landmark
symbols at atlas scale. The regional and site workers use starting-day tree
placements from visible regions. They reuse the species art and retain
crossing crowns when clipping raster tiles. The site reuses the atlas spatial
indexes directly.

Headless renders of seed `8836111236295749197` at 128 × 128 use the
shipped billboard images and tree palettes. The atlas uses a 896 × 896
raster. The regional and site captures around forest region (76, 42) show
the same generated trees at the two scales. Regional captures at the forest,
cliff (115, 103), volcano (15, 18), oasis (116, 76) and polar snow sites use
a 480 × 480 raster at 24 logical pixels per region. The provisional and
finished 896 × 896 atlases keep the same smooth coasts. All 729 CTest cases
passed serially, including checks for continuous billboard clipping, atlas
relief without sea-ice markings, available and missing shoreline probes, and
a regional palette that ignores column-scale material swatches. The game
display was unavailable in this session.

The regional overview combines a continuous world-space moisture and
temperature field with broad elevation shading. Grass, soil, sand and snow
use filled elevation tones. Individual soil layers, cover gaps and snow
retention at the column scale belong to the site map. Narrow generated
channels, shorelines and lava still use fine column samples. The raster
combines coarse and fine water coverage before painting each bank, with a
subtle stroke along verified river paths. The regional water surface keeps
a uniform color away from ice and shorelines.

## 8. Draw recognizable elder and large trees

Carry species, deterministic shape identity, orientation, scale and anchor through the landmark index. The current atlas mark retains only location and extent. The game already represents major wood segments and foliage clusters in `TreeSkeleton`. Use those or an equivalent reduced projection from the same generated shape. Bound cost by visible features and projected size.

- **Atlas:** bake an original, species-representative angled silhouette from major limbs and crown masses. At the world anchor keep the landmark legible among ordinary forest symbols. Use tint and snow treatment appropriate to the site.
- **Regional/site:** project the actual rotated tree footprint from above. Draw the wood outline and visible limbs, green foliage masses and the gaps between them. Resolve overlapping wood/leaf heights so the crown covers limbs beneath it. Index by crown/wood bounds so a tree rooted outside the view can extend into it. Reuse geometry across the two closer views and clip at seams. A simplified outline of a huge tree is sufficient at regional scale. Avoid voxelizing the entire tree or constructing every tree in the world for the atlas.

**Verify:** Compare an elder and a different large species against angled gameplay silhouettes and top-down projections. Test a rotated specimen, a crown crossing a region/world seam, and a footprint containing a genuine canopy gap. Check occupied bounds and green/wood areas at the same site in both closer views. Replace existing tests that require all landmark trees to share one generic symbol.

### Step 8 implementation (2026-12-04)

`preview_symbols::LandmarkTree` now carries the site's species, stable site
hash identity, variant, quarter-turn rotation, reduced shape index, footprint
radius and height. `preview_symbols::LandmarkShape` stores a species shape's
major limbs and foliage masses in metres from the anchor. The atlas worker
builds the shapes from `TreeSkeleton` through `preview_trees`, so the closer
views reuse the same geometry without rebuilding or voxelizing a tree.

The reduced shape keeps the real trunk and limbs, drops roots and twigs, and
keeps the generated crown clumps that survive maturity. It is bounded to 192
limbs and 16,384 detailed crowns; a 24 × 24 merge produces the compact canopy
masses used by the atlas silhouette. The site hash chooses one of four variants
and four quarter turns through the same `TreeSpeciesTable::variant` cache
gameplay uses, which keeps a rotated specimen deterministic while bounding the
atlas to at most 16 built shapes per massive species. The site's crown/wood
radius feeds `LandmarkIndex`, so a tree rooted outside the visible rectangle
still reaches into it.

The fitted atlas draws each shape as an angled silhouette with the appropriate
site tint and snow. It keeps landmarks at least 14 and at most 30 screen pixels
wide. The projection applies a 1.6 vertical exaggeration so a wide elder reads
as a tree rather than a flat clamped mark; the same factor keeps the wrapped
copy on both sides of a seam at the same height. The regional and
site maps draw only the actual rotated wood from above. Leaves are not
walkable blocks, so they are not painted over the ground the player will visit;
this also removes the rows of tree-sized green blobs that a huge crown produced
when it filled the site frame. No ground-shadow ellipse is baked under a
landmark; the game's sunlight pass owns shadows. Ordinary billboards are drawn
first, so the larger landmark wood stays on top. A landmark base in water still
suppresses the symbol, but its limbs may overhang a bank or a river.

**Automated verification.** `RelWithDebInfo`, clang++, AMD Ryzen 7 3700X,
same synthetic-asset and headless environment as step 7. The app builds, but
this session has no display or GPU, so the elder/redwood gameplay comparison
and native captures remain manual.

```bash
cmake --build build --target world_logic_tests app --parallel 8
ctest --test-dir build -j 1 \
    -R 'preview|dimension_|landform_|volcano|surface_ice|snow_|ground_cover|hydrology|river|lake|depression|start_tile|save|lod_' \
    --output-on-failure --no-tests=error
```

All **316** focused cases passed in the serial run. New coverage:

| Case | Coverage |
| --- | --- |
| `preview_landmark_symbols_carry_species_shape_and_rotation` | Ships the elder and redwood definitions; the same elder variant at quarter turns 1 and 3 gets distinct shapes, identity and rotation; both shapes retain limbs and the merged 24 × 24 atlas crown masses; the elder footprint and height stay an order of magnitude above the redwood |
| `preview_landmark_footprints_show_wood_not_leaves_and_seam_copies` | The overhead footprint shows the wood branch while the terrain under both leaf masses and the gap between them keeps the ground colour; the atlas renders the same shape as an angled silhouette; a landmark at the X seam also draws its wrapped copy at the far edge |

**Outstanding.** Capture an elder and a redwood in the Release game from an
angled gameplay view, the atlas and both closer maps. The atlas should show the
angled species silhouette; the closer maps should show only the wood, with the
ground and ordinary trees visible beneath and around the crown, and the landmark
wood above the smaller trees. Include a seam-crossing landmark. No native
comparison has been made in this headless session. GPU allocation and the
full-app atlas timing with the new shapes remain step 10 evidence.

### Step 8.5 implementation (2026-12-04)

The illustrated atlas now draws three missing climates without adding any new
map icon. Depressions stay lowland: they are never marked with a symbol, a
peak-like stamp or a ring glyph, because a raised mark would read as relief that
rises instead of falling. They are expressed only through terrain colour and
shading.

`illustratedLand` gives a dry depression a darker brown floor than the tan of
desert country, suppresses most of its grass and strengthens relief shading in
brown tones. Brown basin paint and dry-basin bank ink apply only when the
cell's land type is `DEPRESSION`; below-sea lake banks classified as `SHORE`
or another elevation land type keep their ordinary terrain palette, while
actual water is drawn over its wet footprint. Snow now comes from annual
temperature alone
(`smoothstep(3 °C, −10 °C)`), so cold lowlands and dry country are covered
rather than requiring the old elevation and humidity thresholds. Snow and land
ice share a white cover, and the relief tone is mixed after the cover so
ridges, rims and contours remain visible through it. The `ICE_SHEET` flag
adds permanent white cover independent of temperature. A `GLACIER` flag marks
the region that owns a curved ridge or solid mound. The regional map shades
the actual ice footprint blue, with darker sides and pale snow caps. The
surrounding land and water keep their usual colours.

A cold region may carry both `SEA_ICE` and `ICE_SHEET`. The region-level ice
sheet wins, so the white cover is never suppressed by the sea-ice flag and the
green land palette does not return. Water under a land ice sheet is painted as
the ice surface instead of blue, other cold water freezes to a pale lid as its
temperature passes below 0 °C, and rivers or tree marks anchored on ice or
frozen water are suppressed. This closes the thin sea-ice gaps and open-water
lakes that previously appeared as blue or green holes inside an ice sheet.

On atlases whose longer side is 512 regions or less, the smooth surface carries
one `depression` and one `cover` value per paint cell. The pixel pass
bilinearly interpolates both. Depression pixels are hill-shaded from the
interpolated ground height with the same right-hand light as the atlas peaks,
and a 12 m contour interval exposes the shallow terraces; the brown floor and
the inverted slope read as ground that falls away. Snow and ice use the same
bilinear land field as every other material, so their borders interpolate
smoothly instead of ending on a region square. Snow contours use a cool ink
rather than a green terrain line. The reduced path above 512 regions uses the
same palette per region and therefore carries the same colours at planetary
scale.

**Verification.** RelWithDebInfo, clang++, AMD Ryzen 7 3700X. This session has
no game display, so the synthetic atlases were rendered headlessly and the
device comparison remains manual.

```bash
cmake --build build --target world_logic_tests app --parallel 8
ctest --test-dir build -j 2 \
    -R 'preview|hydrology|river|lake|depression' \
    --output-on-failure --no-tests=error
```

All **139** focused cases passed, including three new atlas cases:

| Case | Coverage |
| --- | --- |
| `preview_atlas_derives_snow_from_temperature_alone` | A cold 0.30-height, 0.05-humidity lowland turns white; the same warm lowland stays bare; a warm 0.95-height peak also stays bare |
| `preview_atlas_marks_depressions_as_brown_lowland` | The basin centre is brown rather than desert tan, the surrounding grass stays green, and the floor carries more than 12 luminance levels of contour and slope variation without any symbol |
| `preview_atlas_ice_sheet_stays_white_and_interpolates` | A warm ice sheet is white from its stored feature even when the region also carries `SEA_ICE`; its wet cells and a crossing river stay white instead of blue, a nearby open lake stays blue, and no one-pixel luminance step at the border exceeds 24 across the interpolated surface |

**Outstanding.** Render a generated seed at native atlas size in the Release
game and compare the depression, snowfield and ice-sheet borders with the
regional and site views. GPU allocation and full-app atlas timing remain step
10 evidence.

## 9. Make panning immediate at the existing scale

Retain 24 logical pixels per region and the original drag mapping. Profile with the new material, contour and tree passes active. Today `ensureRegionalBase` synchronously rebuilds the backdrop each quarter-region and one regional worker builds detailed tiles. `drawRivers` walks the world's paths for each tile. Regional and site input preparation also share main-thread work.

- Translate already uploaded tiles immediately on drag. Reuse an overscanned, geographically aligned backdrop and schedule only newly exposed strips. Request indexed rivers, landforms and tree bounds for each visible area. Reuse terrain/cover samples across tile boundaries. Bound prefetch, uploads per frame, and worker scratch with step 4's memory budget.
- Prioritize the visible leading edge, then the prefetch ring. Deduplicate in-flight tiles. On reversal, reprioritize queued jobs, keep reusable completed tiles and drop obsolete results by source revision. Provide the site view's first image from already available data while exact samples arrive. Snapshot ownership must survive Back, resize and regeneration.

**Verify:** Replay the step 1 drag, reversal and diagonal seam crossing with cold and warm caches. Report p50/p95/p99 and worst frame time, pointer-to-map-motion latency, first visible detailed strip, cache bytes and bytes uploaded. Cached geography should move on the next presented frame. Check for blank strips, visible rectangular fallbacks, stale symbols and mismatched contour seams at native speed. Time Choose and first gameplay entry to detect work shifted out of generation.

### Step 9 implementation (2026-12-04)

The regional view still pans at 24 logical pixels per region. It translates
canonical textures immediately and fills newly exposed areas in the background.
The backdrop now uses eight texels per region and an overscanned tile ring.
One-texel gutters use the neighbouring geography so linear filtering agrees
at tile borders. The fitted atlas retains its terrain pixels before artwork
is applied. The closer views can use those pixels while their caches fill
without enlarging the atlas icons. The site view also reprojects regional
tiles already on screen while its starting-day materials, snow and tree
billboards arrive.

Two regional workers claim unique visible tiles before requesting the single
prefetch ring. Drag direction determines the order of queued tiles. Reversal
updates that order and keeps completed geography reusable. World-source
changes cancel and join workers before releasing the world. Regional landforms
come from the local terrain neighbourhood, and river strokes and landmark
crowns use the existing spatial indexes. The regional palette samples the same
heights, water, ice and lava and skips per-column material, ground cover and
snow calculations that only the site uses. Overlapping probes stay in bounded
worker caches.

The regional CPU image caches are capped at 48 MiB for detail and 4 MiB for
the backdrop. The render thread prioritizes visible uploads and limits each
regional frame to four uploads and 512 KiB, with room for one detail tile if
high DPI makes that tile larger. GPU copies are released on CPU eviction.
The fitted terrain layer adds up to 4 MiB of RGBA to both the published atlas
and its textures at the 1024-pixel cap.

Ordinary atlas tree placement uses four lanes at most and assembles their
results in the original patch order. Massive trees share the unrotated
generated skeleton for each species variant. Rotation takes place before
the existing crown reduction, so the silhouettes keep their orientation.
Only baked species sprites, marks and reduced shapes are kept for redraws.
Resizing cancels the obsolete raster without discarding the size-independent
symbol work. Choosing a new world reuses its placed landmarks when the
atlas has published them.

**Headless verification.** AMD Ryzen 7 3700X, clang++, RelWithDebInfo.
The app and both headless targets built, and all 322 focused CTest cases passed.
Coverage includes parallel tile claims, wrapped gutters, partial-tile seams,
atlas terrain before artwork, and matching regional and full surface geometry.

`preview_pan_baseline` uses shipped JSON definitions and CPU test assets.
The comparative atlas runs used the previous serial symbol builder and the
same 800-pixel request. Final atlas pixel hashes matched before and after.

| Seed and dimensions | Before | After | RGBA hash |
| --- | ---: | ---: | --- |
| 2296655828246361127, 128² | 9.49 s | 2.89 s | `b253ff0305272643` |
| 90, 512² | 10.74 s | 3.62 s | `f92f3dff56ea46fc` |

Ordinary tree placement took 2.30 s at 128² and 2.53 s at 512².
The 512² headless process used 367.7 MiB after the final atlas.
The 128² replay used an 800 × 700 panel and a 60 Hz simulated frame loop.
Frame CPU includes view planning, cache lookups and upload bookkeeping.
The old synchronous backdrop alone took 11.54 ms at p95 during the drag
and 12.25 ms at p95 across the seams for the same route, with a 13.48 ms
worst case.
Arriving-tile latency measures the first newly visible detail made available
at a replay tick. A cold diagonal move can outrun detailed tiles even with
the backdrop available.

| Route | Cache | Frame CPU p50 / p95 / p99 / max (ms) | Simulated frame gap p50 / p95 / p99 / max (ms) |
| --- | --- | --- | --- |
| Drag and reversal | Cold | 0.03 / 0.08 / 0.09 / 0.11 | 16.67 / 16.67 / 16.68 / 16.73 |
| Drag and reversal | Warm | 0.04 / 0.06 / 0.08 / 0.09 | 16.67 / 16.67 / 16.67 / 16.73 |
| Diagonal seam | Cold | 0.07 / 0.10 / 0.11 / 0.12 | 16.67 / 16.70 / 16.71 / 16.74 |
| Diagonal seam | Warm | 0.06 / 0.10 / 0.11 / 0.11 | 16.67 / 16.67 / 16.67 / 16.73 |

The first detailed tile arrived in 49 ms on entering regional view. During
the cold drag, newly visible detail arrived in 167 ms at p50 and 1.02 s
at worst. The warm routes displayed their first arriving detail within
0.10 ms of the replay tick. The CPU caches peaked at 23,003,136 bytes
for detail and 3,868,128 bytes for the backdrop. Modelled uploads peaked
at 294,912 bytes in one frame. The first sampled site image took 278 ms
and Choose CPU preparation took 1.35 ms using the nine prepared landmarks. Process RSS
was 121.5 MiB after the pocket atlas and reached 241.1 MiB during the
headless pan and site replay.

```bash
cmake --build build --target app world_logic_tests preview_pan_baseline --parallel 5
ctest --test-dir build -j 3 \
    -R 'preview|dimension_|landform_|volcano|surface_ice|snow_|ground_cover|hydrology|river|lake|depression|start_tile|save|lod_' \
    --output-on-failure --no-tests=error
ANYM_MEASURE=1 build/tests/preview_pan_baseline 2296655828246361127 128 128
ANYM_MEASURE=1 build/tests/preview_pan_baseline 90 512 512 atlas
```

**Outstanding.** The execution environment had no accessible display or GPU.
Verify pointer-to-present latency, visual transitions and seams at native
speed, actual GPU bytes submitted, Choose through first gameplay presentation,
and full-process memory on the large Release run in step 10.

### Regional loading order and elder-tree follow-up

Regional detail now uses 2 × 2 region tiles at the same display scale. The
tile containing the viewport centre starts first. Each outward ring starts
to the north and proceeds clockwise. Two workers build detail and the
render thread reveals newly uploaded visible tiles in that order. Panning
recentres the queue, drops unfinished work outside the visible and prefetch
tiles, and keeps completed tiles reusable. Backdrop and prefetch work still
follow the direction of travel. The detail cache is capped at 24 MiB and
1,024 entries. The regional upload budget is eight textures and 512 KiB per
frame, with the existing allowance for a single larger upload.

The atlas validates each landmark candidate with the same flared-trunk
footing probes used by gameplay tree generation. All three maps take their
landmark marks from those accepted sites. Atlas silhouettes retain a minimum
size at planetary scale. The closer views clip the reduced wood geometry
at the image boundary. Water pixels inside a tile and the position of the
trunk relative to that tile have no bearing on whether the limb is painted.
The artwork still uses reduced species shapes, and gameplay fits the full
tree to its terrain.

The app built and all 163 focused preview, tree, start-tile, wrapping and
dimension tests passed. The new regressions cover the clockwise ring across
a seam, a dry anchor with a submerged trunk edge, a distant atlas silhouette
and matching wood pixels across adjacent wet detail tiles.

On the same headless 128² replay, the centre tile arrived in 104 ms and
frame CPU stayed below 0.53 ms at p95. Newly visible detail during the cold
drag had a 1.02 s median and a 1.97 s worst case while the terrain backdrop
kept moving. Atlas generation after world delivery took 2.86 s and published
four valid landmarks from the nine placement candidates. Native presentation
was unavailable in the verification environment.

## 9.5. Show rivers filling during world generation

The maintainer currently sees about a minute of *Carving rivers and lakes* on a
2048 × 2048 world. Give the player five seconds to look at the world overview,
then show a fixed site close-up of a selected river in that world.
Over five seconds at 12 fps, blue water advances from its source to the end
of the visible channel. Visit another river if time permits. The finished,
tree-covered world atlas takes the screen as soon as it can be drawn.

### Implementation

1. **Capture a few real routes before the expensive work.** In
   `WorldGenerator::generate`, the Hydrology milestone follows Biomes.
   `generateRivers` has already placed accepted drainage paths in
   `world.rivers`, ordered from headwater to receiver. Use this barrier to
   supply clip inputs while lake surveys and detailed reach construction can
   still be ahead. Sample a small, fixed number of distinct eligible paths
   using a preview-only RNG seeded from the world seed. Start each crop at
   the first path point (integer coordinates denote region centres). Keep the
   connected downstream prefix up to its first exit from the crop, or its
   actual endpoint if sooner. Unwrap successive points using `WorldWrap`
   before clipping. Allow a margin around the source and room in the
   downstream direction. Skip degenerate paths and crops too short to show
   many distinct advances. Prefer long visible stretches and use local relief
   to break ties, so the player sees a real river rather than a flat plain.
   Cycle through the sample before repeating a river. These clips use the
   site surface so grass, soil and material colors are already legible. The
   later reach survey supplies the detailed banks on the finished map.

2. **Give the preview worker a bounded, owned input.** Extend the optional
   preview sink and `WorldGenTask` handoff with a separate payload tagged
   with the generation ID. For each chosen crop copy its route prefix,
   strengths, projection, seed and the bounded site-surface samples needed by
   the rasterizer, including a small halo. The ordinary stage image may
   already have been downsampled to screen size. Take the surface samples
   directly at the generator barrier. Release the generator to continue as
   soon as these small copies are handed off. Keep the payload independent of
   stage queue coalescing and of later hydrology rebuilds. Workers must own all inputs
   they read. Generation without a preview sink should incur no clip work.

3. **Bake all sixty images before showing the first.** Use the site view's
   most detailed surface palette for a single fixed rectangle. Keep the
   footprint deliberately tighter than the interactive site map: four
   regions on the longer side at up to 512 pixels, sampled at 16 points per
   region, so the player sees the grass cover overlay, bare soil and real
   material colors rather than the broad regional tiers. Fit the map panel's
   aspect ratio. Omit tree and shrub symbols; the ground cover remains part
   of the surface. Rasterize the terrain once per clip, suppressing river and
   lake water. Preserve any visible sea. Build the animated centreline from
   the coarse drainage points with symmetric Catmull-Rom tangents, the
   seeded meander and the runoff-driven width profile used by the finished
   wide-river map, so bends are round rather than a chain of visible
   region-centre angles. Paint a dark bank under the site-view water colour.
   Project the smooth channel once and record downstream distance along its
   centreline for the pixels covered by its stroke. Starting from the dry
   base, bake cumulative images at equal steps of the **visible path length**
   for all 60 frames. Interpolate cutoffs within long segments. Every
   previously filled pixel stays filled and terrain outside the stroke stays
   identical. Publish the sixty images together only after the last is
   complete; the player keeps the coherent overview until the detailed clip
   is ready.

4. **Overlap preparation and playback.** On receipt of Hydrology in
   `CreateWorldState`, keep showing the latest coherent world overview and
   begin preparing the first clip. Start the five-second grace period when
   the overview is visible during this stage. Switch only after both the
   grace period and the first complete clip are ready. Use a monotonic clock
   to display each image for one twelfth of a second while the UI keeps
   handling events. During playback one background worker can bake **one**
   successor. Keep one playing slot and one building-or-ready slot. At five
   seconds switch to the next complete clip, or hold the sixtieth image and
   poll on later UI updates. With no eligible river, keep the overview. Keep
   the fixed crop separate from player navigation, hover, pinning and Choose.
   A resize can fit the baked images into the new panel while preserving
   their aspect. Upload an image on a frame change on the render thread. At
   512² RGBA8 the two 60-image slots occupy roughly 120 MiB of CPU pixels.
   Account for inputs, base, scratch, upload copies and textures separately.
   Avoid regional streaming, prefetch, world-scale scans per clip and terrain
   sampling during playback.

5. **Give the finished atlas priority on every display frame.**
   The `world_gen.onFinished` handler in `CreateWorldState` publishes the
   world but leaves map input disabled. World delivery must still start the
   normal atlas build immediately. Keep
   polling and uploading it in `WorldPreview` underneath the clip, including
   after `generating` becomes false. Keep clip ownership independent of the
   source resets in `setStage` and `setWorld`. Neither the Final stage
   snapshot nor generator completion includes the finished atlas artwork.
   Use `uploadRaster`'s successful upload for the current full-world source
   and requested size as the handoff. In that draw, present the atlas, retire
   the animation and enable normal map input. This takes precedence over the
   grace period, a mid-clip timer or a slow successor. A fast world may show
   no clip at all. Preserve real stage/status updates and keep the menu's
   existing exit and recovery paths available throughout.

6. **Stop work with its owner.** Tie capture, baking and queued results to
   a per-run cancellation token. Signal it on menu exit, cancel, failure,
   replacement generation, final-atlas handoff and owner destruction. Check it
   between candidate copies, raster rows, stroke batches and frame copies,
   and again before publishing. Discard stale generation IDs on consumption.
   Wake idle workers, discard queued work, join before releasing inputs or
   callbacks, and release textures on the render thread. Failure to prepare
   a clip falls back to the coherent preview while generation continues.

### Verification

- **Headless geography and pixels.** Use a known bent path with uneven
  segment lengths, a path crossing a wrapped seam and a short path ending
  inside the crop. Check the source, first exit, equal-distance cutoffs and
  connected monotonic growth against expected pixels. Check the dry river
  and lake base, identical off-channel pixels, sixty distinct frames and one
  terrain raster per clip. Exercise no rivers, one river and multiple rivers.
  Compare generation output for the same seed with the preview on and off.
- **Headless timing and ownership.** Inject a clock and gate worker
  completion so tests need no real sleeps. Cover a clip ready before and
  after the five-second grace period, an incomplete final frame, a slow
  successor, and final atlas readiness during grace, playback and the hold.
  Deliver the Final stage and generator result separately from atlas upload.
  Verify that a stale upload cannot dismiss the clip and that a current
  finished atlas wins immediately. Cancel during capture, bake, playback
  and hold, then start a different seed. Check that workers exit and old
  pixels and callbacks cannot reach the new preview. Register the cases with
  the preview tests and run the focused CTest command in step 10.
- **Release game with shipped assets.** Use 2048² seed
  `6497486282703712928` and the pocket seed above. Capture the initial
  overview, a complete five-second sequence at 12 fps and the transition to
  the final tree-covered atlas. Check the same headwater on the finished regional map.
  Resize, attempt a drag and click during a clip, return to the menu mid-bake,
  regenerate, then drill down and select a start on the finished map. With
  `ANYM_MEASURE=1`, compare matched runs with and without clip preparation.
  Record grace time, first-clip and successor build times, visible frame
  intervals, time held waiting, worst UI frame gap, cancellation latency,
  peak clip bytes, process RSS, GPU bytes and Generate-to-interactive-atlas
  time. Verify one active bake at most and no extra wait for a clip after the
  final atlas upload. Record findings against the time and memory targets in
  this handoff before marking the step complete.

### Step 9.5 evidence (2026-12-04)

The drainage pass samples a seed-dependent selection of routes and keeps the
four with the best combination of visible length and local relief. The
Hydrology barrier copies the local terrain from the live generator into
those rectangles and hands off one owned batch through a separate delivery
slot, so the generator can continue into the expensive hydrology pass
immediately.

Each crop spans four regions on its longer side and is baked at up to 512
pixels on that axis from real generated surface samples at 16 points per
region. The dry base uses the site surface: material albedo, bare soil, grass
cover tint, hill shading and contours. Tree and shrub symbols are omitted.
Sixty RGBA images share that base and add water at successive steps of the
visible channel length. The centreline is a smooth Catmull-Rom through the
coarse drainage points with the seeded meander and runoff-driven width
profile of the finished wide-river map; a dark bank sits under the site water
colour. All sixty images are prepared in the worker before the first one is
shown.

The grace period starts when the current generation's overview is drawn.
Each shown clip frame gets one twelfth of a second on the monotonic clock.
The worker prepares one successor after playback starts. The render thread owns a
single reusable clip texture and uploads the next image at a frame change.
The current full-world atlas and size take priority on the draw that uploads
them. That draw also enables map input. The Final stage and the world result
alone leave playback running while the atlas worker finishes.

Set `ANYM_RIVER_PREVIEW=0` to compare the same generation and atlas flow
without clip capture or baking. `ANYM_MEASURE=1` reports grace, frame and
hold timings, bake durations, memory, and the final upload and interaction
marks.

#### Headless checks

The focused CTest command in step 10 passed all **160 cases** in the
RelWithDebInfo build. The six river-clip cases cover wrapped and bent
courses, a short endpoint, equal-distance cutoffs, connected growth, a curved
bank that rounds a coarse corner, a dry lake base with sea retained, and
unchanged terrain outside the stroke. The supplied-clock test covers all 60
images at the 12 fps interval, a late successor and the final hold. They also
check a gated worker, partial and stale work, atlas source and size matching,
and same-seed generation parity on the 128 × 128 pocket world.
[CTest log](../../build/preview-rivers-9.5/ctest.log)

The earlier regional-palette revision and its performance table are
superseded. The maintainer approved the site-view direction. Step 10 replaces
the 60-image playback and measures the revised path on the display.

## 10. Close out with full-menu and gameplay evidence

Run focused tests after each step. Extend the existing headless drivers and register their cases in CMake. Replace expectations for removed overhead stamps and independent out-of-ratio creation. Retain wrapping, hover, exact starts, old saves and hydrology regression coverage. From a configured build tree:

```bash
cmake --build build --target world_logic_tests preview_baseline app --parallel 4
ctest --test-dir build -R 'preview|dimension_|hydrology|river|lake|depression|start_tile' --output-on-failure --no-tests=error
ctest --test-dir build -L gameplay --output-on-failure --no-tests=error
build/tests/preview_baseline 2296655828246361127 128 128
```

Repeat **in the Release game** with shipped assets: 128², 512², the first step above cutoff, a 2:1 and a 1:2 world, and the reported 2048² seed. Record peak process RSS from launch through Generate, atlas, drill-down, pan and regeneration. Time generation to the interactive atlas and note the additional timings for site selection and entry. Include at least one other large seed to expose basin-dependent spikes. Pair native-resolution captures of each view with gameplay for the same start day and site. Record the residual gap if either 300 s or 3 GB is missed; 60 s is a separate stretch result. Update the progress table with evidence and outstanding checks.

### Step 10 implementation (2026-12-04)

The seed field starts empty and stays empty during random generation. The
decimal seed below it follows the current generation or the displayed world.
Enter that value to reproduce a world, or enter a phrase to hash its UTF-8
bytes with 64-bit FNV-1a. Unsigned decimal and `0x` hexadecimal values retain
their literal meaning. The engine's stable-hash guidance covers byte
compatibility, security and performance. The text box accepts SDL's complete
committed UTF-8 text and keeps its byte limit on a character boundary.

Regional detail streams outward in clockwise rings from the tile at the
viewport center. Moving the pointer alone leaves the queue unchanged.
Broad relief uses eight probes per region axis on the shared world grid.
Inland colors interpolate across that grid. On a sphere, regional snow
coverage uses the same smoothing radius as terrain height. This keeps a deep
drift in one column from appearing as a bright square. Site views retain the
individual snow depths.
The raster still refines mixed wet/dry coverage at terrain-column scale.
Warm deep ocean surrounded by deep ocean skips column probes and uses the
deep end of the regional water palette. The shoreline blends from a
slightly lighter tint through the previous base into that deep tint. Tune
the three colors and depth intervals in `preview_surface::waterDepthColor`.
Tree and elder-tree drawing use the same inputs and placement rules.

The worker bakes one terrain image per crop and records the affected pixels
in reveal order. During playback the render thread paints those pixels into
the image and uploads at
up to 30 updates per second. The current crop and its successor hold one
image each. The final atlas still takes priority when its texture is ready.

#### Headless checks

The focused suite passed 162 of 162 cases, including the cursor-prioritized
queue across a wrapped seam, the deep-ocean probe shortcut, the depth tint,
FNV-1a reference vectors and river reveal timing. The engine suite passed
5 of 5. The gameplay rerun after the build finished passed 741 of 741.
`game.save.region_load_defers_while_unloading` failed during the earlier
run while compilation was active, at the same unload-count assertion as
the earlier cliff-validation run. [Focused log](../../build/step10-focused.log),
[gameplay log](../../build/step10-gameplay.log),
[failure recheck](../../build/step10-save-recheck.log).

The RelWithDebInfo pocket benchmark used synthetic assets and generator 55.
Seed `2296655828246361127` at 128 × 128 generated in 1.87 s and peaked
at 117,403,648 bytes RSS (0.109 GiB).
[Benchmark log](../../build/step10-pocket.log).

#### Display measurements

Release build with shipped assets, Vulkan on Linux, Ryzen 7 3700X and AMD Navi
23. One process generated all three worlds in order, retaining the previous
world during each regeneration. The run used `ANYM_MEASURE=1` and
`ANYM_RIVER_PREVIEW=1`. These figures cover the 32-samples-per-axis river
background at up to 512 pixels, before the sharpening adjustment below.

| World | Seed | Generator result | Interactive atlas | First regional detail after click | First site detail after click | Peak RSS through preview |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| 128 × 128 | `2296655828246361127` | 2.84 s | 5.62 s | — | — | 379.0 MiB at the next Generate boundary |
| 512 × 512 | `90` | 29.21 s | 34.00 s | 141 ms | 1.20 s | 816,549,888 B (0.760 GiB) |
| 2048 × 2048 | `6497486282703712928` | 44.52 s | 51.64 s | 145–178 ms | 607 ms | 2,141,323,264 B (1.994 GiB) |

Times to the generator result and interactive atlas both start at Generate.
The 128² RSS comes from the app's process high-water snapshots because the
external sampler attached during 512² generation. The final whole-process
high-water mark from `time -v` agrees with the app's 2048² snapshot. It
covers startup, generation, previews, panning and both regenerations.
The 2048² case met the 300 s and 3 GB budgets and the 60 s stretch target.
It finished 8.36 s within the stretch target and 858,676,736 B below the RSS
ceiling. Vulkan separately reported 267,517,952 B (255.1 MiB) of peak
device-local heap usage.

The maximum generation frame gaps were 10, 9 and 90 ms, with zero gaps at
500 ms or above. Median river update spacing was 33.6 ms for every size.
The maxima were 33.8, 37.2 and 61.2 ms. The current and successor clips
peaked at 2,187,264 B of CPU image and reveal data, with a 1,028,096 B GPU
texture. All three terrain captures took 3.45 s total, and first and
successor bakes took 0.215 s and 1.229 s total respectively.
The slowest visible regional tile took 14.10 s from its viewport request to
CPU readiness across the entire session. The largest measured pan-input
to draw delay was 0.56 ms.

Gameplay entry, native-resolution capture pairs, a second large seed and
the 528 × 512, 256 × 128 and 128 × 256 display cases remain outstanding.
[App trace](../../build/step10-display/app.log),
[process peak](../../build/step10-display/process-time.txt),
[RSS samples](../../build/step10-display/app-rss.tsv).

#### Sharper river background

After the display run, terrain capture increased from 32 to 64 samples per
region axis. The clip uses the panel's raster dimensions up to 768 pixels
on its longer side. The bake uses 35% of the usual color smoothing to keep
soil and grass variation visible, with the same world-space crop and a
30 fps reveal cap. The measured table above is the baseline for this
tuning change. The updated Release app built and the 25 focused preview
tests passed. The visual result and its display timing remain to be checked.
[Focused rerun](../../build/step10-display/sharpen-ctest.log).

#### River snow, atlas water and the first preview

The river clip uses the starting snow stock with snow retention derived from
slopes across eight terrain tiles. Gameplay's individual ramps can retain
more snow than adjacent cubes, which produces bright dashes at the scale of
the clip. The clip keeps generated soil and cover samples and uses the wider
slopes only for the snow tint.

The illustrated atlas and regional map now share the subtle shallow-to-deep
palette. Atlas cells store elevation relative to sea level, so underwater
elevations are negated before they are used as depths. The small atlas
interpolates the resulting colors, and the larger atlas uses the same
colors in its area-weighted terrain pass.

The preview keeps the starting water rectangle visible after the relief
stage arrives, until a texture for the current generation is ready. This
also keeps a previous world's texture out of the transition when
regenerating.

The Release app built and all 163 focused cases passed. The headless checks
cover the shared palette in both atlas passes and the clip snow sampling.
[Focused log](../../build/step10-display/follow-up-ctest.log).

#### Progressive regional detail (2026-12-05)

A newly streamed regional rectangle used to pop in at full sharpness over the
coarse backdrop. It now publishes three coarse-to-fine images in the same
spirit as the start-site view:

- `preview_regional::Config::detailLevels` (3 in the widget) splits each
  visible tile into passes at 1/4, 1/2 and full image resolution. The final
  pass keeps the tuned eight terrain probes per region axis; earlier passes
  halve that lattice so they finish quickly.
- One worker job owns one visible tile and publishes its coarse, middle and
  fine passes before claiming the next tile. A partly cached tile resumes at
  its first missing pass. The one-ring prefetch receives only the coarse
  pass; it is sharpened when it becomes visible. The CPU cache keeps each
  pass of a tile separately, within the existing byte budget.
- `WorldPreview` also refines one tile at a time: other tiles keep their
  coarse pass until the active rectangle is complete. Each intermediate pass
  is held for 70 ms, even if the worker already published the next one, and
  the next tile starts as soon as the fine pass is presented. The texture is
  recreated at each pass's resolution and sampled with bgfx's default linear
  filtering, so the image reads as an unblur rather than a sequence of grid
  snaps.

`game.world.preview_regional_publishes_progressive_detail_levels` covers the
three pass sizes, probe counts, per-tile ordering and final image size.
The device transition and its timing still need a native-resolution capture.

#### Regional cursor zoom (2026-12-05)

The regional view opens at four times the tuned base resolution and the wheel
zooms out to that base in 0.1 steps. Zooming is a projection change only:
`preview_regional` keeps building tiles at the base 24 logical pixels per
region and reuses the same canonical cached images at every zoom level. The
visible coverage shrinks with the zoom, so fewer tiles are requested. The map
point under the pointer stays fixed. Hover and site selection use the zoomed
transform. The world overview and the
fixed site neighborhood keep their existing scales. Returning from the site
restores the regional zoom the view had.

`game.world.preview_navigation_regional_wheel_zooms_about_the_pointer` covers
the start scale, one-step zoom, pointer anchoring, both clamps, the site
return and the fixed world scale. The regional streamer test
`game.world.preview_regional_zoom_narrows_coverage_without_rebuilding_tiles`
covers the narrower plan and cache reuse across zoom levels. The step value
and start distance remain open to tuning from in-game feel.
