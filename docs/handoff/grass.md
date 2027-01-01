# Handoff: dense grass

**Generator 94 requires a new world.** The nine steps are implemented.
The checkboxes track validation. See the measurements and remaining manual
checks below, and [Plants](../modding/plants.md) for the shipped recipe.

## Target

A meadow should read as a continuous field from a character's eye level
to a distant hillside. Nearby blades have distinct tapered tips, darker
roots and a shared direction of motion. The player, NPCs and animals part
the grass as they pass. Tall grass softens the skyline. A harvested strip
remains visible as the camera pulls back, until it grows in again.

**Simulate one patch per supporting tile. Render as many blades as the
view needs.** A patch is roughly one square metre on flat ground. The
same patch must give the same yield on every graphics preset, including
when no renderer is running.

## Starting point

This plan revises the painted-grass direction in the [flora handoff](flora.md).
Keep the painted layer as the base of the field.

| Existing system | What to reuse or change |
| --- | --- |
| [Ground covers](../../assets/data/ground_covers/ground_covers.json) and [tile storage](../../src/game/world/tile.hpp) | Meadow and steppe already select soil, climate, tint and material. Keep the cover ID and 0–15 density. Leave tundra moss alone. |
| [Soil quality](../../src/game/world/generation/soil_quality.cpp) | Base density saturates at quality 50. Growth speed increases from 1× at 50 to 1.5× at 100. Preserve both rules. |
| [Flora assets](../../assets/data/flora/flora.json) | The former grass tuft requested 40–90 plants per 100 m², lengths of 0.25–0.5 m and individual lifecycles. It had no forage yield. Reed and sedge also use the grass_tuft kind. |
| [Mesh builder](../../src/game/world/flora/flora_mesh_builder.cpp) and [renderer](../../src/game/world/flora/flora_renderer.hpp) | The tuft recipe produces 2–4 crossed cards, with width derived from length. Each visible plant uses 80 bytes of instance data and tufts fade out around 55 m. Keep this path for ordinary plants. |
| [Flora simulation](../../src/game/world/flora/flora_simulation.cpp) | Reuse world time, environmental checks and forage results. Coordinate with loaded cover regrowth and ordinary plant harvest. |
| [Surface sampler](../../src/game/world/generation/surface_sampler.cpp) and [terrain LOD](../../src/game/world/lod/terrain_lod.cpp) | Distant cover comes from generated columns with snow and terrain edit checks. It carries material, density and tint. A cut on otherwise unchanged soil needs an additional source of information. |

## State shared by all steps

- **Identity.** Use the canonical supporting tile (X, Y, Z). Two grassy
  terraces in the same column are separate patches. Use the existing
  world coordinate conversions at seams. Render copies share one identity.
- **Natural state.** Derive species, coverage, potential height and visual
  seed from the world seed, environment and assets. Untouched eligible
  grass starts mature. It needs no plant instance, timer or save record.
- **Exceptions.** Store a sparse per-chunk record for cut, deliberately
  cleared or planted patches. Keep the species and event time where needed.
  A planted species can remain an exception even at maturity. Remove a
  record only when its absence gives identical gameplay and appearance.
- **Resolved state.** A shared query combines the natural state, optional
  exception and world time. Return coverage, mature height, growth progress,
  current height and available biomass separately. Derive visual density
  from this result. Never derive yield from rendered geometry.
- **Presentation.** Wind, contact bending, mesh variants and distance
  transitions belong to the renderer. They never write patch state.

Keep the base tile size unchanged. The spare bits of cover state cannot
describe a species and date, and a cleared tile loses its cover state.
Avoid one entity per patch and any per-blade simulation.

## Implementation steps

### 1. [x] Define dense grass assets

1. Trace [flora definitions](../../src/game/items/flora.hpp), [JSON loading](../../src/game/items/flora_json.hpp),
   [validation](../../src/game/items/flora_validation.hpp) and the
   [species table](../../src/game/world/flora/flora_generator.cpp).
   Introduce an explicit dense_grass kind with a typed recipe. Keep the
   existing grass_tuft kind for reeds, sedges and mods.
2. Define the groups below. Reuse placement, material, range and item
   references where possible. Resolve names at load time. Reject missing
   references, invalid ranges, non-finite values, unordered curves and
   conflicting equal-priority rules. Give authors the file and field.
