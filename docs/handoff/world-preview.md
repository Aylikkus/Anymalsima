# World creation preview and start-point selection

The player watches one world take shape, reads its geography in a framed atlas, explores a regional map, and pins the exact place where play begins. The same coast, river mouth and volcano should be recognizable at all three scales.

## Progress

Design agreed and source review completed on 2026-12-03. Implementation starts at step 1. Update each row as work lands. Attach the test names, seed and dimensions, capture path or measurements that establish completion. Record any outstanding device checks explicitly.

| Step | Deliverable | State | Evidence |
| --- | --- | --- | --- |
| 0 | Interaction, art direction, generator and reference review | Complete | Decisions and source findings below |
| 1 | Reproducible baseline and preview coordinates | Pending | — |
| 2 | Three-view navigation and menu layout | Pending | — |
| 3 | Live generation milestones | Pending | — |
| 4 | Raster drawing and final coastline | Pending | — |
| 5 | Atlas symbols and river visibility | Pending | — |
| 6 | Wrapped regional map | Pending | — |
| 7 | Fixed neighborhood and point selection | Pending | — |
| 8 | Exact start in gameplay and saves | Pending | — |
| 9 | Independent world dimensions | Pending | — |
| 10 | Third-party attribution and thanks | Pending | Complete alongside the first adopted technique |
| 11 | Retire the old preview and validate the full flow | Pending | — |

## Player-facing design

| View | What the player sees | Controls |
| --- | --- | --- |
| World | One north-up world, fitted inside a centered frame with a margin on every side. Flat color, readable coasts, angled peaks and tree clusters. The picture develops during generation. | Fixed view. After generation, click the map to open the region around that point. |
| Regional | Direct overhead view. Distinct color shapes and restrained outlines separate water, banks, woodland, exposed rock, snow and ice. Narrow rivers remain traceable. | Drag to pan across both world seams. Click to inspect a small neighborhood. Right-click restores the whole-world frame. |
| Start site | Fixed overhead neighborhood centered on the second click. Cross-region and cross-seam sites work like interior sites. | Click to place or move one pin. Choose confirms that horizontal tile. Right-click restores the prior regional position. |

Use the maintainer's `map-references/top-down (detailed map view)/preview.jpg` for the two closer views. Its broad color shapes, narrow outlines and discrete relief tones fit the game's cel-shaded art. The illustrated examples under `top down but with icons angled view/` guide atlas symbol perspective and spacing. Both folders are under `/home/alikku/Загрузки/map-references/` on the maintainer's machine. Use original game artwork for shipped pixels. The [old preview](../../screenshots/screen3.png) shows the angular shores and UI overlap this rework addresses.

The fixed neighborhood and unrestricted choice of terrain are agreed. **4 × 4 regions** for its footprint, **4 × 4 samples per region** for the regional view and **16 × 16** for the first neighborhood pass are starting values to tune against captures. Keep the existing **Choose** action. Ocean, vents, ice, cliffs and dry ground are all selectable. Survival warnings are deferred to future gameplay work.

## 1. Establish a baseline and one coordinate transform

- Start in `src/ui/widgets/world_preview.cpp`, `src/game/states/create_world_state.cpp`, `src/game/world/generation/world_generator.cpp` and `src/game/states/gameplay_state.cpp`. The current widget varies mesh stride across seven zoom bands and repeats X. Generation publishes a finished world. Both entry preparation and initial camera placement currently compute the center of the selected region.
- Record a reproducible full-generation seed, dimensions, generator version, machine/build, preview panel size and starting day. Identify a coast with a river mouth, a dry depression, a wetland and a polar site. Use small controlled worlds for rare features and seam cases. The terrain-v1 handoff includes volcano and wetland fixtures. The existing `terrain_heightmap` tool uses a height-only world, so use a fully generated world for hydrology and foliage comparisons. [Terrain fixtures and field observations](world-generation-v1.md)
- Capture the current default generation time, peak resident memory and time from Generate to first usable map. Keep preview sampling resolution, world region count, logical widget size and drawable pixels as distinct quantities. One region side is `WorldWrap::RegionSize` (currently 128 tiles). Use X/Z for world positions throughout. Y is elevation.
- Implement/test a CPU transform shared by drawing, hover and click. Fit the overview with `min(availableWidth / worldWidth, availableHeight / worldHeight)` after subtracting margins, then center the resulting rectangle. Treat its right and bottom edges as exclusive. Inverse-project a pointer through the actual draw rectangle to a tile column, using floor before canonicalizing. Regional navigation keeps an unwrapped center. Lookups and stored positions use `world.wrap()`.

