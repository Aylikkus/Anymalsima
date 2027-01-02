# Overworld caverns and deep oceans

Implementation plan for new Torus and Sphere worlds. A player should be able to
walk into a hillside, follow a narrow descent, and see a lit chamber open up
beyond the detailed chunks. A second passage can cross overhead with solid rock
between them, or break through into the same room.

Cave generation shipped behind a development switch until geometry, distant
views, lighting and the Y=0–512 rendering checks passed together. Generator 97
uses connected cave systems inside the existing rock column. The separate
underworld below Y=0 stays outside this change.

## Current layout

The numbered sections below record the original implementation. In generator
97 the main floors follow a continuous density field near Y 300 where rock
depth permits. Additional chambers can sit at independent lower elevations.
Their radii range from 28 to 68 tiles. Broad interiors give way to terraced
edges, rock columns and partial shelves. The local graph connects every
accepted anchor by a minimum spanning tree that favors gentle grades. Each
nearby region pair can share one wide passage between compatible floors.
Steep descents can still wind to gain distance. Wet banks and protected sites
can interrupt a route, so some entrances lead to isolated systems.

Run `game.world.cavern_multi_exit_walk` to check travel between distinct
mouths over supported terrain on a flat dry Torus with seed 4242.

### Natural ramps

Each walking elevation uses the same ramp and corner rules as the surface.
The sampler compares nearby air intervals across chunk edges. It leaves deep
drops, low gaps and single-block shelves over a lower cave intact. The slope
belongs to the supporting rock or soil tile even when the air starts in the
next vertical chunk. Distant meshes keep the slope planes and clip adjoining
walls against them. Run `game.world.cavern_natural_ramps` to check both world
shapes, including a downhill step across a chunk boundary.

### Underground soil

A three-dimensional noise field places a single layer of loam under sheltered
air intervals at least five tiles tall. Each interval has its own soil flag.
The anchor belongs to the slab below the opening when a floor crosses a slab
boundary. Unloaded terrain queries and chunk generation read the same flags.
The bottom 16 tiles stay intact.

## 1. Record the rendering baseline

Before changing terrain, add a reproducible camera route to the opt-in
`lod_render_smoke` device target. Use an excavated test room and shaft so the
route works before natural caves exist. Include a surface, a cliff, an ocean
and a light visible across a chunk boundary. Save seed, topology, coordinates,
view direction, time, quality and screenshots for each failure.