3. Start with one species and two mature forms. Allow distinct species
   later without requiring a new rendering path. Document the actual
   schema and a working example in [Plants](../modding/plants.md) when it
   ships. All values below are **proposed tuning defaults**.
4. Replace the old meadow tuft in place. Bump the generator version.
5. Use test fixtures until the new renderer is usable. Switching the live
   recipe early would leave fields bare between steps.

| Recipe group | Initial controls |
| --- | --- |
| Placement | Eligible meadow and steppe covers, support, slope, sky, climate, vegetation modifiers, priority |
| Growth forms | Short 0.10–0.30 m, tall 0.45–0.90 m, weights by environment, optional taller species later |
| Distribution | Broad form scale, patch scale, variation, quality-to-height curve |
| Appearance | Foliage material, target blades per m², width, taper, bend, lean, root shade, tip colour, wind response and contact flexibility |
| Growth | Maturity time, recovery time, cut height of 0.03–0.08 m, viable conditions |
| Harvest and seed | Minimum growth, item and yield ranges, seed or planting item, permitted supports |

**Done when** valid fixtures load, malformed recipes fail clearly and ordinary
flora fixtures pass. Generator 94 rejects earlier worlds.

### 2. [x] Sample a meadow without creating plant instances

1. Build a deterministic sampler beside the flora generator. Accept an
   immutable description of the site so live tiles and distant generated
   columns can call the same rules. Keep JSON and camera state out of it.
2. Check eligible support and headroom. Use existing cover density after
   slope and vegetation modifiers for established coverage. Respect bare
   rock, water, roofs, burned areas and incompatible cover. Avoid applying
   the same density modifier twice. Treat snow as an occluder separately
   from the living patch below it.
3. Select the form from climate, soil properties and smoothly varying
   noise. Start with 50–200 m regions, 5–25 m clumps and 1–3 m irregularities.
   Use a stable per-root seed for smaller changes. Keep noise continuous
   across wrapped and reflected seams. Avoid reseeding with camera or day.
4. Separate *coverage* from *mature height* and *growth*. Try height
   multipliers of 0.40, 0.55, 0.80, 0.95 and 1.00 at quality 0, 10, 25,
   40 and 50 respectively. Hold at 1.00 through 100. Zero coverage produces
   no natural blades. Keep local variation independent of quality so the
   player cannot read a precise soil rating off the field.
5. Exclude dense grass from ordinary candidate generation, seeding,
   occupancy and individual aging when enabled. Leave space for ordinary
   flowers, herbs and bushes to coexist. Reuse shaped support checks from
   [flora placement](../../src/game/world/flora/flora_generator.cpp).

**Done when** fixed-seed tests agree across chunk order, reloads, both
world topologies and live versus generated inputs for unchanged terrain.
Compare otherwise identical sites at qualities 50, 75 and 100. Their
mature height must match. Verify that dense fields add no ordinary flora
instances and two supports at different heights resolve independently.

### 3. [ ] Draw the near field and switch on natural grass

1. Add a dedicated grass renderer and mesh builder beside the ordinary
   flora path. Reuse material lookup, camera-relative coordinates, local
   light and draw scheduling. Cache only eligible surface patches. Build
   reusable blade groups with several deterministic layouts and compact
   instance data. Cull groups before submission.
2. Start with tapered blades of two to four segments. Vary length, width,
   curvature and lean within the recipe. Scatter roots across tile edges
   without a visible grid. Anchor each root or small root group to its
   actual shaped support. Split or clip groups at holes and ledges.
3. Blend the base into the ground tint. Darken roots, brighten tips, bias
   blade normals toward the support normal and add soft backlighting.
   Check direct sky, shade, coloured block light and night. Keep the soil
   overlay visible between blades.
4. Reuse the coordinate conventions of the [foliage vertex shader](../../shaders/foliage/foliage.vert).
   Combine a prevailing lean, travelling gusts and small tip flutter.
   Weight deformation from zero at the root to full at the tip. Update
   normals with the bend so light travels across the field.
5. Invalidate affected groups on support, cover, light and patch changes.
   Include adjacent chunks for edge edits. Publish worker results only
   while their source revision is current. Bound uploads per frame and
   retire replaced GPU resources safely.
6. Enable the versioned asset switch from step 1. Verify the previous
   tuft is absent from new meadows and that reeds and sedges still draw.