**Verify.** Round-trip tile centers, corner pixels and a point just outside each margin on square, wide and tall worlds. Check a translated panel and a high-DPI window. For both axes test negative positions, one full period and a diagonal seam crossing. Assert a margin click has no target.

## 2. Give the preview its own viewport and navigation state

- In `CreateWorldState`, reserve layout space for the settings, contextual information and actions. Put `WorldPreview` in the remaining rectangle and center the frame there. Switch off the current root grid highlight. Keep region information available in the side panel and update it from the hovered location. Use localized strings.
- Model the three views explicitly. Keep the regional center when opening a site. Clear the site pin when leaving that neighborhood. A new generation resets the entire selection. Enable Choose only for a pin belonging to the current finished world. While world entry is running, consume repeat confirmations.
- Use a click-release gesture for drill-down, with a small UI-scaled drag threshold. Crossing it pans only in the regional view. Consume the release that completes a transition so one click advances exactly one view. Wheel motion leaves all three scales fixed. Clip drawing and hit-testing to the map area.

**Verify.** Drive the transition logic with synthetic pointer events. Exercise click, drag/release, right-click twice, clicks on settings, pin replacement, resize and regeneration. In the actual menu check that controls and map never compete for the same click and that Back restores the location the player was examining.

## 3. Publish coherent generation milestones

- Extend `WorldGenerator::generate` with an optional progress sink, preserving headless and load callers. `WorldGenTask` already owns a worker and cancellation flag. Its current progress value never advances. Give each run an identity and publish a small stage result only after the workers producing its fields have finished. The UI drains results during update and remains responsive.
- Show a plain, zero-depth water frame immediately on Generate. Publish relief after height, climate after humidity/temperature, provisional waterways after coarse routing, and biome/vegetation/landmark colors when feature classification has populated them. Label the long hydrology pass while the last coherent map stays visible. Publish the final shores, lakes, rivers and land labels only after hydrology retries and relabeling finish. Derive displayed stages from real work. Let small worlds finish immediately.
- At each barrier produce an owned, compact raster or reduced array of the fields needed to draw that stage. Once published it is immutable. A `const World&` into the actively mutating generator is unsafe. The finished world can be shared once ownership transfers. Bound pending image bytes, coalesce obsolete work and give the final result priority. On resize retain the last coherent image until a replacement fits. Tag requests with generation and viewport revisions so late jobs cannot overwrite it.
- Make completion, failure and cancellation observable. On exit or restart cancel the owner's jobs, retire their callbacks and release their inputs after their workers finish. Keep completion delivery and GPU work on the owning UI/render thread.

**Verify.** Use a synchronized test sink to stop the worker at a milestone, consume it, then resume. Assert stage order, initial water, immutable earlier pixels and agreement of final classifications with the completed world. Exercise cancellation during hydrology, a second generation, resize with a late image, failure and leaving the menu. Compare fixed-seed generation output with progress enabled and disabled.

## 4. Draw cached rasters from the generated terrain

- Build a CPU rasterizer that takes a view footprint, sample budget and stage/finished inputs. Share color and feature rules across views. Keep BGFX and UI dependencies out of sampling tests. For the atlas, aggregate region fields into the fitted image, including fractional coverage when multiple regions map to a pixel. Use a cheap broad pass and spend additional samples near mixed coasts, lake edges and strong relief. Exact sampling of every tile of a large world is infeasible.
- Resolve ambiguous final shore pixels against the game's generated surface and connected water. Look at `TerrainSampler`, `SurfaceSampler`, `GeneratedHydrology::refinedLakeCoverage`, `uniformWater` and `waterAt`. Lake counts can identify candidate areas for refinement, but cannot locate a bank within a region. A low elevation can be a dry depression. Use the same sampled boundary for the fill and its outline. Clip lines at the frame and sample neighbors across world seams when evaluating edges.
- Start the closer views with a small palette per surface family, two or three relief tones from neighboring heights, and narrow outlines at meaningful boundaries. Keep shared sampling halos around raster tiles so slope tones and outlines meet across them. Audit polar snow and ice against the initial world day used by gameplay.
- Upload changed RGBA pixels to a reusable texture on the render thread and draw one clipped quad for the overview. `RenderTarget::drawSprite` currently takes a resource key. Use the existing textured draw path or a narrow runtime-texture command with explicit ownership. CPU jobs own their pixel buffers through upload. Keep queued handles and shader properties valid through submission. Redraw an idle frame from the cached texture. A 1024² RGBA8 image is 4 MiB per copy, so account for CPU, staging and GPU copies separately.

