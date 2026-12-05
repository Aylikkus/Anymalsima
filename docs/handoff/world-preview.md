# World creation preview and start-point selection

The player watches one world take shape, reads its geography in a framed atlas, explores a regional map, and pins the exact place where play begins. The same coast, river mouth and volcano should be recognizable at all three scales.

## Progress

Design agreed and source review completed on 2026-12-03. Implementation starts at step 1. Update each row as work lands. Attach the test names, seed and dimensions, capture path or measurements that establish completion. Record any outstanding device checks explicitly.

| Step | Deliverable | State | Evidence |
| --- | --- | --- | --- |
| 0 | Interaction, art direction, generator and reference review | Complete | Decisions and source findings below |
| 1 | Reproducible baseline and preview coordinates | Complete | Seed 90, 512×512, generator 53: 86.1 s, 1.44 GiB peak; sites and atlas in [Step 1 baseline](#step-1-baseline-2026-12-03). `preview_transform_*` (4 cases) pass. |
| 2 | Three-view navigation and menu layout | Complete | `preview_navigation_*` (6 cases) pass; see [Step 2 implementation](#step-2-implementation-2026-12-03). Device check outstanding. |
| 3 | Live generation milestones | Complete | `preview_stage_*` (6 cases) pass; see [Step 3 implementation](#step-3-implementation-2026-12-03). Device check outstanding. |
| 4 | Raster drawing and final coastline | Complete | `preview_raster_*` (6 cases) pass; see [Step 4 implementation](#step-4-implementation-2026-12-03). Device check outstanding. |
| 5 | Atlas symbols and river visibility | Complete | `preview_rivers_*` and `preview_symbols_*` (4 cases) pass; see [Step 5 implementation](#step-5-implementation-2026-12-03). Device check outstanding. |
| 6 | Wrapped regional map | Complete | `preview_regional_*` (8 cases) and the tiled raster case pass; see [Step 6 implementation](#step-6-implementation-2026-12-03). Device check outstanding. |
| 7 | Fixed neighborhood and point selection | Complete | `preview_site_*` (6 cases) pass; see [Step 7 implementation](#step-7-implementation-2026-12-03). Device check outstanding. |
| 8 | Exact start in gameplay and saves | Complete | `start_tile_*` (4 cases) pass; see [Step 8 implementation](#step-8-implementation-2026-12-03). Device check outstanding. |
| 9 | Independent world dimensions | Complete | Rectangular generation measurements and the seed field are in [Step 9 implementation](#step-9-implementation-2026-12-03). The current 6128 × 6128 cap and its validation are recorded in the [large-world follow-up](world-preview-refinement.md#maximum-world-size). |
| 10 | Third-party attribution and thanks | Complete | Independent implementations traced to upstream files and revisions; acknowledgements in [Step 10 implementation](#step-10-implementation-2026-12-03) and [THIRD-PARTY-NOTICES.md](../../THIRD-PARTY-NOTICES.md#inspiration-and-acknowledgements) |
| 11 | Retire the old preview and validate the full flow | Complete | Old shaders, mesh cache and preview-only river mesh removed; all preview cases, `start_tile`, `world_entry`, app build and 696 gameplay cases pass (one flaky physics case passed on rerun). Seed 90, 512×512 generation now 81.4 s and 1.33 GiB peak; see [Step 11 implementation](#step-11-implementation-2026-12-03). The maintainer ran the full menu flow in game. |

## Player-facing design

Each axis runs from 128 through 6128 regions in steps of 16, with a
512 × 512 default and a maximum 2:1 aspect ratio in either orientation.

| View | What the player sees | Controls |
| --- | --- | --- |
| World | One north-up world, fitted inside a centered frame with a margin on every side. Flat color, readable coasts, angled peaks and tree clusters. The picture develops during generation. | Fixed view. After generation, click the map to open the region around that point. |
| Regional | Direct overhead view. Distinct color shapes and restrained outlines separate water, banks, woodland, exposed rock, snow and ice. Narrow rivers remain traceable. | Drag to pan across both world seams. Click to inspect a small neighborhood. Right-click restores the whole-world frame. |
| Start site | Fixed overhead neighborhood centered on the second click. Cross-region and cross-seam sites work like interior sites. | Click to place or move one pin. Choose confirms that horizontal tile. Right-click restores the prior regional position. |

Use the maintainer's `map-references/top-down (detailed map view)/preview.jpg` for the two closer views. Its broad color shapes, narrow outlines and discrete relief tones fit the game's cel-shaded art. The illustrated examples under `top down but with icons angled view/` guide atlas symbol perspective and spacing. Both folders are under `/home/alikku/Загрузки/map-references/` on the maintainer's machine. Use original game artwork for shipped pixels. The [old preview](../../screenshots/screen3.png) shows the angular shores and UI overlap this rework addresses.

The fixed neighborhood and unrestricted choice of terrain are agreed. **4 × 4 regions** for its footprint, **one terrain probe per two display pixels** for the regional view (tuned up from the initial 4 × 4 per region) and **16 × 16** for the first neighborhood pass are the current values. Keep the existing **Choose** action. Ocean, vents, ice, cliffs and dry ground are all selectable. Survival warnings are deferred to future gameplay work.

## 1. Establish a baseline and one coordinate transform

- Start in `src/ui/widgets/world_preview.cpp`, `src/game/states/create_world_state.cpp`, `src/game/world/generation/world_generator.cpp` and `src/game/states/gameplay_state.cpp`. The current widget varies mesh stride across seven zoom bands and repeats X. Generation publishes a finished world. Both entry preparation and initial camera placement currently compute the center of the selected region.
- Record a reproducible full-generation seed, dimensions, generator version, machine/build, preview panel size and starting day. Identify a coast with a river mouth, a dry depression, a wetland and a polar site. Use small controlled worlds for rare features and seam cases. The terrain-v1 handoff includes volcano and wetland fixtures. The existing `terrain_heightmap` tool uses a height-only world, so use a fully generated world for hydrology and foliage comparisons. [Terrain fixtures and field observations](world-generation-v1.md)
- Capture the current default generation time, peak resident memory and time from Generate to first usable map. Keep preview sampling resolution, world region count, logical widget size and drawable pixels as distinct quantities. One region side is `WorldWrap::RegionSize` (currently 128 tiles). Use X/Z for world positions throughout. Y is elevation.
- Implement/test a CPU transform shared by drawing, hover and click. Fit the overview with `min(availableWidth / worldWidth, availableHeight / worldHeight)` after subtracting margins, then center the resulting rectangle. Treat its right and bottom edges as exclusive. Inverse-project a pointer through the actual draw rectangle to a tile column, using floor before canonicalizing. Regional navigation keeps an unwrapped center. Lookups and stored positions use `world.wrap()`.

**Verify.** Round-trip tile centers, corner pixels and a point just outside each margin on square, wide and tall worlds. Check a translated panel and a high-DPI window. For both axes test negative positions, one full period and a diagonal seam crossing. Assert a margin click has no target.

## Step 1 baseline (2026-12-03)

### Reproducible world

Recorded with `tests/benchmarks/preview_baseline.cpp`:

```bash
cmake --build build --target preview_baseline --parallel 4
./build/tests/preview_baseline 90 512 512 build/preview-baseline/seed90-512.ppm
```

| Quantity | Value |
| --- | --- |
| Master seed | `90` (`WorldGenSettings::fromSeed`) |
| Derived seeds | height `-431370554`, humidity `-118505135`, temperature `1333512713`, features `363981782` |
| Dimensions | 512 × 512 regions, 65,536 × 65,536 tiles |
| Generator | `WorldMeta::GeneratorVersion` 53 (`DepressionTerrainVersion`) |
| Starting day | `save_catalog::NewWorldStartDay` = 8/24 = 0.3333 day |
| Machine | AMD Ryzen 7 3700X (8 cores/16 threads), 27 GiB RAM, Fedora 44, Linux 7.2.10 |
| Build | `RelWithDebInfo`, clang 22.1.8, 12 generation workers |
| Full generation | 86.12 s wall time |
| Peak resident memory | 1,440,136 KiB (process `VmHWM`); `/usr/bin/time -v` reports 1,438,836 KiB |
| Generate to first usable map | 86.12 s. `WorldGenTask` currently publishes only the finished `World`, so there is no earlier map until step 3. |
| Atlas capture | `build/preview-baseline/seed90-512.ppm` (and `.png`) |

The benchmark uses `tests/support/test_assets.hpp` rather than runtime
definitions. Its synthetic blocks and sedimentary/aquifer-bearing rocks run the
same CPU generation path (height, climate, rivers, features, hydrology) without
a device. Foliage and shipped-art comparisons still need the app or a real save.

Peak memory is not monotonic in map area on this build. The same seed and asset
fixture measured 15.0–15.7 s and 1.50–1.54 GiB at 128 × 128, then 54.7 s and
0.49 GiB at 256 × 256. The 128 × 128 case appears to hit a temporary hydrology
allocation path that the larger run does not. Keep it as a lead for the step 9
temporary-array audit rather than assuming a fixed bytes-per-region figure.

### Distinct preview quantities

Recorded before the step 2 layout change:

| Quantity | Current value |
| --- | --- |
| World regions | 512 × 512 |
| Tiles per region | 128 × 128 (`WorldWrap::RegionSize`) |
| Preview widget | Full root anchor, 1280 × 720 logical pixels at 1× UI scale (the current settings and info panels draw over it) |
| Drawable pixels | 1280 × 720 (default `Platform` window, no high-DPI scale) |
| Overview sampling | The widget's current stride table selects one sample per 7 region columns at zoom 1, about 74 × 74 samples |

These are deliberately separate numbers: panel size, drawable pixels, region
count, terrain tiles and sampling density must not be conflated in the rework.

The current selection is region-only. `WorldPreview::getSelectedRegion` returns
a `Region`, `CreateWorldState` copies its `coord` into `WorldMeta::startRegion`,
and both `prepareWorldEntry` and the initial gameplay camera add half a region
(`RegionSize / 2`) to that coordinate. Step 8 replaces this with the exact
canonical tile without changing legacy region-only saves.

### Representative sites

Chosen near the map centre where possible so later captures can reuse one
recognizable area. Tile positions are the centre of the region.

| Feature | Region | Tile centre | Detail |
| --- | --- | --- | --- |
| Coast with river mouth | 175, 273 | 22464, 35008 | delta mouth |
| Dry depression | 255, 255 | 32704, 32704 | dry basin, no salt pan |
| Swamp | 252, 238 | 32320, 30528 | wet core of a wetland province |
| Marsh | 252, 239 | 32320, 30656 | adjacent fringe of the same province |
| Polar site | 154, 482 | 19776, 61760 | −40 °C, ice grave |
| Volcano | 239, 234 | 30656, 30016 | exposed cone and vent |
| Sea ice | 287, 46 | 36800, 5952 | northern shelf |

The atlas at `build/preview-baseline/seed90-512.png` marks water, land relief,
rivers, wetlands, sea ice and volcanoes per region. It is a diagnostic image,
not shipped art. 24 × 24 and 64 × 64 worlds were used for fast seed and feature
selection before the 512 run. Rare-feature control worlds and recorded fixtures
remain the ones in [Terrain fixtures and field observations](world-generation-v1.md);
world-seam behavior is covered by the existing `wrap_*` generation tests and by
the transform's canonical-axis cases.

### One CPU projection

`src/game/world/preview/preview_transform.hpp` now owns the projection used by
drawing, hover and click:

- `fitWorld(panel, margin, mapWidth, mapHeight)` subtracts the margin on every
  side, uses `min(availableWidth / mapWidth, availableHeight / mapHeight)`, and
  centres the resulting rectangle inside the panel.
- `centered(panel, centreX, centreZ, pixelsPerUnit, …)` keeps an unwrapped
  centre so regional navigation can cross either seam.
- `unitAt` inverse-projects through the actual draw rectangle and floors the
  result. Right and bottom edges are exclusive, so a margin click has no
  target.
- `canonicalRegionAt` and `canonicalTileAt` wrap with `WorldWrap` for lookup and
  storage. A zero-period axis stays bounded and rejects an outside column.

`WorldPreview` builds the projection from its current scroll and zoom each
frame and uses it for the terrain/river matrix, hover, click, debug highlights
and cache culling. The old drawing path added half a region to the translation
while hover floored the unshifted coordinate; both now use the same origin, so
a drawn cell covers exactly the pixels that select it. Step 2 replaced the old
widget's per-frame scroll normalization and zoom bands with the navigation
state below.

### Verification

`ctest --test-dir build -R preview --output-on-failure --no-tests=error`

| Case | Coverage |
| --- | --- |
| `game.world.preview_transform_fit_roundtrip` | Square, wide and tall worlds; tile-centre round trips; corner pixels; exclusive right/bottom edges; margin clicks; translated panels; high-DPI drawables |
| `game.world.preview_transform_high_dpi_matches_logical` | A 2× drawable preserves the same normalized mapping |
| `game.world.preview_transform_canonical_axes` | Negative columns, one full period, diagonal seam crossing, and a legacy bounded-Z world |
| `game.world.preview_transform_regional_center_stays_unwrapped` | Regional centre, one-period translation, panel clipping and floored selection |

**Outstanding device check:** the agent environment has no display or GPU, so
the menu itself was not captured. Manual check: launch the app, Generate, then
compare the hover/selection highlight with the coast around region 175, 273 at
1× and high DPI. The CPU cases above cover the coordinate contract.

## Step 2 implementation (2026-12-03)

`src/game/world/preview/preview_navigation.hpp` owns the three views and their
transitions without a UI, renderer or platform dependency. `WorldPreview` only
feeds it pointer events and draws its resulting transforms.

- **World** is fitted with `PreviewTransform::fitWorld` and a UI-scaled margin,
  so it can no longer scroll or zoom. **Regional** is centred on an unwrapped
  region coordinate at 24 logical pixels per region; the later refinement pass
  adds a cursor-anchored 4× to 1× zoom on that base scale. **Site** holds a fixed
  4 × 4-region footprint centred on an unwrapped terrain tile and owns the one
  canonical pin. Mesh drawing and regional hover use region columns; the site
  pin and hover use terrain tiles. The closer views still draw the existing
  region mesh at their new scales; steps 4–7 replace it with the raster maps.
- A left press starts a click-release gesture. A release within
  `4 × uiScale` pixels of the press advances exactly one view (World → Regional
  → Site) and is consumed; a new press is required for the next step. Crossing
  the threshold pans only the regional view, cancels a world/site click, and
  ends a drag without drilling down. Wheel input is consumed inside the map;
  it zooms the regional view and leaves the world and site scales fixed.
- Right click in the site clears the pin and restores the regional centre the
  player was examining; right click again returns to the fixed world frame. The
  side-panel **BACK** button follows the same path. Entering site always opens
  with no pin; a click inside that neighbourhood places or replaces it.
- `CreateWorldState` reserves a 6-column settings panel, the remaining
  13-column map viewport and a 5-column contextual panel, with the root grid
  highlight off. The map is the first child so a drag that starts on it keeps
  receiving moves across the side panels, while clicks outside its rectangle
  fall through to the controls. The side panel still reports the hovered
  region. `Generate` resets the whole selection and gates the map; `Choose` is
  enabled only while the current finished world has a pin and entry is not
  already running.

### Step 2 verification

`ctest --test-dir build -R preview --output-on-failure --no-tests=error`

| Case | Coverage |
| --- | --- |
| `game.world.preview_navigation_click_advances_one_view_per_gesture` | One click advances one view; the completing release is consumed; site pin placement and replacement |
| `game.world.preview_navigation_drag_pans_only_regional` | World/site drags cancel drill-down; regional drag pans and ends without entering a site; the wheel zooms the regional view and leaves the world/site scales fixed |
| `game.world.preview_navigation_scales_the_drag_threshold` | The drag threshold follows UI scale (6 px is a click at 2×, 12 px pans) |
| `game.world.preview_navigation_right_click_and_back_restore` | Right-click twice restores site → regional → world; Back keeps the regional centre and clears the pin |
| `game.world.preview_navigation_pin_and_hover_wrap_at_the_seam` | Regional near the seam, wrapped hover and a negative tile pin canonicalise through `WorldWrap` |
| `game.world.preview_navigation_resize_reset_and_interaction_gate` | Side-panel/margin clicks are outside the map, resize keeps view/centre/pin, the entry gate blocks input, and regeneration resets the selection |

**Outstanding device check:** no display or GPU is available in the agent
environment, so the assembled menu was not captured. Manual check: at 1× and
high DPI, click the overview, drag and release the regional map, click twice
into one site, replace the pin, right-click twice, use Back, resize the window
and press Generate during a selection. Confirm the settings/info panels never
take the map's clicks, the map never takes theirs, and Back restores the region
being examined.

## 2. Give the preview its own viewport and navigation state

- In `CreateWorldState`, reserve layout space for the settings, contextual information and actions. Put `WorldPreview` in the remaining rectangle and center the frame there. Switch off the current root grid highlight. Keep region information available in the side panel and update it from the hovered location. Use localized strings.
- Model the three views explicitly. Keep the regional center when opening a site. Clear the site pin when leaving that neighborhood. A new generation resets the entire selection. Enable Choose only for a pin belonging to the current finished world. While world entry is running, consume repeat confirmations.
- Use a click-release gesture for drill-down, with a small UI-scaled drag threshold. Crossing it pans only in the regional view. Consume the release that completes a transition so one click advances exactly one view. Wheel motion leaves the world and site scales fixed; the refinement pass adds regional zoom. Clip drawing and hit-testing to the map area.

**Verify.** Drive the transition logic with synthetic pointer events. Exercise click, drag/release, right-click twice, clicks on settings, pin replacement, resize and regeneration. In the actual menu check that controls and map never compete for the same click and that Back restores the location the player was examining.

## 3. Publish coherent generation milestones

- Extend `WorldGenerator::generate` with an optional progress sink, preserving headless and load callers. `WorldGenTask` already owns a worker and cancellation flag. Its current progress value never advances. Give each run an identity and publish a small stage result only after the workers producing its fields have finished. The UI drains results during update and remains responsive.
- Show a plain, zero-depth water frame immediately on Generate. Publish relief after height, climate after humidity/temperature, provisional waterways after coarse routing, and biome/vegetation/landmark colors when feature classification has populated them. Label the long hydrology pass while the last coherent map stays visible. Publish the final shores, lakes, rivers and land labels only after hydrology retries and relabeling finish. Derive displayed stages from real work. Let small worlds finish immediately.
- At each barrier produce an owned, compact raster or reduced array of the fields needed to draw that stage. Once published it is immutable. A `const World&` into the actively mutating generator is unsafe. The finished world can be shared once ownership transfers. Bound pending image bytes, coalesce obsolete work and give the final result priority. On resize retain the last coherent image until a replacement fits. Tag requests with generation and viewport revisions so late jobs cannot overwrite it.
- Make completion, failure and cancellation observable. On exit or restart cancel the owner's jobs, retire their callbacks and release their inputs after their workers finish. Keep completion delivery and GPU work on the owning UI/render thread.

**Verify.** Use a synchronized test sink to stop the worker at a milestone, consume it, then resume. Assert stage order, initial water, immutable earlier pixels and agreement of final classifications with the completed world. Exercise cancellation during hydrology, a second generation, resize with a late image, failure and leaving the menu. Compare fixed-seed generation output with progress enabled and disabled.

## Step 3 implementation (2026-12-03)

`src/game/world/preview/preview_stage.*` owns the published stages and
`world_generation_task.*` owns their delivery. The generator still has no UI
dependency, and callers that pass only settings, assets and a cancellation
predicate keep the previous synchronous behavior.

- `WorldGenerator::generate` takes an optional `PreviewStageSink`. The sink
  stamps a run identity and receives `PreviewStage` by value, so no stage can
  point into `tempWorld` or a `Region` that a later pass mutates.
- `PreviewStage` stores one compact `PreviewCell` per region (height, humidity,
  temperature, land height, biome/land/vegetation, feature mask, river flow and
  water flags) plus an optional shared `RiverMesh`. Hydrology is a label-only
  milestone. Water is a plain frame with only dimensions.
- Stages are published at real barriers: Water before any pass, Relief after
  `generateHeight` and its worker jobs, Climate after humidity and temperature,
  Waterways after coarse river routing, Biomes after feature classification,
  Hydrology before the refinement loop, and Final after retries, relabeling and
  refined river previews. Coarse and biome stages share one river mesh.
- `WorldGenTask::start` returns a monotonically increasing run identity, clears
  earlier pending stages and joins any previous worker. The worker enqueues
  `shared_ptr<const PreviewStage>` results; `update` drains them and emits
  `onStage` on the calling UI thread, then `onFinished`, `onFailed` or
  `onCancelled`. Failure text and the finished `World` stay mutex-protected.
- Pending stages are bounded to 64 MiB. Overflow drops the oldest queued stage;
  a Final stage clears the queue so an obsolete frame cannot win. Stages from a
  replaced run are rejected by identity.
- `CreateWorldState` shows the water frame in the Generate click itself, then
  updates the localized status label from each milestone. Hydrology keeps the
  last coherent map visible; completion installs the finished `World`.
  `WorldPreview` draws the owned reduced cells through its existing mesh path,
  rebuilding from the retained stage on resize instead of touching generator
  state. The session's existing cleanup joins the worker and retires its sink.

### Step 3 verification

`ctest --test-dir build -R preview --output-on-failure --no-tests=error`

| Case | Coverage |
| --- | --- |
| `game.world.preview_stage_publishes_coherent_milestones` | Seed 90, 4 × 4: exact stage order, initial water, run identity, cell count per stage, final classifications against the completed world, and immutability of earlier relief |
| `game.world.preview_stage_barrier_pauses_and_resumes` | A synchronized sink stops the worker at Relief, the test consumes the owned stage, then resumes through Final |
| `game.world.preview_stage_cancels_during_hydrology` | Cancellation at the hydrology milestone returns no world and never publishes Final |
| `game.world.preview_stage_generation_matches_without_sink` | Seed 93, 4 × 4: regions, water and rivers are identical with progress enabled and disabled |
| `game.world.preview_stage_task_delivers_on_the_update_thread` | Stage delivery and completion run on the calling thread, with the run identity and final result intact |
| `game.world.preview_stage_task_rejects_stale_run` | A second start clears the first run's queue and no stale stage is delivered |

**Outstanding device check:** no display or GPU is available in the agent
environment. Manual check: press Generate on a large world and confirm the
water frame is immediate, relief and climate appear before the long hydrology
label, Generate stays disabled until the finished map arrives, a failed world
restores the previous map with a readable message, and leaving the menu during
generation returns without stalling. Resize during generation to confirm the
current stage is rebuilt from the retained cells.

## 4. Draw cached rasters from the generated terrain

- Build a CPU rasterizer that takes a view footprint, sample budget and stage/finished inputs. Share color and feature rules across views. Keep BGFX and UI dependencies out of sampling tests. For the atlas, aggregate region fields into the fitted image, including fractional coverage when multiple regions map to a pixel. Use a cheap broad pass and spend additional samples near mixed coasts, lake edges and strong relief. Exact sampling of every tile of a large world is infeasible.
- Resolve ambiguous final shore pixels against the game's generated surface and connected water. Look at `TerrainSampler`, `SurfaceSampler`, `GeneratedHydrology::refinedLakeCoverage`, `uniformWater` and `waterAt`. Lake counts can identify candidate areas for refinement, but cannot locate a bank within a region. A low elevation can be a dry depression. Use the same sampled boundary for the fill and its outline. Clip lines at the frame and sample neighbors across world seams when evaluating edges.
- Start the closer views with a small palette per surface family, two or three relief tones from neighboring heights, and narrow outlines at meaningful boundaries. Keep shared sampling halos around raster tiles so slope tones and outlines meet across them. Audit polar snow and ice against the initial world day used by gameplay.
- Upload changed RGBA pixels to a reusable texture on the render thread and draw one clipped quad for the overview. `RenderTarget::drawSprite` currently takes a resource key. Use the existing textured draw path or a narrow runtime-texture command with explicit ownership. CPU jobs own their pixel buffers through upload. Keep queued handles and shader properties valid through submission. Redraw an idle frame from the cached texture. A 1024² RGBA8 image is 4 MiB per copy, so account for CPU, staging and GPU copies separately.

**Verify.** Compare a full raster with the same area assembled from tiles, including a seam. At a fixed seed compare exact column samples on both sides of shores, lake islands and dry depressions against the raster at its advertised scale. Inspect a shoreline at native panel resolution. Instrument an idle menu, resize repeatedly and exit mid-upload. Idle frames should cause zero terrain resampling or texture uploads.

## Step 4 implementation (2026-12-03)

`src/game/world/preview/preview_raster.*` is a CPU-only rasterizer. It takes a
half-open region-space footprint, output pixel dimensions and an optional
exact tile sampler. `WorldPreview` supplies the footprint and pixels; tests
supply synthetic cells or a generated world. There is no bgfx or UI dependency
in the sampling path.

- The broad pass area-weights every region cell into the pixels it covers, so a
  fitted atlas averages fractional coverage when regions share a pixel and
  repeats a cell when a region spans several. Surface families, depth bands,
  dry-basin and sand tones, snow tinting and three relief tones come from one
  shared palette (`preview_raster::classifySurface` / `surfaceColor`), ready
  for the closer maps in steps 6 and 7.
- Ambiguous pixels and cells carrying `LAKE`, `OASIS`, `SWAMP`, `MARSH` or a
  refined preview river spend additional exact samples. The request bounds the
  refined-pixel count, and the result keeps the same sampled water mask for
  both the fill and its one-pixel outline. Neighbour lookups cross X, and Z
  when the world wraps, so the overview has no false seam line. A low elevation
  stays dry when the region is a `DEPRESSION`; water is never inferred from
  height alone.
- For a finished world the production sampler uses the published connected
  water (`GeneratedHydrology::previewWaterAt`) and the region's generated
  ground height. This avoids a 5x5 `TerrainSampler` capture per probe. If the
  exact mask is still missing, the region's published water wins, so a coast
  cannot be erased by an uncached footprint. `SurfaceSampler` remains the
  oracle in the generated test rather than a per-pixel UI dependency.
- `WorldPreview` builds the World view once per generation stage or finished
  world, and again only when the quantized long side changes (64–1024 pixels,
  32-pixel steps). It uploads RGBA8 pixels to one reusable texture and draws a
  single clipped quad; an idle frame does no terrain sampling or texture
  upload. Hover and pin highlights are separate overlays. Regional and site
  views keep the existing mesh path until steps 6 and 7 replace them. The
  fitted image is built on the owning UI thread; the worker-owned tile buffers
  described in the design belong to the streamed closer maps.
- Polar snow uses the generated features and annual temperature; auditing the
  tint against the initial gameplay day is left to step 5, which owns snow, ice
  and atlas symbols.
- `RenderTarget::drawTexture` carries a caller-owned `bgfx::TextureHandle` and
  size through the existing sprite program, so no resource key is invented for
  a runtime image. The widget owns the handle until the command is submitted
  and destroys it with the widget.

### Step 4 verification

`ctest --test-dir build -R preview --output-on-failure --no-tests=error`

| Case | Coverage |
| --- | --- |
| `game.world.preview_raster_matches_tiled_assembly` | A 12 × 10 synthetic world rasterized whole, in two halves, and shifted by half a period across the X seam matches channel-for-channel (tolerance 1) |
| `game.world.preview_raster_refines_feature_areas` | A dry lake region with only a `LAKE` flag spends exact samples and paints the wet half and dry bank at the expected pixels |
| `game.world.preview_raster_keeps_dry_depressions_dry` | A low `DEPRESSION` with an always-wet tile callback still produces no water and the dry-basin tone |
| `game.world.preview_raster_keeps_published_water_when_exact_mask_is_missing` | A fully wet region whose exact callback returns dry keeps its published water |
| `game.world.preview_raster_outlines_water_land_boundary` | Interior land keeps its flat tone; the water and land pixels on a shared boundary are darkened by the same sampled mask |
| `game.world.preview_raster_generated_shores_match_exact_columns` | Seed 90, 8 × 8: a lake/river region is rasterized at 32 px and homogeneous 3 × 3 exact `SurfaceSampler` columns agree with the raster's water mask on both sides |

The generated case runs a real hydrological world (about 10 s here), so it
carries a 30 s CTest timeout instead of the 10 s synthetic budget.

**Outstanding device check:** no display or GPU is available in the agent
environment. Manual check: Generate a world, inspect a coast, lake island and
dry depression at native panel size, then resize repeatedly and leave the menu
while a raster is being uploaded. Confirm an idle menu performs no resampling
or texture uploads (frame capture or Tracy), the overview has no vertical seam
line, and the first regional/site view still draws correctly through the
retained mesh path.

## Step 5 implementation (2026-12-03)

`src/game/world/preview/preview_symbols.*` names the world-anchored geometry;
`preview_raster` projects and draws it on top of the surface pass. The new
`rasterize` switch (`Request::drawSymbols`) is off for the synthetic raster
cases and on for `WorldPreview`, so the existing tiled-assembly guarantees are
unchanged.

- Volcanoes use `landforms::volcanoOwnerForCell`, the same deterministic
  centre, outer radius, rim and summit form that shapes terrain. The cone is
  sorted before other marks by summit height, drawn as two shaded facets with a
  caldera, and gains a snow cap from the region's generated climate.
- Ridge maxima are sampled from the local 3 × 3 region heights. Candidates are
  ranked by height plus local relief, then thinned by projected spacing so the
  tallest peaks survive at every frame size. Each mark is an angled two-facet
  peak with an optional snow cap.
- Forests use deterministic per-region candidates thinned by projected
  spacing. Cold/high forest draws conifer clusters and warm/rainforest draws
  broadleaf clusters; marsh draws an open-water stroke with reeds, and swamp
  draws a wetter understory with grouped crowns.
- Sea ice gets deterministic open-water cracks when a region projects to at
  least 3 × 3 pixels. Ice sheets keep their continuous pale fill and receive a
  distinct blue-grey edge against the neighbouring surface.
- Landmark trees (massive species such as the elder) have no billboards, so
  `WorldPreview` places them with `placeTreeLandmarks` and gives them one
  generic world-anchored silhouette. The mark is sized from the species' crown
  radius and drawn identically for every landmark, as agreed for this step.
- Final reaches are copied from `GeneratedHydrology::previewRiverSegments` and
  stitched into continuous polylines across both seams. A reach's full width in
  tiles projects as `width × pixelsPerRegion ÷ 128`. `preview_symbols` fades a
  reach in from `0.35` pixels and treats it as solid from `1.25` pixels; below
  the cutoff it is omitted. Confluences and delta distributaries stay separate
  connected paths.
- Every symbol checks its projected bounds against `image.wet` and an
  occupancy grid shared by all earlier marks. A cone, peak or tree cluster that
  would cover water or an accepted mark is skipped. Rivers populate the same
  grid, so land marks do not cover a river mouth.

### Step 5 verification

`ctest --test-dir build -R preview --output-on-failure --no-tests=error`

| Case | Coverage |
| --- | --- |
| `game.world.preview_rivers_project_and_fade_with_scale` | Records the 16-tile example: `0.75` px at 128 regions (visible subpixel stroke) and `0.046875` px at 2048 regions (omitted); a 4-tile reach at 128 regions is also omitted. A synthetic 768-pixel render shows the visible stroke and leaves the omitted land untouched. |
| `game.world.preview_symbols_anchor_to_terrain_and_avoid_water` | A dry volcano mark lands on the generated owner centre through `volcanoOwnerForCell`; a volcano flag on a one-region strait is suppressed and the water pixels stay in the water palette. |
| `game.world.preview_landmark_symbols_carry_species_shape_and_rotation` | Superseded the generic landmark-symbol case: the same species/variant at different quarter turns gets distinct reduced shapes while keeping world anchors and scale. See [step 8](world-preview-refinement.md#step-8-implementation-2026-12-04). |
| `game.world.preview_wetlands_and_ice_draw_readable_marks` | Sea ice carries dark open-water cracks, marsh and swamp leave grouped marks, and a cold summit keeps a pale snow cap. |

The synthetic cases use flat region cells; no generated world is needed. The
generated shore case from step 4 still runs, so exact shoreline sampling and
the new symbol pass are exercised together.

**Outstanding device check:** no display or GPU is available in the agent
environment. Manual check: Generate seed 90 at 512 × 512 and inspect region
175, 273 (river mouth) and 239, 234 (volcano) at pocket, default and maximum
frame sizes. Resize the menu and use Back to confirm symbols stay on the same
world anchors; check a marsh/swamp pair, sea ice and an ice sheet together at
native size; and confirm a narrow reach fades out at the recorded cutoff rather
than turning into a false continuous line.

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

## Step 6 implementation (2026-12-03)

`src/game/world/preview/preview_regional.*` owns the streamed regional
view. It has no bgfx or UI dependency: the widget supplies a rasterizer
callback, and headless tests drive the same plan synchronously.

- The regional scale stays at `PreviewNavigation::RegionalPixelsPerRegion`
  (24 logical pixels per region) and both axes use the same world unit, so
  wide and tall panels cover the same area per pixel. A 768-pixel square
  panel covers 32 × 32 regions at 1× UI scale.
- `preview_raster::Request::samplesPerRegion` selects the closer-map path.
  The streamed builder asks for one probe per two display pixels (at least
  6 × 6 per region), so the exact published water mask follows the real
  coastline and lakes instead of a 32-tile lattice. Surface colour and water
  coverage interpolate at display resolution. The sample lattice is anchored
  to world tile zero, so a streamed tile and a full-view render use identical
  samples. Outlines follow the same interpolated coverage and ask the lattice
  about neighbours outside the tile, closing the one-pixel gap that
  independently clipped tiles would leave. Water depth interpolates the
  regional seabed height, so shelves form smooth contours instead of
  region-sized colour bands. A published-wet point whose cheap footprint is
  still dry asks the exact hydrology query, which launches the shelf survey
  instead of painting the whole region as water.
- Wetland/lake regions still contain dry shoreline columns. Their dry
  classification is bare soil, not a land palette, so the closer maps fill the
  land side of the sample grid from the nearest published-land sample and blur
  it across roughly a quarter region. Biomes therefore flow into one another
  instead of showing the 128-tile generation grid, and a publication edge no
  longer scatters yellow beach flecks along the water.
- `preview_regional::Streamer` cuts the visible view into canonical 8-region
  tiles. A tile image is cached by generation, canonical tile coordinates and
  pixels per region. Panning across a seam or returning after a full period
  reuses the same canonical image. Partial tiles at a map edge keep their
  canonical width while the unwrapped placement keeps the world period.
- Visible tiles are requested before a one-tile prefetch ring, and the ring
  is ordered towards the direction of travel. One worker builds one tile at a
  time; replacing the generation or the builder joins that work before the old
  `World` can be released. The cache is byte-bounded (96 MiB in the menu);
  evicted prefetch tiles are not rebuilt for the same view and become work
  again after a pan clears the skip set. The widget keeps only visible and
  prefetched RGBA textures on the GPU and releases evicted ones on the next
  frame.
- Each tile is published through three coarse-to-fine passes at 1/4, 1/2 and
  full resolution. One worker job finishes all three passes for a rectangle
  before claiming the next one, and the widget presents them in that order
  before moving on. The prefetch ring only builds the coarse pass and is
  refined when it enters the viewport.
- A matching coarse surface from the region cells is drawn first and remains
  visible wherever a tile has not arrived. It uses the same palette but no
  symbols, so a fast drag never leaves a blank strip.
- Rivers come from `GeneratedHydrology::previewRiverSegments` (the published
  reach spans) and keep a 1.25-pixel minimum stroke in this view, so a narrow
  stream is not lost between 32-tile probe points. The pass culls each segment
  against the tile before drawing. Two separated reaches stay distinct and a
  mouth is drawn on the actual final span rather than at a region centre.
- Closer maps set `Request::overheadSymbols`: volcanoes draw a ring and
  caldera at the generated owner centre, peaks become rounded rock marks,
  forest crowns use aggregated canopy ellipses, and landmark trees keep the
  same generic crown. Local maxima and per-region forest candidates are not
  thinned by the whole viewport, so the same mark appears from every tile that
  covers it.

### Step 6 verification

`ctest --test-dir build -R preview --output-on-failure --no-tests=error`

| Case | Coverage |
| --- | --- |
| `game.world.preview_regional_tiles_cover_the_view_across_both_seams` | 32 × 32 wrapped world at the X/Z corner: 5 × 5 visible tiles cover 32 regions with no gap, wrapped canonical ids, a full-period pan reuses the same ids, wide/tall panels keep square world units, and a bounded-Z world rejects tiles beyond its rows |
| `game.world.preview_regional_cache_reuses_by_source_scale_and_bounds_bytes` | Same canonical tile returns the same image serial, a repeat view builds nothing, a new UI scale is a new key, a new generation clears the cache, and cache bytes/high-water stay within the 48 KiB test budget while prefetched tiles are evicted |
| `game.world.preview_regional_visible_precedes_prefetch_and_reversal_reorders` | Visible tiles are built before the ring, the ring leads east when panning east and west after reversal, and a one-tile budget never starts with old prefetched work |
| `game.world.preview_regional_samples_interpolate_a_continuous_coast` | 4 × 4 samples put every row's shoreline at the same display column; four 96 × 96 quadrant tiles match the full 192 × 192 render channel-for-channel (tolerance 1) including shared edges and water masks |
| `game.world.preview_regional_narrow_rivers_stay_readable` | Two four-tile reaches that the 32-tile probe lattice cannot see remain distinct on the surface pass, keep at least a two-pixel visible stroke, and leave land between them |
| `game.world.preview_regional_overhead_marks_center_on_terrain` | The overhead volcano puts its dark caldera on the generated owner centre while the atlas silhouette keeps the angled peak |
| `game.world.preview_regional_dense_samples_round_lakes_without_beach_flecks` | A circular exact shoreline sampled per two display pixels stays round in sixteen directions (edge spread under 0.45 region) and the whole frame contains no yellow beach fleck |
| `game.world.preview_regional_blurs_biome_boundaries` | A forest/desert boundary produces a broad intermediate colour band instead of a hard 128-tile region seam |

The cases use synthetic 4 × 4 to 32 × 32 region worlds so tile planning,
cache bounds and raster seams stay deterministic and headless. The generated
shore test from step 4 continues to cover a real hydrological world.

**Outstanding device check:** no display or GPU is available in the agent
environment. Manual check: Generate seed 90 at 512 × 512, open the regional
view and pan east/west, north/south and across the corner, then return after a
full world period. Compare the coast around region 175, 273 and the volcano at
239, 234 with the atlas. Reverse direction quickly and confirm no blank strip,
stale tile or duplicated tree appears. Inspect two nearby rivers, a marshy
pair and sea ice at 1× and high DPI. Record worst frame time, visible tile
latency and the cache high-water mark from `Streamer::stats()` (or the texture
count) on the named build.

## 7. Resolve the fixed neighborhood and exact pin

- Center the footprint on the clicked world location, even between regions. Start with four region sides in each direction and fit that square to the panel. Keep its center and extent fixed during inspection and resize. At this size the footprint spans 512 × 512 tiles. Its first 16 × 16 samples per region yield only a 64 × 64 image. Use that for a quick first pass and progressively refine toward the drawable or single-column resolution over this bounded area.
- Use real local material, water, snow/ice, canopy and landmark footprints. Follow the initial-day tree placement/landmark inputs used by world entry for individually visible crowns. Inverse-project the click independently of the raster grid. Store the canonical tile and place the pin at its projected center. Read the exact column for hover/selection feedback without blocking input on a whole-patch refinement. Tie asynchronous feedback to the current pin.
- Preserve access to every tile even when the drawable is smaller than the patch in one dimension. For example, shrink the initial footprint to fit one pickable tile per logical pointer unit on small windows, then keep it fixed for that visit. Verify edge tiles remain reachable after resize, using precise pin nudging if the resized viewport needs it.

**Verify.** Put a one-tile bank beside water, choose either side and compare pin coordinates with exact columns. Click multiple tiles that share one coarse texel while refinement is pending. Check all four edges, wrapped corners, an exposed vent and sea ice. A second click moves the pin, drag never moves the neighborhood, and Back restores the previous regional center.

## Step 7 implementation (2026-12-03)

`src/game/world/preview/preview_site.*` owns the progressive, bounded site
raster; `PreviewNavigation` owns the fixed footprint and exact pin. The module
has no bgfx or UI dependency: the widget supplies the rasterizer, and headless
tests drive the same plan synchronously.

- The site footprint is four regions (512 × 512 tiles) when the map panel is
  at least 512 logical pixels on its shorter side. On a smaller window it
  shrinks once, when the visit opens, to `floor(min(panelWidth, panelHeight))`
  tiles so every tile still owns at least one logical pointer unit. The
  centre and extent then stay fixed for that visit, including across resizes;
  a rectangular panel letterboxes the square and its margins are outside the
  map for drawing and hit testing.
- The tile transform is the only pin authority. A click inverse-projects
  through the actual square at terrain-tile resolution, independent of the
  raster grid, floors the unwrapped column and canonicalises it through
  `WorldWrap`. The pin is drawn at that canonical tile's projected centre, so
  several tiles that share a coarse texel still select their own columns while
  refinement is pending. Dragging never moves the footprint; the next click
  moves the single pin.
- `preview_site::makePlan` starts at 16 samples per region (64 × 64 pixels for
  four regions), then doubles the sample lattice and image side until the
  drawable resolution or one probe per terrain tile, capped at 128 samples per
  region. The coarse level is built immediately on the calling thread; the
  remaining levels run on one worker and replace the immutable image as they
  finish. Wide views keep square world units and high-DPI scaling raises the
  texture size without spending probes below one per tile.
- Each level uses the shared sampled rasterizer, so the site shows the real
  local material, exact published water and coastline, snow and ice, river
  reaches and wetland marks. `Request::individualTrees` replaces the atlas's
  per-region canopy clusters with the generated ordinary-tree billboards.
  `WorldPreview` builds those billboards lazily for the visible site (and one
  region of crown overhang) with `TerrainNeighborhood::capture` and
  `regionBillboards`, scales each crown to `save_catalog::NewWorldStartDay`
  with the same soil growth rate as world entry, and keeps the massive-tree
  landmarks from `placeTreeLandmarks`. River paths, landmark crowns and tree
  anchors are re-anchored to the copy nearest the site centre, so a visit
  across either seam shows the same geography as the regional view.

### Step 7 verification

`ctest --test-dir build -R preview --output-on-failure --no-tests=error`

| Case | Coverage |
| --- | --- |
| `game.world.preview_site_footprint_fits_panel_and_shrinks_on_small_windows` | Four-region footprint and scale on a 600-pixel panel; resize keeps the visit extent and centre; a 300-pixel visit shrinks to 300 tiles at one pixel per tile; growth keeps that extent; a rectangular panel letterboxes the square and rejects margin clicks |
| `game.world.preview_site_plan_refines_from_coarse_to_display_resolution` | 16 → 32 → 64 → 128 samples and 64 → 512 pixel levels for a four-region site; high DPI raises the image to 1024 without exceeding one probe per tile; a 256-pixel panel stops at 64 samples; a tiny footprint still starts at the 16-sample pass |
| `game.world.preview_site_streamer_publishes_progressive_levels` | The coarse level is immediate; the worker/pump publishes each later level with matching sizes; a new centre restarts at the coarse pass and rejects the old serial; a source replacement clears the image until the next view |
| `game.world.preview_site_pin_mapping_is_independent_of_pending_refinement` | A site centred between regions; ten consecutive tiles inside one coarse texel each select their exact column before refinement; a bank and the adjacent water column differ by one canonical tile; the second click moves the one pin |
| `game.world.preview_site_draws_individual_tree_billboards` | One initial-day tree mark changes a small canopy footprint and the atlas cluster pass does not also draw the surrounding forest cell |
| `game.world.preview_site_edges_and_wrapped_corners_stay_reachable` | A 300-tile visit opened near the corner; all four just-inside edge pixels select the expected wrapped column and row; letterbox clicks outside a wide panel's square are not consumed and cannot move the pin |

The cases use synthetic cells and plans, so no device or generated world is
needed. The generated shore, symbol and regional cases from steps 4–6 continue
to cover the shared raster path.

**Outstanding device check:** no display or GPU is available in the agent
environment. Manual check: Generate seed 90 at 512 × 512, open region 175, 273
(river mouth) and click into the site; confirm the coarse image appears at once
and sharpens without delaying clicks, the pin stays on the exact bank column
while levels arrive, and the tree crowns match the world-entry placement.
Repeat at a small window (footprint shrinks) and high DPI, click all four
edges, a wrapped corner, an exposed vent at 239, 234 and sea ice at 287, 46,
then move the pin and use Back to restore the regional centre.

## 8. Carry the selected tile through world entry and saving

- Pass the pin by value through the Choose callback and async preparation. Add an optional canonical start tile (X/Z) to `WorldMeta` and its JSON codec. Derive `startRegion` from that tile for existing region consumers. Update `save_catalog::create` and the temporary metadata passed to `prepareWorldEntry` together so the slot and the prepared result describe the same start.
- Share the initial horizontal position between entry preparation, the initial camera, and the region/chunk focus. Sample surface height at the selected column and keep the existing vertical camera clearance and water/ice/snow conventions. All surfaces accept confirmation at the chosen coordinates. Saved camera position retains priority on resume. A region-only save with no camera still opens at its region center. Check development fixtures that intentionally use region centers separately from production entry.

**Verify.** Round-trip a noncentral tile in metadata. Exercise a legacy region-only save, a save with a camera, both seams, open sea and a volcano. From the menu choose a known off-center bank, enter gameplay and verify the camera's starting X/Z and sampled surface against the pin. Travel, save and reload to verify the resumed position. A failed or repeated confirmation must leave the creation screen recoverable and avoid duplicate slots.

## Step 8 implementation (2026-12-03)

`WorldMeta` now carries an optional canonical `startTile` and derives
`startRegion` from it for every existing region consumer. The chosen site pin
is passed by value into the Choose worker, so the slot metadata, the prepared
entry and the initial camera all describe the same column.

- `WorldPreview::getSelectedTile` returns the canonical tile under the pin.
  Choose copies it into a local `WorldMeta`, prepares the entry from that value
  and calls `save_catalog::create` with the same start region and tile.
  `create` derives the region from the tile, so the two cannot disagree.
- `WorldMeta::startTile` is written only when present. Legacy region-only
  worlds keep their `startRegion` and serialize without the new key; unknown
  keys still round-trip through `extra`. A stored tile is reduced into the
  world period on load and then supplies `startRegion`.
- `WorldMeta::startColumn()` is the single horizontal start authority: the
  selected tile, or the centre tile of `startRegion` for a legacy save.
  `prepareWorldEntry` samples that column's generated ground and water surface,
  and `startCameraXZ` puts the camera at the centre of the same column. The
  camera keeps the existing `surface + 10` clearance, polar snow depth,
  water/ice surface convention and saved-camera priority. Region and chunk
  focus follow the same camera position.
- The entry preparation moved to `states/world_entry.cpp` so the CPU-only
  sample path can be driven headlessly with the same production function.
  Development fixtures that deliberately use a region centre are unchanged.

### Step 8 verification

`ctest --test-dir build -R 'preview|start_tile' --output-on-failure --no-tests=error`

| Case | Coverage |
| --- | --- |
| `game.save.start_tile_metadata_roundtrip` | A noncentral tile survives JSON, `startRegion` is derived from it, a saved camera survives, and a legacy region-only file has no tile and falls back to the region centre |
| `game.save.start_tile_seams_share_the_camera_column` | Tiles on the west/east and north/south seams stay canonical and the camera sits on the same column; a legacy region-only meta uses its centre |
| `game.save.start_tile_save_catalog_keeps_the_pin` | `save_catalog::create` stores the tile and derives the region from it even when the caller passes a different region; listing reloads both; a region-only create stores no tile |
| `game.save.start_tile_generated_entry_samples_the_pin` | Seed 90, 6 × 6: an open-sea pin and a volcano pin sample the exact selected column, a legacy region centre uses the centre column, a saved camera suppresses the start surface, and the wrapped far corner samples correctly |

The generated case uses the shipped definitions and needs more time than the
synthetic metadata cases, so it carries a 60 s CTest timeout.

**Outstanding device check:** no display or GPU is available in the agent
environment. Manual check: Generate seed 90, open the site around region 175,
273 (river mouth), put the pin on a known off-center bank, choose, and confirm
the camera starts on that tile and just above its surface. Repeat with an open
sea tile and the volcano at 239, 234. Save, travel, reload and confirm the saved
camera wins; then create a region-only fixture world and confirm it opens at the
region centre. Check both seams, a failed Choose and a repeated Choose (no
duplicate slot, creation screen still usable).

## 9. Add independent width and height controls

This step records the original 2048-region cap and the initial independent
sliders. The [follow-up](world-preview-refinement.md) records the current
6128-region cap and the coupled dimension controls.

- In the creation settings use two existing `Slider` widgets, horizontal, with visible numeric values in **regions**. Each axis runs from 128 through 2048 inclusive, step 16, giving 121 legal values. Pocket is 128 × 128 and Extra large is 2048 × 2048. Keep the current 512 × 512 default. Changing one slider only updates its axis. Generate captures both values into `WorldGenSettings::fromSeed`'s result before starting the worker. Distinguish settings for the next run from the dimensions of the displayed world.
- Audit width/depth assumptions across world generation, hydrology, decode/encode and preview allocation. A maximum square has 4,194,304 regions and 262,144 tiles per axis. Use checked wide arithmetic for allocation sizes and flattened tile keys. Budget against actual temporary arrays as well as the finished world. For example, the generator's current 16 × 16-bitset-grid river mask uses 32 bytes per region, about 128 MiB at maximum before other storage. Measure save/load memory and encoded section sizes too.

**Verify.** Test endpoints, adjacent steps, independent axes and default. Generate 128 × 128, 512 × 512, 2048 × 128, 128 × 2048 and 2048 × 2048. Include a non-power-of-two pair such as 144 × 272. Check the fit and click mapping, enter play, save, reload and inspect resulting dimensions. Record elapsed time and peak memory for the largest run on named hardware. The roughly two-minute experience discussed in design is a workload to measure.

## Step 9 implementation (2026-12-03)

`WorldGenSettings` now owns the shared region lattice
(`MinRegions` 128, `MaxRegions` 2048, `RegionStep` 16 and
`snapRegions`). `CreateWorldState` adds one horizontal `Slider` per axis, a
numeric label in regions for each, and a bounded single-line seed field.
Generate copies both slider values into `WorldGenSettings::fromSeed`'s result
at click time, so the sliders describe the next run while the displayed map
keeps the dimensions it was generated with.

- Each slider runs from 128 through 2048 in steps of 16 (121 values). The
  default remains 512 × 512, and moving one slider never changes the other.
- The seed field shows the seed that Generate will use. It accepts decimal or
  `0x` hexadecimal text, a blank field rolls a fresh seed, and malformed text
  leaves the menu usable with a status message instead of silently generating
  another world. **RANDOM** rolls a new value into the field. The same seed and
  dimensions reproduce the same world inputs.
- `TextBox` was reduced to the short single-line control this needs. It draws
  through the existing bgfx text command, measures caret positions through
  `IRenderer::measureText`, and keeps editing to ASCII/max-length text.
  Multiline layout and the old `TextLayoutState` caret contract are left for a
  later control; the field is capped at 20 bytes for a 64-bit seed.
- Both axes already flow separately through `World`/`WorldWrap`, generation,
  hydrology and `world_map.dat` (`GENS` and `RGNS` store width and height).
  The region allocation now multiplies in `size_t`. Tile/column keys already
  use 64-bit packing, so no flattened tile key is subject to the 262,144-tile
  axis limit.
- Temporary per-region arrays scale as expected: preview water takes one byte per
  region (4 MiB at maximum), lake coverage two bytes (8 MiB), and the refined
  river preview mask 32 bytes (128 MiB at maximum) for the preview pass only.
  A square maximum also holds 4,194,304 `Region` records in the finished world;
  save/load memory follows that dominant array.

### Step 9 verification

`ctest --test-dir build -R 'preview|dimension' --output-on-failure --no-tests=error`

| Case | Coverage |
| --- | --- |
| `game.world.dimension_settings_lattice_and_independent_axes` | Endpoints, adjacent steps, a non-power-of-two value, clamping, the 512 × 512 default, and changing one axis without touching the other or the derived seeds |
| `game.world.dimension_seed_field_parses_reproducible_values` | Decimal and hex parsing, whitespace, `uint64_t` maximum and overflow, blank/malformed rejection, and round-trip formatting |
| `game.world.dimension_generation_keeps_both_axes_independent` | A deliberately rectangular 8 × 12-region world with every crust family: row-major coordinates, preview cells, hydrology X/Z periods and both wrapped tile periods |
| `game.world.dimension_world_map_round_trips_rectangular` | `GENS`/`RGNS` preserve a 17 × 5 world, its rectangular settings and its row-major region coordinates |

The four dimension cases and the existing preview selection pass on the same
`RelWithDebInfo` clang build. `tests/benchmarks/preview_baseline.cpp` (seed 90,
synthetic CPU definitions, synthetic asset fixture) produced:

| Dimensions | Regions | Wall time | Peak resident |
| --- | --- | --- | --- |
| 128 × 128 | 16,384 | 15.49 s | 1,511 MiB |
| 144 × 272 | 39,168 | 32.80 s | 318 MiB |
| 2048 × 128 | 262,144 | 93.60 s | 1,278 MiB |
| 128 × 2048 | 262,144 | 74.30 s | 1,201 MiB |
| 512 × 512 (step 1 baseline) | 262,144 | 86.12 s | 1,406 MiB |

The wide and tall cases confirm that generation cost tracks region count, not
a square assumption; the peak-memory spread matches the step 1 temporary
hydrology path rather than map area.

**Outstanding device check:** no display or GPU is available in the agent
environment. Manual check: move each slider independently, confirm the labels
read the value in regions, press RANDOM, type a seed, generate 128 × 128,
2048 × 128 and 128 × 2048, then confirm the atlas fit and click mapping on each
rectangle. Enter play, save, reload and check the loaded dimensions match.
Resize at 1× and high DPI, verify the seed field's caret and clipped text, and
confirm malformed seed text leaves the previous map usable.

The 2048 × 2048 run was deferred at this step because
the measured 262,144-region cases already take 74–94 s and peak around 1.2–1.3
GiB; a linear 16× projection at 4,194,304 regions is near 20 GiB on this 27 GiB
machine. See the [follow-up measurements](world-preview-refinement.md#step-10-implementation-2026-12-04).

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

## Step 10 implementation (2026-12-03)

The preview's drawing code is independently written. No source from any
reference project was copied or translated, so there is no adapted-source
modification marker and no third-party dependency notice to reproduce. No
upstream data, art or dependency was imported; shipped pixels remain original
game artwork. The acknowledgements instead distinguish inspiration from adapted
code, pin the inspected revision, and trace each behaviour to its local
destination.

### What actually shipped

| Reference idea | Local destination | Independent behaviour |
| --- | --- | --- |
| Choochoo, `Terrain/Terrain.cs`: join contour and river segments into paths, keep branches apart, smooth only interior points. | `preview_symbols::stitchRiverPaths` in `src/game/world/preview/preview_symbols.cpp` | Published reach spans are stitched into continuous polylines across both seams. Confluences and delta distributaries remain separate paths and reach endpoints do not move. The atlas shoreline is still sampled per pixel from the wet/dry mask rather than traced as a path, so no smoothing was adopted. |
| Ryan L. Guy, `_initializeLabelContourScores` / `_computeContourScores`: index contour points spatially and score a candidate label rectangle by overlap. | `preview_raster::bboxFits` and the shared `occupied` grid in `src/game/world/preview/preview_raster.cpp` | A symbol footprint is rejected when it would cover water or an earlier accepted mark. Volcanoes, peaks, forest clusters, wetlands, landmarks, trees and rivers share the same grid. |
| Ryan L. Guy, `_getSlopeSegments`: threshold slope on land and use direction and strength to place relief marks. | `preview_raster::surfaceColor` and `drawPeaks` in `src/game/world/preview/preview_raster.cpp` | Neighbouring generated heights produce three discrete relief tones; ridge maxima ranked by height plus local relief become sparse angled peak accents (rounded rock marks in the closer views). |
| Martin O'Leary, terrain-map presentation credited by both projects. | Shared palette and raster rules in `src/game/world/preview/preview_raster.*` | Broad surface families, depth bands, restrained relief tones and narrow shore outlines keep the atlas, regional and start-site views readable without dense hatching. |

### Upstream revisions and terms

- **Choochoo FantasyMapGenerator**, revision
  `ddc5305cb29521d6987234dd88d2327fc7ba2e80` (2025-05-30), file
  `Terrain/Terrain.cs`, methods `Contour`, `MergeSegments`, `GetRivers` and
  `RelaxPath`. The README states MIT, but no `LICENSE` file exists at that
  revision; the idea was used as inspiration only.
- **Ryan L. Guy FantasyMapGenerator**, revision
  `8539eab56b188b4b546b9ab00ca04fded82e9a56` (2017-02-26), file
  `src/mapgenerator.cpp`, methods `_initializeLabelContourScores`,
  `_computeContourScores` and `_getSlopeSegments`. The project carries a
  zlib-style notice, copyright 2016 Ryan L. Guy. Because no code was copied,
  the notice is not required here and is not reproduced; the entry is an
  acknowledgement.
- **Martin O'Leary (mewo2/terrain)**, revision
  `a2511d6b673ae92f5983f3343365ba9326c03b63` (2016-08-15), `LICENSE.md`:
  MIT, copyright (c) 2016 Martin O'Leary. Both projects above credit this
  terrain-map work. No code was copied.

The full acknowledgements, including the thank-you, are in
[THIRD-PARTY-NOTICES.md](../../THIRD-PARTY-NOTICES.md#inspiration-and-acknowledgements).
The functions above carry short source comments pointing back to the upstream
revision and that section.

### Step 10 verification

| Entry | Shipped trace |
| --- | --- |
| Choochoo contour/path joining | `stitchRiverPaths` at `preview_symbols.cpp`; exercised by `game.world.preview_rivers_project_and_fade_with_scale` and `game.world.preview_regional_narrow_rivers_stay_readable` |
| Guy label-footprint clearance | `bboxFits` and `occupied` at `preview_raster.cpp`; exercised by `game.world.preview_symbols_anchor_to_terrain_and_avoid_water` and the regional overhead-mark case |
| Guy slope relief | `surfaceColor` relief tones and `drawPeaks`; exercised by `game.world.preview_raster_generated_shores_match_exact_columns` and `game.world.preview_symbols_anchor_to_terrain_and_avoid_water` |
| O'Leary terrain-map presentation | Shared `classifySurface` / `surfaceColor` rules; exercised by the raster and regional coastline cases |

**No device check:** this step changes documentation and source comments only.
The drawing behaviour is covered by the preview cases above; the device checks
already recorded as outstanding for steps 4–7 remain open.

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

## Step 11 implementation (2026-12-03)

The raster views are now the only map renderer. The old region mesh, its
zoom-dependent stride cache and both preview shaders were deleted, so the menu
no longer uploads or submits preview geometry. The authoritative
`World::rivers` paths and bounds, the generated hydrology, region relabeling
and the `RIVR` save section are unchanged; in-world terrain LOD was not touched.

### What was removed and why

| Removed | Callers traced | Replacement |
| --- | --- | --- |
| `shaders/map_preview/` and `shaders/river_preview/` source plus compiled `assets/shaders/*_preview.*.bin` | Only `WorldPreview` named `map_preview` / `river_preview` | Deleted; `generate_assets.py` removed both entries from `assets/definitions.json` |
| `WorldPreview::buildCache`, `terrainMesh`, `riverMesh`, terrain/river vertex and index arrays, `u_time`, `u_zoom`, `u_min_temp_c`, `u_max_temp_c`, `u_world_width`, `cacheDirty`, `builtRevision`, `builtViewport` | The widget's fallback mesh path after the three raster views | Deleted; World/Regional/Site each draw their cached raster and return |
| `World::riverMesh` (`RiverChunk`/`RiverMesh`) and the per-triangle chunk distribution in `generateRivers` | Old atlas river mesh, `addRefinedRiverPreview`, `preview_stage::capture` | Deleted; river tracing still stores `path` and the unwrapped `bounds` used by `RIVR` and hydrology |
| `Region::previewRiver`, `PreviewCell::PreviewRiver`, the per-region `RiverPreviewMask` array (32 bytes/region) and the refined-mask river preview squares | Old refine trigger, hover label, stage snapshots and benchmark atlas | Deleted; `regionHasRiverWater` is still consulted once per region to keep a refined river out of the dry-basin label |
| Legacy `TerrainVertex` and the preview mesh's `world_preview` draw-uniform setup | Only the deleted mesh path | Deleted; `RiverVertex` survives solely as the legacy `RIVR` mesh field |

`World::previewWater` was deliberately kept. It is not superseded: the new
raster uses this one-byte-per-region majority-water mask to trigger exact
shoreline surveys (`previewWaterAt` then `waterAt`) without surveying every
tile of a large world. Its comment now states that role. The entry path still
clears it before gameplay, since the map is not drawn there; it no longer
clears any river mesh.

### Step 11 verification

`cmake --build build --target world_logic_tests app --parallel 8` succeeded.
`ctest --test-dir build -R 'preview|world_entry|start_tile'
--output-on-failure --no-tests=error` passed all 46 cases (40 preview,
4 `start_tile`, 2 hydrology preview cases). `ctest --test-dir build -L gameplay
--output-on-failure --no-tests=error` passed 695 of 696 cases;
`game.physics.falling_settlement_is_budgeted_and_resumes_after_reload` reported
8000 vs 8015 cells and passed immediately when rerun alone, so it is an unrelated
flake rather than a preview regression.

The same `RelWithDebInfo` clang build, seed 90 and machine as the step 1
baseline produced:

| Quantity | Step 1 | Step 11 |
| --- | --- | --- |
| Dimensions | 512 × 512 regions | 512 × 512 regions |
| Generator | 53 | 53 |
| `preview_baseline` wall time | 86.12 s | 81.44 s |
| Peak resident (process `VmHWM`) | 1,440,136 KiB | 1,364,732 KiB |
| `/usr/bin/time -v` maximum RSS | 1,438,836 KiB | 1,363,008 KiB |
| Atlas | `build/preview-baseline/seed90-512.ppm` | `/tmp/opencode/step11-seed90-512.ppm` |

The removed river mesh and refinement mask account for the lower peak; the
step 1 representative sites (coast/river mouth 175,273; dry basin 255,255;
swamp/marsh 252,238–239; polar 154,482; volcano 239,234; sea ice 287,46) were
found unchanged by the benchmark.

**Device check:** the maintainer ran the complete menu flow in the running
game. This environment had no display or GPU for automated capture or frame
timing. See the [follow-up](world-preview-refinement.md#maximum-world-size)
for the current maximum and its validation.