**Done when** screenshots show continuous short and tall grass from eye
level and overhead. Walk across a ramp, a partial tile, a cliff edge and
a chunk boundary. Check for floating roots, repeated grids, flicker and
wind jumps. Compare planted-looking fields against a bare-soil control.

### 4. [ ] Bend grass on contact in the vertex shader

**First milestone — use only the developer Walk probe.** This is visual
contact. Grass offers no resistance, creates no physics colliders, triggers
no gameplay contact events and recovers without changing biomass, cover,
save data or navigation. A permanent trail would be a separate feature.

1. Read the active [GroundedProbe](../../src/game/world/grounded_probe.hpp)
   feet position with `feetD()`, radius and height. Subtract the camera
   origin in double precision before converting to shader floats. Supply
   one camera-relative influence volume and an active flag to nearby grass
   draws. Use the probe body even if the camera moves independently.
   No per-blade CPU queries or mesh rebuilds are needed.
2. Approximate the body with an upright cylinder for the effect. Test
   overlap between its vertical interval and the blade's root-to-tip
   extent. Grass underneath a bridge must stay still when the probe walks
   above it. Allow tall tips to brush the body even without ground contact.
3. In the vertex shader, find the horizontal direction away from the
   body. Use the blade's seeded lean as a safe fallback at zero distance.
   Give full pressure near the centre and smoothly reduce it to zero
   just beyond the body radius. Use a shared contact point for vertices
   on both sides of a blade so its ribbon keeps its width.
4. Combine contact with wind before applying the final bend. Keep the
   root pinned, press tips outward and down and limit the bend by blade
   length. Reduce wind under strong contact. Adjust normals with the
   deformation. Hold the bend while the probe stands still. Let the
   distance falloff return blades to their wind pose as it walks away.
   Start without a history texture or a persistent wake.
5. Keep the influence in the same local world image as the drawn patch.
   Clear it when the probe is removed. Fade the effect out with the
   detailed blades, well before the distant canopy.

**Done when** using **Walk probe → Drop walk probe** in the
[developer panel](../../src/game/states/dev_panel.cpp), walk slowly and
quickly through tall grass, brush the edge, stop, reverse and leave.
Check a ramp, a chunk seam and a walkway above grass. Roots remain fixed,
grass parts visibly, stays bent on contact and recovers on departure.
Disabling the probe leaves no imprint. Movement and harvested yield are
unchanged. No player, NPC or animal implementation is required for this step.

**Later actor integration.** Feed the same shader a bounded set of nearby
player, NPC and animal body volumes with their own dimensions. Prioritize
the player and cull distant contacts. Clamp combined displacement when
bodies overlap. Test a herd and actors on separate levels when available.

### 5. [ ] Extend the field through intermediate distances

1. Start with the following experimental bands. Tune using projected blade
   size and measured frame cost. Keep quality settings independent of
   species definitions and simulation.

   | Distance | Representation |
   | --- | --- |
   | 0–15 m | Detailed bent blades with contact and wind |
   | 15–45 m | Fewer segments, a stable subset of wider blades and clusters |
   | 45–120 m | Broad textured clumps, sparse silhouette blades and transition to the canopy from step 8 |
   | Beyond 120 m | Terrain-aligned grass canopy and existing cover, eventually cover alone at subpixel heights |

2. Rank roots by stable seed so each lower density is a subset of the
   previous one. Preserve field height, tint and dominant wind phase.
   Overlap bands with complementary dither or gradual thinning. Avoid
   double-darkening, popping and visible rings around the camera.
3. Compare opaque geometry against alpha-cutout clusters at grazing angles.
   Measure CPU preparation, instance bytes, GPU time, overdraw, triangles,
   draws, cache memory and frame spikes while crossing chunk boundaries.
   Compare grass off, short meadow and dense tall meadow on the same route.
4. Tune distance, segments, density and maximum uploads on modest hardware.
   Record the machine, resolution, field of view and frame-time results.
   Keep nearby coverage convincing before extending the detailed radius.

**Done when** a fixed camera route shows stable thinning in both directions,
with measured costs for each preset. The same gameplay queries agree on
all presets. The remaining transition to distant terrain is step 8.

### 6. [x] Persist exceptions and resolve growth off-screen

