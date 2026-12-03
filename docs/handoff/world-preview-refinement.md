# World preview refinement and large-world generation

The three-view workflow from the [first preview handoff](world-preview.md) is in use. This follow-up covers the cost of creating the world, the geography of its rivers, and how each view draws the terrain. Keep the player's current pan speed, field of view, wrapped navigation, Back behavior and unrestricted exact-tile start.

## Acceptance targets

| Area | Observable outcome |
| --- | --- |
| 2048 × 2048, Release, on the maintainer's machine | From pressing Generate to a finished atlas that accepts a click within **300 seconds**. **60 seconds** is the stretch goal. The maintainer observed roughly 30 seconds before rivers, about 15 minutes in the rivers/lakes stage, and about 40 minutes overall. Separate UI labels from measured timings. |
| Memory | **3 GB peak resident memory for the whole game**, including the roughly 2 GB base. Use 3,000,000,000 bytes as the working ceiling and report bytes and GiB. Include snapshots, workers and resident mapped pages. Record GPU allocation separately. |
| Rivers | More long, branching major systems that can be followed on foot from the uplands through confluences to a lake or sea. Remove most clustered, isolated single-channel rivers in humid country. Preserve lakes, dry depressions, outlets and the ability to recognize the water seen on the map in gameplay. |
| World atlas | One readable illustrated world. Make mountain ranges and volcanoes prominent, landmark trees recognizable, and small-world coasts continuous. For worlds whose **longer side exceeds 512 regions**, skip the fine atlas shoreline pass. |
| Regional and site maps | Flat, outlined, cel-shaded overhead terrain. Fine contours on slopes, stronger ink at cliffs, crater rims and ravines, quiet flat grassland. The shapes and surface colors should reveal what the player can actually visit. Both views draw local geography at every supported world size. |
| World dimensions | Both sides stay in 128–2048 regions, in steps of 16. Accept `max(width, height) <= 2 * min(width, height)`. Exact 2:1 is valid, as in the agreed 1024 × 512 example. |

## Progress and evidence

Design and source review completed 2026-12-03. All implementation steps below are pending. Update a row when its verification has been run. Record build, hardware, seed, dimensions, command and evidence. Use visual captures at native size alongside timing data.

| Step | Work | State | Evidence |
| --- | --- | --- | --- |
| 0 | Review current source, seven screenshots and art references | Complete | Baselines and visual targets below |
| 1 | Measure full-app time, peak memory and pan latency | Pending | — |
| 2 | Couple dimensions in the creation menu | Pending | — |
| 3 | Move atlas work off the UI thread and index its inputs | Pending | — |
| 4 | Fit the generation working set within the process budget | Pending | — |
| 5 | Build long, branching drainage networks and reduce repeated surveys | Pending | — |
| 6 | Correct atlas coasts and enlarge illustrated ranges | Pending | — |
| 7 | Draw overhead surface materials, landmarks, snow and contours | Pending | — |
| 8 | Draw landmark tree silhouettes and actual crown footprints | Pending | — |
| 9 | Optimize regional panning with the finished artwork | Pending | — |
| 10 | Verify the Release flow, visuals and save compatibility | Pending | — |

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

## 2. Constrain the creation sliders as a pair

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

## 5. Generate major river systems, preserve lakes and dry depressions

Implement this as a new generator version for new worlds. Trace `generateRivers`, `buildOcean`, `buildBasins`, `prepareLakes`, `buildRiverBeds` and `buildReaches` together. The existing coarse flow caps accumulation at 50 and uses a low source threshold. Increasing that threshold alone can erase feeders and leave short isolated channels. Lake preparation already uses up to 12 workers, while salt-pan decisions can force whole-hydrology rebuilds.

1. Prototype a compact drainage graph at region scale. Give connected catchments consistent receivers, spill elevations and stable tie breaks for flats/seams. Reuse the current basin/spill results where practical. Routing may need a *filled* elevation field to find outlets. Keep original ground elevations and closed-basin identities for lake and dry-depression classification. Route and accumulate catchment area/runoff once per graph edge. Use enough range to distinguish large systems.
2. Select major systems by catchment size, inland path length and distinct tributaries. Retain their connected tributary subtrees with a lower order/length threshold for branches that feed a major trunk. Strongly thin short independent outlets in the same humid area through catchment ranking and spatial spacing. Preserve outlets of genuine draining lakes, confluences and deltas at qualifying mouths. Store a shared reach once between junctions, even when several headwaters reach it.
3. Build fine channel profiles for retained reaches. Survey lake footprints and ocean connections in bounded batches. Parallelize independent catchments or profile sections with resolved boundary levels, then merge deterministically. Treat shared receivers, lakes and downstream stages as dependencies. Count full hydrology builds. Resolve landmark conflicts against stable water inputs or invalidate only the affected catchments and downstream connections. Verify spill changes before reusing cached water. If the stretch target requires simpler carving or lower-profile resolution, compare it on the same walkable river and lake fixtures.
4. Establish quality baselines on several fixed seeds and sizes. Define a *major system* once using connected trunk length and tributary count, then use that definition before and after. Report major-system count, longest connected trunk, branch-order distribution, proportion of river length in major systems, short isolated outlets per humid land area, actual lake count/area and surviving dry depressions. Count distinct bodies and reaches rather than flagged cells. The desired result increases well-branched long systems and removes most short isolated rivers in humid clusters. Preserve a comparable lake population over the seed set.

**Verify:** Follow a headwater through tributary junctions to its real receiver at tile level. Include a lake with an outlet, a closed lake, a dry lowland, a delta and a river crossing a world seam. Check continuous water stages, bank containment and downstream flow. Compare outputs for one and many workers. Load an older save with and without its optional river-profile cache and verify its established water geometry. Test new-version generation, save, reload, terrain LOD and chunk agreement. Report time and peak memory for the entire hydrology phase including retries.