**Verify.** Compare a full raster with the same area assembled from tiles, including a seam. At a fixed seed compare exact column samples on both sides of shores, lake islands and dry depressions against the raster at its advertised scale. Inspect a shoreline at native panel resolution. Instrument an idle menu, resize repeatedly and exit mid-upload. Idle frames should cause zero terrain resampling or texture uploads.

## 5. Add atlas symbols and scale-dependent rivers

| Feature | Drawing rule |
| --- | --- |
| Oceans, seas, lakes and depressions | Depth bands in water, a continuous shore outline, and a distinct dry basin tone. Preserve islands and narrow inlets when the fitted image can resolve them. |
| Ranges and volcanoes | Place angled peaks on sampled ridge maxima. Read the volcano's generated center, extent and summit form from the terrain landmark logic. Draw a scaled cone and caldera anchored there. |
| Forest and wetlands | Start with canopy coverage. Add a stable, spaced subset of species silhouettes in occupied forest, using existing billboard forms where legible. Mark marsh with open water and reeds, swamp with wetter understory and grouped crowns. |
| Snow and ice | Tint peaks and crowns where snow occurs. Use broken floes/open water for partial sea ice and a continuous pale shape with a distinct edge for ice sheets. Keep polar land readable beside them. |
| Rivers and deltas | Use final reach and wetted-channel geometry. Project a reach's width in tiles by multiplying by atlas pixels per region and dividing by 128. Draw resolvable reaches, fade near a pixel, and omit reaches below a tuned visibility threshold. Preserve confluences and mouths while fading. |

Anchor marks to stable world coordinates. Use projected spacing to thin dense groups, keeping prominent volcanoes and ridges first. Test symbol bounds against shorelines, river mouths and earlier marks. Let a tree cluster stand for many trees at atlas scale. Avoid generating every individual tree just to choose a few marks. For additional features such as oases or ravines, include their surface shapes where legible and leave finer marks to the closer maps.

**Verify.** Render the same seed at two frame sizes and across pocket/default/maximum dimensions. Record projected width and cutoff for a visible river and an omitted one. For example, a 16-tile reach on a 768-pixel square frame projects to 0.75 pixels at 128 regions and about 0.047 at 2048. Check that icons stay on their geographic features, never bridge a strait, and return to the same positions after resize and Back. Inspect snow, ice, marsh and swamp together at native size.

## 6. Stream the regional map across both seams

- Select a logical on-screen region side independently of sampling density. Try 24 logical pixels per region initially. A 768-pixel square viewport at 1× UI scale would then cover 32 × 32 regions. Start with 4 × 4 terrain samples per region, interpolate coverage and trace continuous outlines at display resolution. Tune with captures. Both wide and tall panels should use square world units.
- Use `GeneratedHydrology::riverReaches`, channel queries and the refined river mask where appropriate. Point samples spaced 32 tiles apart can skip an entire stream. Draw a modest minimum readable width along a verified narrow reach in this view. Distinguish two nearby rivers and draw the actual mouth. Replace angled symbols with overhead rock, canopy, snow and wetland shapes. Use deterministic tree placement or aggregated crown coverage according to projected size.
- Rasterize visible tiles first, then prefetch a ring in the direction of travel. Cache by generation, canonical tile coordinates, scale and relevant appearance inputs. Bound cache bytes and in-flight work. Show a matching coarse base until a tile arrives. Start with direct drag speed and measure fast drags before adding a speed restriction. Finish a drag without triggering drill-down.

**Verify.** Pan across east/west, north/south and a corner, then return after a full period. Compare the same canonical samples and adjoining edge pixels. Reverse direction rapidly under delayed jobs. Check for blank strips, stale tiles, duplicated trees and vanished rivers. Record worst observed frame time, visible tile latency and cache high-water mark.

## 7. Resolve the fixed neighborhood and exact pin