1. Add a versioned optional section to the terrain edit index, grouped
   by chunk column.
   Key records by local supporting cell including Y. Validate bounds,
   duplicates, species references, state and dates. An absent section
   means no exceptions. Keep ordinary plant data separate.
2. Resolve growth analytically from world time, event time, recipe and
   local growth rate. Interpolate cut grass from stubble and planted grass
   from a seedling. Preserve natural mature height independently of age.
   Define behaviour for changed support, interrupted growth and edits.
3. Keep cut roots and their cover. Suppress automatic cover restoration
   on deliberately cleared soil until planting or an explicit recolonization
   rule allows it. Remove invalid records when support is destroyed.
   Recheck headroom when building, flooding or removing a structure.
4. Publish changes to near caches and a list of dirty distant columns.
   Update visible growth at bounded intervals. Unloaded patches need no
   ticking. Compact fully recovered natural records without losing planted
   species or clearing intent. Measure a large cultivated field before
   considering dense storage.

**Done when** untouched chunks need no extra patch records. Round-trip
cut, cleared and planted fields, including stacked surfaces and a chunk
edge. Compare continuous time with unload, advance and reload. Confirm
that stale data cannot resurrect grass on replaced soil.

### 7. [x] Make cutting, uprooting and sowing playable

1. Target the supporting tile using the existing interaction tools. Make
   grass actions explicit so cutting grass beside a herb does not harvest
   the herb too. Route results through the existing forage and item paths.
2. Calculate available biomass from species, coverage, mature form and
   growth progress. Check minimum growth before granting items. Apply
   the action and its inventory result together to prevent duplicate yields.
3. Implement the three actions below. Begin with one tile per action.
   A scythe can later apply the same operation across an arc.

   | Action | Immediate result | Later result |
   | --- | --- | --- |
   | Cut | Give configured material, leave stubble and record the day | Regrow from the same roots |
   | Uproot | Remove grass and its grassy overlay, optionally return planting material | Stay cleared under the chosen recolonization rule |
   | Sow | Validate seed, support, climate, space and competing grass before consuming seed | Grow the selected species, including on suitable cleared soil |

4. Define planting eligibility separately from the natural cover requirement.
   A deliberately cleared tile has no grassy overlay. Restore the appropriate
   base cover on successful establishment. Reject unsuitable planting without
   consuming the item.

**Done when** cut a strip, attempt an immediate second harvest, uproot
part, sow a different eligible patch, leave and return. Verify item counts,
visible growth and save/load at each stage. Test failed planting and a
nearby ordinary forage plant.

### 8. [ ] Preserve grass volume and edits in distant terrain

1. Extend the [surface sampler](../../src/game/world/generation/surface_sampler.hpp)
   with grass height and coverage for visible supports. Use the same rules
   as step 2. The existing four cover bytes already carry layer, density
   and RGB565 tint. Budget separate grass data where needed.
2. Make modified surface patches available to LOD workers without loading
   detailed chunks. Follow the [terrain edits](../../src/game/world/editing/terrain_edits.hpp)
   pattern for immutable snapshots. Keep the saved exceptions authoritative.
   Update the distant index on edits and reload. Include event times so
   recovery remains visible when detailed chunks are absent.
3. Aggregate coverage and representative height across coarse cells.
   Preserve broad clearings and field edges. Avoid a single tall sample
   raising a whole bare hillside. Never combine separate elevations across
   cliffs, holes, water or stacked supports.
4. Build a lightweight raised grass surface over eligible terrain. Follow
   the terrain profile, feather boundaries and use sparse clumps where a
   ridge needs an irregular silhouette. Carry tint, root shade and subtle
   coherent wind into this surface. Keep physical terrain, picking, water
   levels and collision unchanged.
5. Coordinate the transition with detailed terrain masks and step 5.
   Anchor near and far representations to the same height field. Avoid
   gaps or double coverage during streaming and patch replacement. Respect
   snow occlusion and structures. Fade toward painted cover once the
   projected height is negligible.
6. Invalidate affected LOD patches and ancestors when a field changes.
   Refresh visible recovering areas at sensible growth thresholds. Discard
   stale worker results after harvest or terrain edits.

**Done when** capture the same ridge at eye level, from above and along
a continuous retreat through the LOD bands. A tall meadow changes the
skyline. A broad harvested strip remains shorter after its chunks unload
and after restarting the world. It fills in with time. Check snow, water,
a cliff, a building, a seam and a low graphics preset.