## 6. Make the world atlas legible at pocket and planetary scales

- For longer sides **above 512**, use the reduced terrain, water coverage and coastline summaries. Skip fine atlas shoreline probes at all viewport sizes. Keep lower-cost, screen-resolution coast outlines. At **512 or below**, allocate the available detail to *boundaries*: compare neighboring classifications, include known coast/lake regions even if one screen pixel sits wholly within one region, and sample the shoreline across the entire frame. The current scan-order allowance of 4,096 eligible pixels can miss these on an enlarged pocket map. Use the real terrain/water mask to place and antialias the land edge. Keep antialiasing local to the stroke.
- Draw provisional relief and waters with continuous coverage at frame resolution so the player also sees a coherent pocket world during generation. For ranges, group supported ridge maxima into readable chains. Exaggerate icon size in screen pixels, use a consistent lit/shadow face and thin less important peaks when symbols would crowd a coast. Volcanoes get a recognizable rim or caldera attached to their actual site. Use snow consistently with step 7. Run these passes from worker-published data.

**Verify:** Capture provisional and finished 128² frames at native size. Zoom the capture for diagnosis and check that the visible tile/region lattice disappears from coasts, interior material boundaries and water-depth bands. Compare several coast/island samples with gameplay. At 512 × 512 and 528 × 512 count fine atlas probes (eligible in the former, zero in the latter). Open the same coast in views 2 and 3 on both sizes and check local bank shape. On 2048², ranges and volcanoes should be identifiable at normal viewing distance.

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

## 8. Draw recognizable elder and large trees

Carry species, deterministic shape identity, orientation, scale and anchor through the landmark index. The current atlas mark retains only location and extent. The game already represents major wood segments and foliage clusters in `TreeSkeleton`. Use those or an equivalent reduced projection from the same generated shape. Bound cost by visible features and projected size.

- **Atlas:** bake an original, species-representative angled silhouette from major limbs and crown masses. At the world anchor keep the landmark legible among ordinary forest symbols. Use tint and snow treatment appropriate to the site.
- **Regional/site:** project the actual rotated tree footprint from above. Draw the wood outline and visible limbs, green foliage masses and the gaps between them. Resolve overlapping wood/leaf heights so the crown covers limbs beneath it. Index by crown/wood bounds so a tree rooted outside the view can extend into it. Reuse geometry across the two closer views and clip at seams. A simplified outline of a huge tree is sufficient at regional scale. Avoid voxelizing the entire tree or constructing every tree in the world for the atlas.

**Verify:** Compare an elder and a different large species against angled gameplay silhouettes and top-down projections. Test a rotated specimen, a crown crossing a region/world seam, and a footprint containing a genuine canopy gap. Check occupied bounds and green/wood areas at the same site in both closer views. Replace existing tests that require all landmark trees to share one generic symbol.

## 9. Make panning immediate at the existing scale

Retain 24 logical pixels per region and the original drag mapping. Profile with the new material, contour and tree passes active. Today `ensureRegionalBase` synchronously rebuilds the backdrop each quarter-region and one regional worker builds detailed tiles. `drawRivers` walks the world's paths for each tile. Regional and site input preparation also share main-thread work.

- Translate already uploaded tiles immediately on drag. Reuse an overscanned, geographically aligned backdrop and schedule only newly exposed strips. Request indexed rivers, landforms and tree bounds for each visible area. Reuse terrain/cover samples across tile boundaries. Bound prefetch, uploads per frame, and worker scratch with step 4's memory budget.
- Prioritize the visible leading edge, then the prefetch ring. Deduplicate in-flight tiles. On reversal, reprioritize queued jobs, keep reusable completed tiles and drop obsolete results by source revision. Provide the site view's first image from already available data while exact samples arrive. Snapshot ownership must survive Back, resize and regeneration.

**Verify:** Replay the step 1 drag, reversal and diagonal seam crossing with cold and warm caches. Report p50/p95/p99 and worst frame time, pointer-to-map-motion latency, first visible detailed strip, cache bytes and bytes uploaded. Cached geography should move on the next presented frame. Check for blank strips, visible rectangular fallbacks, stale symbols and mismatched contour seams at native speed. Time Choose and first gameplay entry to detect work shifted out of generation.

## 10. Close out with full-menu and gameplay evidence

Run focused tests after each step. Extend the existing headless drivers and register their cases in CMake. Replace expectations for removed overhead stamps and independent out-of-ratio creation. Retain wrapping, hover, exact starts, old saves and hydrology regression coverage. From a configured build tree:

```bash
cmake --build build --target world_logic_tests preview_baseline app --parallel 4
ctest --test-dir build -R 'preview|dimension_|hydrology|river|lake|depression|start_tile' --output-on-failure --no-tests=error
ctest --test-dir build -L gameplay --output-on-failure --no-tests=error
build/tests/preview_baseline 2296655828246361127 128 128
```

Repeat **in the Release game** with shipped assets: 128², 512², the first step above cutoff, a 2:1 and a 1:2 world, and the reported 2048² seed. Record peak process RSS from launch through Generate, atlas, drill-down, pan and regeneration. Time generation to the interactive atlas and note the additional timings for site selection and entry. Include at least one other large seed to expose basin-dependent spikes. Pair native-resolution captures of each view with gameplay for the same start day and site. Record the residual gap if either 300 s or 3 GB is missed; 60 s is a separate stretch result. Update the progress table with evidence and outstanding checks.