- Center the footprint on the clicked world location, even between regions. Start with four region sides in each direction and fit that square to the panel. Keep its center and extent fixed during inspection and resize. At this size the footprint spans 512 × 512 tiles. Its first 16 × 16 samples per region yield only a 64 × 64 image. Use that for a quick first pass and progressively refine toward the drawable or single-column resolution over this bounded area.
- Use real local material, water, snow/ice, canopy and landmark footprints. Follow the initial-day tree placement/landmark inputs used by world entry for individually visible crowns. Inverse-project the click independently of the raster grid. Store the canonical tile and place the pin at its projected center. Read the exact column for hover/selection feedback without blocking input on a whole-patch refinement. Tie asynchronous feedback to the current pin.
- Preserve access to every tile even when the drawable is smaller than the patch in one dimension. For example, shrink the initial footprint to fit one pickable tile per logical pointer unit on small windows, then keep it fixed for that visit. Verify edge tiles remain reachable after resize, using precise pin nudging if the resized viewport needs it.

**Verify.** Put a one-tile bank beside water, choose either side and compare pin coordinates with exact columns. Click multiple tiles that share one coarse texel while refinement is pending. Check all four edges, wrapped corners, an exposed vent and sea ice. A second click moves the pin, drag never moves the neighborhood, and Back restores the previous regional center.

## 8. Carry the selected tile through world entry and saving

- Pass the pin by value through the Choose callback and async preparation. Add an optional canonical start tile (X/Z) to `WorldMeta` and its JSON codec. Derive `startRegion` from that tile for existing region consumers. Update `save_catalog::create` and the temporary metadata passed to `prepareWorldEntry` together so the slot and the prepared result describe the same start.
- Share the initial horizontal position between entry preparation, the initial camera, and the region/chunk focus. Sample surface height at the selected column and keep the existing vertical camera clearance and water/ice/snow conventions. All surfaces accept confirmation at the chosen coordinates. Saved camera position retains priority on resume. A region-only save with no camera still opens at its region center. Check development fixtures that intentionally use region centers separately from production entry.

**Verify.** Round-trip a noncentral tile in metadata. Exercise a legacy region-only save, a save with a camera, both seams, open sea and a volcano. From the menu choose a known off-center bank, enter gameplay and verify the camera's starting X/Z and sampled surface against the pin. Travel, save and reload to verify the resumed position. A failed or repeated confirmation must leave the creation screen recoverable and avoid duplicate slots.

## 9. Add independent width and height controls

- In the creation settings use two existing `Slider` widgets, horizontal, with visible numeric values in **regions**. Each axis runs from 128 through 2048 inclusive, step 16, giving 121 legal values. Pocket is 128 × 128 and Extra large is 2048 × 2048. Keep the current 512 × 512 default. Changing one slider only updates its axis. Generate captures both values into `WorldGenSettings::fromSeed`'s result before starting the worker. Distinguish settings for the next run from the dimensions of the displayed world.
- Audit width/depth assumptions across world generation, hydrology, decode/encode and preview allocation. A maximum square has 4,194,304 regions and 262,144 tiles per axis. Use checked wide arithmetic for allocation sizes and flattened tile keys. Budget against actual temporary arrays as well as the finished world. For example, the generator's current 16 × 16-bitset-grid river mask uses 32 bytes per region, about 128 MiB at maximum before other storage. Measure save/load memory and encoded section sizes too.

**Verify.** Test endpoints, adjacent steps, independent axes and default. Generate 128 × 128, 512 × 512, 2048 × 128, 128 × 2048 and 2048 × 2048. Include a non-power-of-two pair such as 144 × 272. Check the fit and click mapping, enter play, save, reload and inspect resulting dimensions. Record elapsed time and peak memory for the largest run on named hardware. The roughly two-minute experience discussed in design is a workload to measure.

## 10. Attribute the techniques adopted from the reference projects

Carry out this step with the relevant drawing change. Both references build their own geography. The useful parts here concern the presentation of Anymalsima's existing geography.