### 9. [ ] Validate the complete meadow and document the result

- Add deterministic coverage alongside [flora data tests](../../tests/unit/game/items/flora_data_tests.cpp),
  [flora world tests](../../tests/unit/game/world/flora_tests.cpp) and
  [LOD tests](../../tests/unit/game/world/lod_tests.cpp). Register cases
  with CTest as each step lands. Keep simulation tests headless.
- Extend the [flora benchmark](../../tests/benchmarks/flora_benchmark.cpp)
  and [LOD capture tool](../../tests/benchmarks/lod_render_smoke.cpp)
  where useful. Include dense grass, a slope, a freshly cut strip and
  an otherwise identical bare field. Follow the [LOD test guide](../../tests/LOD.md).
- Record fixed seeds, camera routes, screenshots, measured frame times,
  memory and save size. Check rapid travel, repeated edits and shutdown
  with pending work. Compare results against the baseline from step 5.
- Update the [flora handoff](flora.md) and [modding guide](../modding/plants.md)
  to match the shipped asset format, compatibility policy and examples.
  Record final defaults here and mark only verified steps complete.

**Done when** the same field can be walked through, cut, planted, saved,
seen from afar and revisited after recovery. The Walk probe is sufficient
for the initial shader contact checks.

## Deferred work

Persistent trampling and paths, grazing, fire recovery, seasonal palettes,
seed heads, weather response and additional species can build on these
steps. Decide their gameplay and storage rules separately. Ordinary
shader bending must never silently become permanent damage.

## Implementation notes

1. The shipped meadow and steppe recipe uses short blades of 0.18–0.34 m,
tall blades of 0.68–1 m, tall weight 0.69 and width 0.044 m. The local
cover tint and its spatial noise colour the blades. Tip colour, light
variation and tilt fade toward the ground response with projected size.

2. Grass rules live outside the individual species candidates. The sampler
uses canonical seeded column fields and accepts finalized cover density.
The headless sampling case checks terraces, seams, water and saturation.

3. Generator 94 switches the first species to dense grass. The dedicated
mesh and vertex program share FloraRenderer's main-thread culling, light,
upload budget and draw scheduling. A tile uses 64 transient bytes. Layouts
are cached by shape and seed. Compound cells are skipped. The two inventory
items temporarily reuse firewood and berry models. SPIR-V generation passed.

4. The Walk probe supplies a signed camera-relative cylinder. Pressure fades
over 10–15 m. The vertex shader compiles with pinned roots and no simulation
writes. Frozen Low captures show the probe parting the field.
Walking and bridge checks remain visual tests.

5. Layouts use nested 128/32/8 roots at full coverage with 3/2/1 segments.
Complementary foliage dither overlaps bands ending at 18, 50 and 120 m
on High. Medium scales these by 0.875 and Low by 0.75, and the outer band is
capped 2 m inside the preset's detailed-column hand-over radius
(`chunkRadius - 1` chunks), so blades finish fading while their detailed
ground is still drawn. The renderer counts transient bytes and submitted
triangles. Timing follows in step 9.

6. GRAS v2 is an optional section of terrain_edits.dat.
This is the authoritative copy, grouped by chunk column with Y and local
X/Z in the cell index. It travels in immutable terrain snapshots, avoiding
a second world index and startup scans of every region. A malformed section
stops loading instead of silently resetting harvests. Growth uses elapsed
days, including time under cover. Obstacles hide blades and block actions.
Natural cuts and `Regrowing` natural cover expire, while planted roots and
deliberate clearings persist. Regrowing starts with bare soil, appears as
tiny roots after a short threshold, then raises both cover density and
blade height to mature size over the grass recipe's maturity.

7. F3 → Plant and harvest arms one supporting tile at a time. Uprooting a
mature patch returns one seed. Sow consumes one seed. Grass tools and cover
regrowth accept any soil block, including base soil exposed by digging and
base-only soils such as peat; generation still selects covers only for
topsoil variants. The saved developer inventory shows its contents in the
same panel. The action test exercises double cutting, recovery, seed
accounting and a failed sow.