**Check** the full [rendering sweep](#9-fix-rendering-defects-from-y0-through-y512)
on the current build. Fix reproducible existing defects in small changes and
keep the failing viewpoints for comparison with generated caves.

The baseline fixture lives in `tests/support/cavern_scene.hpp`; run the
`cavern` (Torus) and `cavern_sphere` (Sphere) scenarios with the commands in
[`tests/README.md`](../../tests/README.md). The route starts in the Y=0 cut, a
stacked room and a lamp viewed across an X chunk boundary, sweeps every 16-tile
height from 0 through 512, then inspects the surface lip, cliff and ocean.
Each stop writes a `.ppm` frame and a `.csv` record with seed, topology,
coordinates, aim, time, quality, detailed draw count, underwater state and
magenta gap count. `SMOKE_FULL_SWEEP=1` adds the just-below/at/just-above
boundary stops; `SMOKE_CAVERN_OCEAN=1` isolates the ocean comparison views.
The first sweep fixed an excavated bottom column being mistaken for snow, LOD
patches emitting a floor face and negative bounds at Y=0, and deep ocean
triangles showing through the water surface at grazing angles. The headless
regression for the bottom slab is `lod_excavation_at_world_bottom` in
`tests/unit/game/world/lod_tests.cpp`. The final fixture sweeps passed with
no magenta gaps: 212 Torus Low stops with the full below/at/above offsets and
84 Sphere High stops at the main slab heights. The water tint saturates at six
tiles of depth, so faint grazing-angle bed silhouettes can remain in very deep
water; the step 2 underwater-visibility audit should revisit that encoding.

## 2. Lower the deepest ocean bed to Y=64

- Change `HeightProfile::OceanFloorY` in `generation/height_profile.hpp` from
  256 to 64. Keep sea level at tile 384, the water surface at boundary 385,
  and the land and mountain curves unchanged. A flat bed at 64 holds 320
  full water tiles at Y=65–384.
- Check both integer regional heights and continuous terrain sampling. Measure
  actual bed heights after relief on several seeds. If the normalized heights
  never approach zero, tune the deep end of the submerged curve so deep basins
  reach 64. Preserve shallow shelves and clamp the final ocean bed at 64.
- Audit regional depth fields, water volume arithmetic, underwater visibility,
  ice, preview and LOD bounds for assumptions about the old 128-tile depth.
  Update layout comments in `consts.hpp` and `generation/region.hpp`. The
  [vision](../../IDEA.md) still records the earlier ocean range.

**Check** literal endpoints 64 and 384, monotonic depths, a shallow beach and
a deep basin. Compare preview, generated tiles, water queries and distant
meshes. Dive to the floor and return without a false air gap or surface jump.

The submerged height curve keeps the old 128-tile shelf depths from
`OceanShelfHeight` (0.42) to sea level, then steepens to the new 64 floor at
`OceanDeepHeight` (0.25); both Torus and Sphere sampler paths clamp the final
bed at `OceanFloorY`. The normalized seed noise bottoms out around 0.12-0.23,
so deep basins now reach 64 on the checked seeds while coastal shelves keep
their previous depth. Water vertex alpha uses a Reinhard depth encoding
(`DepthEncodeScale = 8` m) decoded by `waterDepthMetres` in
`world_surface.sh`, replacing the six-tile saturation so deep sea triangles
stay opaque at every viewing angle. Headless terrain, mesh, hydrology, ice,
preview and LOD cases pass; the device rendering sweep is still unverified in
this environment.

## 3. Decide where cave systems can grow

After terrain and hydrology settle, derive a broad, continuous cave density
field from a dedicated world-seed stream. Start with common clusters separated
by stretches of intact rock. Allow multiple cave types in one region.

- Give each region a compact list of candidate chambers, junctions and
  entrances, with depth ranges and stable IDs. Derive these lazily from the
  seed if storing every region would be expensive. Store only decisions that
  cannot be reproduced from the saved generation inputs.
- Assign each cross-region connection one deterministic owner. Query nearby
  owners whose bounds overlap the requested chunk, even in a region with no
  local starts. Use the world's topology for distances, directions and noise
  across wraps and sphere face edges.
- Skip slabs outside candidate bounds. Never allocate a world-sized voxel
  field or depend on which neighbor loaded first.

**Check** identical results with reversed generation order and different
worker counts. Record cave-bearing region share, entrances per land area and
depth distribution on fixed seeds. Keep examples of both clusters and empty
regions for tuning.

The planner lives in `world/generation/caves/cave_plan.*`. A dedicated splitmix
stream derived from the master seed feeds the density field, layout,
entrance and connection salts separately from `WorldGenSettings`' terrain
seeds. Density is a two-scale fBm field in [0,1] evaluated through
`SurfaceField`, so Torus periods repeat and Sphere values are continuous across
wraps and face edges. Each canonical region lazily derives up to four chamber
candidates, two junctions and one dry entrance with packed stable IDs,
Y bounds clamped to `MinCarveY` (16) through the roof/surface, and no stored
state. Cross-region connections scan the nearby 5x5 owners, pick the nearest
compatible pair, are owned by the lexicographically smaller canonical region
and use the topology's nearest point image for their wrapped distance and
direction. Chunk queries enumerate nearby owners even when the requested region
has no local candidates, intersect candidate/connection bounds through nearest
images and return only elements whose depth range overlaps the requested slab.
`worldCaveTerrain` is the macro region adapter for planning against a generated
map; the planner accepts an exact terrain/hydrology callback and wet/protected
filters without changing its planning rules.

`cavern_plan_tests.cpp` covers both shapes with fixed seeds: seam continuity,
dedicated seed streams, candidate depth/roof invariants and unique IDs,
one-owner connections across both seams, chunks in empty regions receiving
crossing owners, slab skipping, reversed traversal and 1/2/4/8 worker queries.
The generator 97 sweep over 96×96 regions gives these planning statistics.
Entrance counts precede the exact terrain check.

| Shape | Seed | Cave regions | Entrances per land region | Y at P10 / P50 / P90 |
| --- | --- | --- | --- | --- |
| Torus | 42 | 44.4% | 0.162 | 95 / 296 / 319 |
| Torus | 20261212 | 43.2% | 0.169 | 62 / 289 / 317 |
| Sphere | 42 | 27.4% | 0.088 | 112 / 302 / 322 |
| Sphere | 20261212 | 30.1% | 0.093 | 82 / 297 / 320 |

An eligible dry region uses one entrance roll. The threshold is 23% on
ordinary ground and 48% on hills, mountains, peaks and steep regional slopes.
The [entrance profiles](../modding/features.md#cave-entrances) choose the
shape and supply the creation atlas marker after the site passes inspection.
Retries only look for a safe position. Density, water, protected sites and
clearance still limit the number of mouths that actually open.

## 4. Shape passages, chambers and deep entrances

Build one sampler that answers which solid cells to remove. Return multiple
disjoint air intervals per column so floors and ceilings survive stacking.
Use these initial dimensions as tuning values.

| Shape | Construction | Play check |
| --- | --- | --- |
| Narrow passage | Sweep a winding tube, typically 2–4 tiles wide, between junctions. Vary its radius and branch occasionally. | A character fits along the main route, with tighter side cracks allowed. |
| Open cavern | Blend overlapping irregular chambers tens of tiles across. Leave pillars and shelves where rock survives. | One room spans several chunks and another sits above it. |
| Deep entrance | Pick any suitable dry site, favouring hills and mountains. Trace inward and downhill through bends and switchbacks to a deep junction. | Walk from outside into the deep network without digging or flying. |

Use 3D noise to roughen walls around those shapes. Protect the main route's
headroom and step height. Union intersecting passages, add occasional vertical
links and leave some systems isolated. Validate traversability with character
clearance and support checks, since connected air can include sheer drops.

Carve from **Y=16 inclusive** up to the local surface. Leave Y=0–15 intact.
Keep a rock roof except at chosen openings. For the first release, protect
wet beds and banks with a solid buffer, including against sideways openings.
Allow dry rooms beneath water. Avoid vents, lava and protected structure sites.

**Check** one seeded descent reaching the lowest band, a dead end, a junction,
two separated rooms at the same X/Z, a connected pair and a dry room under
the deep sea. Check both sides of chunk, region and topology seams.

The sampler lives in `world/generation/caves/cave_sampler.*`. A
`CaveChunkField` builds one canonical 16x16 chunk lazily from cached owner
shapes and returns sorted disjoint inclusive air intervals per column
(`CaveColumnAir`, capacity 16 with nearest-gap merge only on overflow). Owner
shapes are chambers/junctions (overlapping irregular ellipsoids with 3D wall
noise, deterministic rock pillars and partial shelves), winding passage
corridors between local nearest-neighbour nodes and owned cross-region
connections, occasional spur/dead-end branches and vertical link
switchbacks, plus a dry entrance route. The path builder resamples a winding
or coiled curve at one-tile spacing with floor grade at most 0.40, guaranteeing
at most one-tile steps; corridor height stays at least 3 tiles and main-route
floor tiles are protected from being carved away by another shape. Entrance
routes start at the surface mouth, head inward, bend/switchback to a deep
anchor, open the roof only where the shallow cut lacks a four-tile roof, and
then join the local node graph. Entrance/passage noise uses `CaveNoise`:
periodic 3D value noise on Torus and direction-derived 3D noise on Sphere.

Finalization clamps every interval to Y=16..local roof, applies the four-tile
rock roof (except chosen entrance openings), subtracts a five-tile solid
buffer below wet beds and above water level within four horizontal tiles of
any wet column (so dry rooms survive below deep sea beds while banks stay
sealed), and clears columns within two tiles of protected structure, lava or
vent flags. `worldCaveTerrain` flips volcanic cone regions as lava/vent for region-scale
planning; gameplay supplies exact terrain/hydrology to the sampler while the
planner still uses the macro callback for candidate placement.
`cavern_sampler_tests.cpp` exercises both topologies for disjoint/stacked
intervals, roof bounds, a fixed-seed entrance descent to Y<=64, clearance /
support / one-tile-step traversal, reached junctions and chambers, degree-one
dead ends, wet-bed/bank protection and protected-site buffers, chunk/region/
torus-wrap seams, signed aliases, repeated and 1/4-worker reversed queries.
Chunk generation consumes the same intervals through
`TerrainSampler::columns` and `LocationGenerator`; generator version 97 is the
first cavern baseline.

## 5. Make gameplay and saves agree on the rock

- Feed the same intervals to `LocationGenerator` chunk filling and
  `columnBlock`, then check `ChunkManager::generatedTerrainBlock` and
  `differsFromGeneration`. Carved cells start as clean air without residual
  shapes, cover or liquid. Keep regional materials on exposed rock.
- Resolve entrances before placing soil cover, vegetation, structures and
  spawn points. Keep existing overhangs. Never use the lowest cave floor as
  the surface water bed.
- Stream slabs around the player at depth, including collision neighbors.
  Check movement, grounding, ray hits, mining, placement and unloaded queries
  against the same baseline. Apply saved edits after generation and invalidate
  affected meshes, light and neighboring borders.
- Bump the generator version for the new baseline. No old-world migration.

**Check** walk down, mine a connection, seal another, place a lamp, unload,
save and reload. Untouched caves must regenerate without becoming player edits.
The changed route and lamp must persist.

`TerrainSampler::columns` attaches each column's `CaveColumnAir`, clears soil,
snow and surface shape where a mouth breaks the roof, and `LocationGenerator`
opens carved cells as clean air without cover, liquid or residual shapes while
keeping regional rock on exposed walls. `ChunkManager::generatedSurfaceY` and
`TerrainEditTracker` read the same intervals for unloaded queries and deep
slabs, including added structures and suppressed rock. Generator version 97
(`CavernVersion`) is the new baseline. `cavern_stream_edit_reload` in
`tests/integration/region_persistence_tests.cpp` checks the streamed baseline,
rays and movement, mines a floor, seals a cell, places a lamp, unloads saves and
reloads: untouched carved air regenerates without edits and the changed route
and lamp persist.

## 6. Render cavern LODs in the first playable version

`TerrainLod::sampleBands` tracks ground and optional water bands. Keep that
surface path and add separately bounded 3D cave meshes for visible underground
slabs. A single height per X/Z would erase stacked rooms.

1. Start with one large chamber crossing the detail radius. Mesh exposed
   floors, ceilings and inward-facing walls from the shared sampler plus
   edits. Use exact cells nearby and coarser occupancy farther away.
2. Select by 3D camera distance and projected size. Include entrances seen
   from outside and chambers visible through them. Preserve important openings
   at coarse resolution by refining ambiguous cells. Do not cull by darkness.
3. Cut matching holes in stepped and smooth surface patches. Share boundary
   samples, stitch different resolutions and retain the previous mesh until
   its replacement and edge transitions are ready. Transfer coverage per slab
   so replacing a lower room leaves upper rooms visible.
4. Include cave work in existing memory and upload budgets. Prioritize nearby
   openings, reject stale results after edits and measure mesh bytes, build
   time and frame time against the baseline on Low.

**Check** move both ways through a mouth and across every detail transition.
A distant lit wall must remain visible before its detailed chunk loads. Look
back toward daylight and check for caps, cracks, duplicate faces and missing
ceilings. Repeat while mining through a boundary.

`world/lod/cave_mesh.*` implements the proxy path. `visibleCells` summarizes
canonical chunks as 4x4x4 occupancy cells, marking exposed mouths with negative
Y. `visibleWalls` floods cells reachable from the eye, mouths and excavated
columns, and returns the slabs owning visible rock. `appendWalls` emits only
rock-to-air faces, merging uniform rectangles at spacing 2 near the eye and 4
farther away with a subpixel tangential overlap so T junctions do not crack.
`SurfaceSampler::prepareMouths` identifies surface openings and refines their
patches, while `terrain_lod` keeps the matching roof holes open.
`StructureLod` rejects stale results, evicts the farthest cave proxies to stay
within the shared GPU budget, defers what does not fit, and reselects when the
eye enters a new 4-tile cell. Each slab hands over independently to its
detailed chunk, so stacked rooms remain visible. `cavern_mesh_production_seams`
checks inward-only faces across slab seams on both topologies.

## 7. Keep darkness and placed lights consistent

Generate no cave light sources. Let existing daylight enter real openings.
Check initial sky estimates, sunlight sweeps, diffuse sky, fog and shadows
against solid roofs, including when upper chunks are absent.

Give coarse cave faces depth-aware lighting. Cache sampled sky and local
light per slab from the same occlusion and attenuation rules as detailed
voxels. Include saved emitters outside loaded chunks and reuse existing far
light shadows. A surface light map alone cannot distinguish the two floors.
Refresh affected samples on light placement, removal and rock edits.

**Check** a sealed room has zero sky and emitted light. Place an existing
light item or debug light on one level. Observe it from beyond the chunk
radius, verify the other level stays dark, then remove it and reload. Check
that an opening admits daylight and sealing it removes that contribution.

`appendWalls` computes roof-aware sky with a depth-limited search to exterior
cells followed by a reverse flood; exterior cells covered by structure
additions above do not admit daylight. Emitters from `LightSourceRegistry`,
including saved lights outside loaded chunks, feed the same
`BlockLightPropagator::sample` flood used by detailed volumes with rock
occluding light. Encoded sky, block light and chroma travel in the proxy vertex
colour; `block.frag` decodes them for cave proxies tagged by negative U and
layer, retaining depth cues, shadows and fog. `StructureLod::setCaveLights`
refreshes affected slabs when the registry changes.
`cavern_mesh_stacked_light_and_seal` verifies stacked rooms, a sealed roof, a
shaft and a lamp reaching only the connected lower level on Torus and Sphere.

### Far cave LOD and streaming agreement

`world/lod/cave_lod.*` adds the long-range simplified cave shell. Patches use
the terrain quadtree lattice (128-tile finest patches at spacing 4 through
2048-tile roots) and are selected out to the active preset's terrain view
distance, so High covers the multi-kilometre surface range. Each patch converts
the sampler's exact owner shapes (chambers, local tree links, spurs and owned
connections, including accepted mouth routes) into conservative ellipsoid and
corridor occupancy, clips that occupancy against the actual local terrain roof
so far geometry never protrudes above hills, and greedy-meshes inward rock
faces into the patch-local vertices consumed by `block.frag`'s cave-proxy
path. Vertical occupancy uses four-tile cells so roof clipping stays inside the
rock cover, and entrance shapes from the exact sampler keep their open-roof
columns open to the actual terrain surface (other far tunnel cells stay
roofed). A shared
bounded plan and patch-shape cache avoids rebuilding region data across
overlapping jobs; uploaded patches stay within the structure upload/residency
accounting and evict farthest geometry under pressure.
`cavern_far_lod_patch_from_region_plan` checks deterministic inward winding,
bounds, materials and terrain clipping on Torus and Sphere;
`cavern_far_lod_reaches_surface_range` checks selection reaches past 6 km at
the surface High range.

Three rendering defects were fixed alongside the far path:

- `visibleWalls` now floods every connected occupancy cell within its radius
  instead of only outward from the eye, so cave walls around bends and
  switchbacks are not omitted.
- `appendWalls::cellAt` checks cavern air before the lowered open-mouth
  surface height, keeping the mouth shaft walls and daylight opening instead
  of treating the entire shaft as outside.
- `SkyDiffuseMap::exposure` and the block program's cavity-aware
  `surfaceDiffuseSky` return zero below the local exterior ground height.
  Loaded cave chunks no longer borrow the surface diffuse fill before their
  detailed diffuse volume arrives, removing the initial light disagreement
  with cave proxies and settled chunks.

Cave faces use `surfaceCaveFog`, which fades distant rock toward a near-black
tint of its own shaded colour instead of the exterior sky horizon, so far
walls no longer read as open sky underground. `WeatherRenderer` also skips
near precipitation and the distant curtain when the eye lies under a solid
terrain roof (unless the column is an open cave mouth), preventing rain and
snow from drawing across cave interiors.

## 8. Add Night vision to the F3 dev panel

Add a **Night vision** checkbox in `src/game/states/dev_panel.cpp` under
`DEV_BUILD`. Default off, retain while the panel is closed and reset on
world exit. Feed a viewer-specific strength to rendering so a future skill
can supply the same value without depending on ImGui.

Lift dark shading on visible surfaces before fog, retaining material contrast,
depth cues and occlusion. Cover detailed blocks, cave LODs, objects and water.
Keep the UI unchanged. Never write light voxels, spawn emitters, change
gameplay light queries or save the debug setting.

**Check** toggle in a sealed room and walk across an LOD boundary. Compare
light readings before and after. Switching off must restore the original
darkness immediately. Build with `DEV_BUILD` off too.

The F3 panel's `Night vision` checkbox lives under `ANYM_DEV_BUILD`, is owned
by `GameplayState` (`nightVision`), stays set while the panel closes and resets
when the state exits. `LightRenderer::setNightVision` supplies
`u_viewer_vision` to surface shaders. `world_surface.sh` lifts only darkened
shading before fog, retaining albedo contrast, normals and depth falloff; it
covers detailed blocks, cave proxies, objects, foliage and water without
reading or writing light voxels or saves. The uniform exists in release builds
too; the release build compiles with the panel omitted. The cavern capture
toggles night vision off, on, then off and checks that the restored frame
matches the first one byte for byte.

## 9. Fix rendering defects from Y=0 through Y=512

Repeat step 1 with natural caves and deep water. Sweep continuously up and
down in a debug camera, pausing just below, at and above each 16-tile slab
boundary within the range. Use a cutaway fixture or mined shaft to inspect
the bottom without changing the generation floor.

| Y range | What to inspect |
| --- | --- |
| 0–16 | Bottom faces, invalid negative neighbors, near-plane clipping and the first carved layer |
| 17–64 | Stacked ceilings, shadows through rock, missing slabs and the deepest bed |
| 65–255 | Underwater fog, depth precision, flickering walls and light leaks during streaming |
| 256–385 | Old bed boundary, water seams, ice, camera submersion and surfacing |
| 386–512 | Hillside mouths, cliff undersides, surface shadows and distant terrain covering openings |

At each problem spot, rotate through floor, horizon and ceiling. Cross X/Z
chunk edges, change LOD in both directions, teleport away and return, then
compare cold streaming with the settled view. Include both topologies, Low
and High, daylight, darkness, placed lights and night vision. Also follow one
mountain descent from above 512.

For each glitch, capture the first bad frame and nearby good frame. Isolate
the cause by comparing detailed and coarse meshes, culling and coverage,
depth and clipping, then light and fog. Fix the responsible path, add a
focused regression and rerun the same route. Keep before/after captures and
record any remaining defects. Block release on reproducible holes, popping
that hides routes, false daylight, disappearing lights or water discontinuities.

The `cavern` and `cavern_sphere` scenarios now attach `caves::Fields` to the
real world, mine a Y=16 gallery with a blue lamp beyond the detail radius, and
follow a production entrance descent from above Y=512 to below Y=502. They
also sweep vertically in both directions with below/at/above offsets on every
slab boundary, toggle night vision off/on/off, return to the mouth and dive
through Y=256/128 to the Y=66 floor before resurfacing.
`SMOKE_SETTLE_LIGHTING=1` drains extra diffuse updates during stationary
captures without changing timed benchmark behavior.
`tests/benchmarks/check_cavern_sweep.py` validates each CSV/PPM stop: complete
bidirectional sweep, zero magenta gaps, the blue lamp across detail handoffs,
the waterline, descent/mouth heights, deep dive and pixel-identical restored
darkness. The Sphere fixture selects a real equatorial deep-ocean column
because Sphere terrain is analytic rather than region-height driven. The final
full sweeps passed every check: 240 stops on Torus Low and High, and 262 stops
on Sphere Low and High. This pass also fixed two defects: entrance lookups now
prefilter nearby planner mouths before building cave fields, and a terrain LOD
split may spend the join reserve for one child when it has no evictable
fallback, preventing a deep-descent upload deadlock.

## 10. Verify the release

Add deterministic production-sampler and mesh tests under
`tests/unit/game/world/` and streaming, edit and reload cases under
`tests/integration/`. Register them with CTest. Build affected targets with
bounded parallelism and run `ctest --test-dir build --output-on-failure`.
Keep GPU captures separate from headless tests. Record the seeds and camera
routes alongside the results so each defect can be replayed.

Enable caverns by default only after the walkable descent, lit distant room,
night vision toggle, deep-water dive and rendering sweep pass together.

Production create and load paths call `World::ensureCaverns()`, attaching
`caves::Fields` for generator 97 and later; `prepareWorldEntry` uses a carved
mouth floor when it samples the start surface. The old `ANYM_CAVERNS`
development switch is gone and `DEV_BUILD` only hides the developer panel.
Deterministic sampler, mesh, lighting and save tests live in
`cavern_plan_tests.cpp`, `cavern_sampler_tests.cpp`, `lod_tests.cpp` and
`region_persistence_tests.cpp` and are registered with CTest under the normal
headless suite. The full `ctest --test-dir build --output-on-failure` suite
passed all 1,241 tests, and the `DEV_BUILD=OFF` release target built
successfully. GPU captures remain opt-in in `lod_render_smoke`.

## Follow-up work on underground water

Retain the [liquid revision](liquid-revision-v2.md) rules and
[steps 4 and 5 of the water handoff](water.md#4-drain-and-refill-standing-bodies-with-lazy-reconciliation).
Caverns can receive water from the surface and have standing water and flowing
channels of their own.

### Drainage from the surface

If a player opens a downhill passage from a lake or sea into a cavern, water
should flow through the opening while the source surface is high enough to feed
it. Each transfer debits the source and credits the cavern by the same amount.
The cavern can fill, equalize with the source, or spill into a lower passage.
The source can also recede below the opening and cut off the flow.

Confirm connections through the actual three-dimensional passages. A chamber
beneath a lake can stay dry while solid rock separates them. If an opening leads
into an unverified part of a cavern, defer flow beyond the known space until
there is enough evidence. Confirmed connections can exchange water while the
intervening chunks are unloaded.

### Water generated inside caverns

Generate underground lakes and pools as standing bodies with storage and spill
heights. Springs can feed underground streams that drain into these pools,
continue through lower passages, or emerge at the surface. Use the same water
accounting and flow rules for these bodies and channels. A player who opens or
seals a passage can change which chambers fill and where the water goes.

### Underworld

The separate underworld described in [IDEA.md](../../IDEA.md#vertical-layers-the-overworld-the-celestial-heights-and-the-underworld)
can use the same fluid rules for its caverns and molten floor. Whether water can
cross between layers, and what happens if it reaches lava, can be decided when
the underworld is designed.