| Source inspected | Approach worth using | Application and check |
| --- | --- | --- |
| Choochoo, `Terrain/Terrain.cs`, methods `Contour`, `MergeSegments`, `GetRivers` and `RelaxPath` | Join boundary segments into paths. Smooth river interiors while preserving endpoints. | Independently trace connected outlines from the final wet/dry mask in step 4. If smoothing improves a stroke, constrain deviation to subpixel distance and pin confluences and outlets. Test an island, a narrow isthmus and a river mouth. [C# source](https://github.com/Choochoo/FantasyMapGenerator/blob/master/Terrain/Terrain.cs) |
| Ryan L. Guy, `src/mapgenerator.cpp`, methods `_initializeLabelContourScores` and `_computeContourScores` | The project indexes contour points spatially and scores candidate label rectangles by overlap. | Apply the idea to atlas **symbols**. Test candidate footprints against an occupancy grid for water edges, river mouths and accepted symbols. Keep the anchor fixed and suppress a mark if it would hide the feature. [C++ source](https://github.com/rlguy/FantasyMapGenerator/blob/master/src/mapgenerator.cpp) |
| Ryan L. Guy, same file, `_getSlopeSegments` | Threshold slope on land and use its direction and strength to control relief marks. | Use terrain gradients for a few discrete relief tones and sparse ridge accents. Compare a flat basin, a ridge and a volcano at the same scale. The detailed-view art target favors broad tones over dense hatching. [C++ project](https://github.com/rlguy/FantasyMapGenerator) |

- Record what actually shipped, the upstream URL, exact file/function and revision used, and the local destination. For a copied or translated implementation, check the license at that revision, retain the applicable notice, and mark alterations in the adapted source. Add the component and full required notice to [THIRD-PARTY-NOTICES.md](../../THIRD-PARTY-NOTICES.md) in the repository's existing format. Verify separately any data, art or dependency brought in.
- Guy's project carries a zlib-style notice, copyright 2016 Ryan L. Guy. It requires preserving the notice with source distributions, accurate origin and plainly marking altered source. The local C# archive contains the very same Ryan L. Guy license file, including references to C++ dependencies, while Choochoo's README describes MIT and credits Martin O'Leary's terrain work. The local file does not establish a license for the C# methods. Use an independent implementation of that idea unless the specific source and terms can be established. [Guy's upstream notice](https://github.com/rlguy/FantasyMapGenerator/blob/master/LICENSE.md) · [Choochoo's project and credits](https://github.com/Choochoo/FantasyMapGenerator)
- Include a short thank-you in the notices for the approaches actually used, including conceptual inspiration. For example, credit Choochoo for the contour example, Ryan L. Guy for symbol clearance inspired by his label placement, and Martin O'Leary for the terrain-map work credited by the projects. Distinguish inspiration from adapted code in that entry.

**Verify.** Trace each attribution from the shipped implementation to the named upstream file and revision. For adapted source compare the reproduced notice with that revision, inspect its modification marker and check that the distributed notices include the entry. For an independently implemented idea, record the acknowledgment and the behavior it inspired.

## 11. Remove superseded preview work and verify the full flow

- Once the raster flow is active, trace every caller of the old map/river preview shaders, zoom mesh caches, `previewWater`, `previewRiver` and `riverMesh`. Remove obsolete preview generation, uploads and entry-time cleanup. Preserve the authoritative `world.rivers` paths, hydrology inputs, region relabeling and save sections used by gameplay. Keep in-world terrain LOD separate. Regenerate shader/asset definitions if resources change, rebuild copied assets, and refresh translations for new UI strings.
- Register the focused CPU cases with the existing Release-safe test driver. Run relevant generation, hydrology, topology, save and terrain regressions plus the preview cases. Build the actual app. Starting commands from the repository root are below. [Test conventions](../../tests/README.md)

  ```bash
  cmake --build build --target world_logic_tests app --parallel 4
  ctest --test-dir build -N -R 'preview|world_entry|start_tile'
  ctest --test-dir build -R 'preview|world_entry|start_tile' --output-on-failure --no-tests=error
  ctest --test-dir build -L gameplay --output-on-failure --no-tests=error
  ```

- On a device, capture the generation sequence, final atlas and both closer views of the same recognizable site. Repeat at a small window size and high DPI. Check both seam crossings, drag/back behavior, rectangular extremes, regeneration during pending work, exact ocean and land starts, leaving the menu and loading a legacy save.
- Record measurements beside step 1's baseline with the same build configuration, seed and hardware. Include time to first relief, final atlas, first regional image and resolved site, frame times during pan, CPU/GPU cache peaks and total generation/entry time. If final coastline surveys dominate, measure ambiguous samples and refinement cache misses before increasing detail. If a device check or maximum-size run is unavailable, record the missing evidence and leave that check open.