8. The distant terrain sampler reads the same immutable grass events and
growth day. The first extra-triangle implementation exceeded the Low memory budget.
The final version stores lift in tangent Z of existing terrain vertices.
The coverage map also builds a linear signed-distance canopy field over
`CanopyFadeTiles` outside detailed columns, so lift starts at zero on the
hand-over edge instead of at full height. The distant pass uses the same
painted-cover colour as detailed ground (no extra canopy tint), and
`FloraRenderer` skips chunks the terrain LOD is drawing, so blades, painted
cover and the lifted canopy meet without a bright/dark ring. Terrain
detail masks, wind and fog are handled in the terrain shader.
All smooth patch spacings now carry the low-detail canopy lift (it used to
stop at spacing 8 m, which cut it off before the horizon), and
`TerrainLod::Quality::grassLodDistance` controls the grass LOD range:
768 m on Low, 1024 m on Medium and 1400 m on High. Far-field standing grass
comes from `TerrainLod::Mesh::grass`: each terrain LOD patch samples an 8x8
grid of `SurfaceSampler::grassCanopy` clumps on the worker (height, coverage,
seed, tint and the edited/cut grass state), and `FloraRenderer` draws them
with the grass program as band 3, scaled to the clump cell. Grass shader
width scales with the instance cell (`i_data0.w`), so the same card mesh
forms a sparse, broad standing canopy at distance; the far band fades in
complementarily as detailed band 2 fades out at `grassReach` and fades out at
`grassLodDistance` (over the last fifth, keeping High fully visible past one
kilometre). The canopy lift on the terrain surface fades from 75% of the same
distance. `TerrainLodManager::forEachDrawnGrass` exposes the drawn patch
images (including sphere Rotate180 images) to the renderer, so wrapping and
terrain edits match. The LOD case compares a generated column with its live
tiles and a reloaded cut field, checks coarse spacing 8 and 16 patches still
carry the lift, and checks standing clumps and far grass mesh variants.


9. [Meadow](../../screenshots/grass-meadow.png) and
[cut strip](../../screenshots/grass-cut.png) use the Low route in
[the capture guide](../../tests/LOD.md). The test fixes local noon at
(6144.5, 6144.5), 1.6 m above the surface. The machine used a Ryzen 7
3700X and Vulkan device 1002:73ff. These are the last 120 frames before
the standing capture during density tuning, before the final tint pass.
Frame times include streaming and concurrent workloads. Use the counts
for comparisons across presets. Times are milliseconds.

| Variant | Frame median / p95 | GPU median | Foliage CPU at capture | Instance bytes | Grass triangles | Foliage draws | Terrain MiB |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Low, 64 blades | 5.31 / 6.49 | 2.33 | 0.93 | 657664 | 460408 | 184 | 49.9 |
| Low, 128 | 5.31 / 6.85 | 2.13 | 0.88 | 657664 | 920816 | 184 | 49.9 |
| Medium, 128 | 14.46 / 29.20 | 4.52 | 1.76 | 903104 | 1190384 | 206 | 96.9 |
| High, 128 | 27.11 / 75.00 | 4.87 | 2.66 | 1120704 | 1451520 | 214 | 137.7 |
| Low, off | 7.65 / 11.54 | 0.68 | 0.20 | 0 | 0 | 56 | 49.9 |
| Low, short | 6.89 / 10.06 | 1.49 | 0.80 | 657664 | 920816 | 184 | 49.9 |
| Low, tall | 21.58 / 42.91 | 2.43 | 0.83 | 657664 | 920816 | 184 | 49.9 |

Cutting and encoding 4,096 patches took 41 ms and 3,761 bytes. For 16,269
patches the same benchmark took 271 ms and 18,960 bytes. These are bulk
edits. Untouched fields need no grass events.

The streaming regression forces repeated lighting changes and a 32 m
out-and-back crossing. The renderer refreshes up to 24 visible chunks
per frame, drawing the previous snapshots until replaced. Unloading a
chunk still removes its snapshot immediately. The final Low run with the
probe and lighting stress passed at 6.04 ms median frame time, 7.49 ms
p95 and 4.79 ms median GPU time for the standing capture. It submitted
657,664 grass bytes and 920,816 triangles. Peak terrain residency across
the route was 63.96 MiB.

The scripted route covers flat grass, contact, a simulated cut and retreat.
Headless tests cover support geometry, seams, growth and serialization.
Manual ramp, cliff and bridge traversal, a full game restart on a harvested
ridge and GPU overdraw profiling remain unverified.
