# Data-driven region features

**Current implementation.** Operation suite 6 resolves membership, habitat
filters, labels and save keys from the compiled JSON catalog. Native terrain
operations have a single owner selected by the definition. Ordinary features
share interned key sets. The historical bit order exists only in the frozen
regression tests. See [authoring features](../modding/features.md) for the schema.

**Status** — Approved design, [Gate A complete](feature-reference.md),
[Gate B complete](feature-compiler.md), [Gate C complete](feature-sets.md),
[Gate D complete](regional-selectors.md),
[Gate E complete](effects-materials.md), [Gate F complete](landforms.md),
[Gate G complete](water-climate.md), [Gate H complete](atlas-icons.md) and
[Gate I complete](performance-delivery.md). All gates are delivered; record
the commits, cases, coverage counts, timings and outstanding gaps in the
linked logs.

## 1. Contract

Move all 24 current region features into JSON assets. Modders must be able to
add a new feature, combine existing placement and terrain operations, select
materials, and supply separate top-down and side-view atlas icons without
editing C++ or allocating a bit. Use JSON only for authoring generation rules.
No Lua, callbacks, arbitrary code or per-tile expression interpreter.

**For unchanged base content, require exact region-for-region placement and
tile-for-tile output against the pre-migration generator. Zero differences are
allowed.** Compare each topology with its own reference. This applies after
reload and to regeneration of untouched terrain underneath saved edits. Speed,
visual similarity, aggregate counts and passing existing tests cannot waive
this gate. Keep existing expected fingerprints. Never rebase them to make a
migration pass. Defer terrain fixes, including apparent inconsistencies between
topologies, to separate changes.

The reference at planning time is `9ca028d07239e40519f6fe2fb36334e091d4b039`.
Both current generator constants there resolve to 92. Before editing, record
the actual clean starting revision, relevant local changes, assets, toolchain,
build flags and generator/projection versions. Review any intervening changes.
Only the current save format and generator are supported. No base
generator bump for a behavior-preserving refactor. Version new save sections
and reject unsupported layouts explicitly.

Read the repository, game, test and affected module guides, `IDEA.md`, and the
project JSON and CTest skills. Follow the applicable rendering, asset, worker
and localization guidance when touching those systems. Leave `IDEA.md` alone.
Paths beginning with `world/`, `items/`, `states/` or `utils/` below are under
`src/game/`. See also [sphere landmarks](sphere-world-landmarks.md),
[Ice Grave](ice-grave.md), [liquids](liquid-revision-v2.md) and
[preview refinement](world-preview-refinement.md). Running code and captured
output settle discrepancies with older design notes.

## 2. Establish the reference before extraction

### Gate A — inventory and differential runner

1. Trace each feature from first write through later removal, relabeling,
   geometry, every reader, preview and loading. Search for `TerrainOp`,
   `.features`, `hasFeature`, `LandmarkKind`, material keys, salts and derived
   fields. Include implicit effects such as changing vegetation to NONE.
   Record a table per topology and supported version range with ordered stages,
   reads, writes, scalar types, thresholds, salts, random streams, tie rules,
   bounds, owner metadata and consumers. Add fixture IDs to each row.
2. Build an independent, frozen headless reference exporter from the starting
   tree with only test instrumentation added. Keep its source revision plus
   small instrumentation patch or reproducible build instructions under tests.
   Build the candidate exporter separately. Give each its own matching assets,
   output root and caches. Both run production code. Never let an extraction
   change a helper shared by both sides. Verify the exporter against existing
   fingerprints before freezing it. Keep it runnable through final review.
3. Define a versioned test-only stream of explicitly serialized fields in
   canonical coordinate order. Include an input manifest and stage markers.
   Compare records directly, streaming large outputs in bounded batches. Use
   digests for quick localization and durable small regressions. Require full
   field comparisons in the differential runs, including all-air chunks.
   Never compare struct padding, addresses, temporary indices or unordered
   iteration. Translate keys to the frozen order in tests only. Separately
   verify actual tile numeric IDs and their resource mappings.
4. Capture every canonical region after each observable placement barrier,
   after hydrology/relabeling and at final publication. Compare feature keys,
   owner/member relationships, site geometry and selectors, shared levels,
   climate, land, heights, water distance, river direction/strength, biome,
   vegetation, crust and all other generation inputs. Compare derived owners
   at query time when the reference stores only enough data to reconstruct
   them. Match integer values and floating-point bit patterns for corresponding
   generation fields in the same build environment.
5. Compare production column samples and **every tile at every local x/y/z**
   in each declared chunk, including empty space, buried layers, block and data
   IDs, shapes and pieces, fluids and levels, cover, ice, snow, generated flora
   and auxiliary state. Compare side stores separately where applicable.
   Include ground, substrate, roof, water and material queries, conservative
   bounds, collision, LOD samples, generated reservoir/source identities and
   landing decisions. Freeze time, weather and simulation inputs. Record
   baseline generation separately from post-load overlays and simulation.
6. Fail on missing, duplicate, unexpected, truncated or empty records, unequal
   input manifests, unvisited required features and unmatched coordinates.
   Report seed, settings, versions, topology, stage, owner, region, chunk,
   world and local tile coordinates, field, expected and actual values. Print
   a single-case replay command. Add negative controls that flip one region
   membership, one tile field, one float bit and omit one chunk. All must fail.
   Prove reference vs itself passes first.

### Required coverage

- Freeze a checked-in corpus manifest with explicit seeds, sizes, settings,
  coordinates, vertical ranges, expected counts and coverage assertions.
  Discover natural sites once using the reference. Never let the candidate
  choose the coordinates to test. Cover each reachable feature on each
  topology and assert intentional absences. Supplement rare cases with
  controlled production inputs. Exercise both sides of strict thresholds.
- Compare **all regions** of every declared world. Include small fallback and
  no-eligible-site worlds, partial cells, larger multi-site worlds, ordinary
  negative cases, conflicting candidates and overlapping effects. Exercise
  both topologies and verify rejection of other save versions.
- Exhaust all tiles of bounded fixtures. For larger worlds freeze complete
  chunk sets through the affected vertical range plus margins, owner centres,
  edges, rims, substrate, waterlines, roofs, adjacent unaffected ground,
  chunk/region corners, both Torus wraps, signed sphere images, folds, poles
  and rotated strips. Include entire vertical stacks for representative sites.
  Compare aliases to the proper reference image. Report actual coverage,
  including untested areas. Sampling large worlds cannot prove equality for
  every seed. The zero-difference requirement applies everywhere.
- Repeat with one and multiple bounded workers, reversed chunk order, cold and
  warm caches, cancellation/restart and save/reload. Include both untouched and
  edited chunks, fresh worlds and current saves. Compare a fixed
  small suite on each slice and run the complete offline corpus before removing
  any reference path and before final acceptance.
- Add Release-safe tests using `tests/support/test.hpp`, `tests/unit/game/world/`,
  `tests/integration/`, `tests/fixtures/` and `tests/support/`. Register sources,
  driver cases and CTest names together. Keep large exports under `build/`.
  Retain small reviewed fixtures, case manifests and a reproducible offline
  comparison command after cleanup. Record generation time, throughput,
  allocations and peak memory now on the same fixed workloads used later.

## 3. Authority and runtime representation

### Gate B — load, resolve and compile

Add a focused feature module under `world/generation/`. Keep parsing, compiled
operations, world-owned state and presentation separate. Register production
sources in the game build and the headless test target as appropriate.

- Store one definition per file under `assets/data/features/<family>/*.json`.
  The recursive data scan in `generate_assets.py` already groups files by the
  first directory. Verify the generated manifest and register the type in
  `src/render/resource_manager.cpp` through the asset interface. Provide the
  same compiler to headless tools. Preserve block file ordering.
- Parse raw definitions first. Resolve references only after all participating
  data types are available. Validate schema version, required fields, unknown
  keys, duplicates, finite numbers, exact integer ranges before narrowing,
  units, distributions, bounded footprint/halo costs, parameters, block
  capabilities, topology support, tags and stage dependencies. Reject cycles,
  illegal forward reads and ambiguous writes. Give file, feature ID, field
  path and reason. No partially published registry or silent fallback.
- Assign stable namespaced keys such as `base:volcano`. Resolve to compact
  runtime IDs, typed condition trees or instruction lists, prebound material
  IDs, field samplers and ordered effects. Preserve float vs double, operation
  grouping, rounding, seed width, salt values and random draw order. Never
  derive existing seeds from names, load order or runtime IDs.
- Publish one immutable compiled generation context per world. Pass owned
  snapshots to generation jobs, terrain neighborhoods and preview workers.
  Never access mutable registries, parse JSON, resolve strings, allocate
  per column or scan all installed definitions per tile. Cancel and retire
  old work safely on replacement. Keep spatial queries bounded.
- Test valid, malformed, contradictory, cyclic, missing and out-of-range
  definitions. Shuffle files and registration order. Verify unchanged results
  and diagnostics. At this gate the existing path still generates the world.

### Authoring contract

Finalize field spellings after the inventory. Document defaults and units.
Keep simple definitions short. This illustrative condition reproduces the
Torus beach predicate only. Inventory the separate sphere rule before shipping.

```json
{
  "schema_version": 1,
  "id": "base:beach",
  "placement": [{
    "topology": "torus",
    "stage": "regional",
    "strategy": "per_region",
    "when": {
      "all": [
        {"field": "land", "in": ["plains"]},
        {"field": "water_distance", "eq": 1},
        {"field": "temperature_c", "gt": -5}
      ]
    }
  }]
}
```

Expose ordered placement rules with explicit stage, priority, eligibility,
read scope, candidate strategy, optional roll, conflicts, fallback and writes.
Allow named shared noise fields, reusable profiles, tags, footprint parameters,
ordered terrain/material effects, environmental modifiers, localization and
optional atlas metadata. Define deterministic tie-breaks matching the reference
for base content. Use explicit arrays for ordered operations. A feature may
have several rules at different stages or only react to a hydrology result.

C++ owns reusable algorithms, topology, numeric semantics and execution.
Assets own feature decisions, composition, constants, identities and materials.
A dispatch table mapping each base key to its former generator fails this
design. Keep complex native operations where decomposition loses precision
or efficiency, but parameterize them and demonstrate reuse under another ID.

### Gate C — feature sets, instances and persistence

- Use the compiled catalog as runtime authority. Prototype a compact
  interned set handle versus an inline mask with sparse overflow. Benchmark
  memory, edits, queries and neighborhood capture on a 2048² world and dense
  mod fixtures. Retain the 64-byte `Region` limit. Avoid per-region containers.
  Test more than 64 distinct features, including simultaneous membership.
  Build mutable candidates in isolated buffers and publish stable sets at the
  correct barriers. Never use a parallel insertion index to break ties.
- Separate membership from spatial instances. Store or reconstruct canonical
  owners, footprints, levels, strip selectors and effect parameters. Distinguish
  two instances of one kind and one instance spanning many regions. Preserve
  the current ravine code and salt-pan datum through conversion. Carry needed
  data into captured halos and preview stages without dangling handles.
- Migrate `utils/region_enum_maps.hpp`, `items/{rock,soil}.hpp`, layer and soil
  filters, UI enumeration and `PreviewCell::features`. Map existing asset
  spellings explicitly. Preserve any-of vs all-of queries and absence semantics.
  Use capabilities or resolved tags for consumers such as water exclusion.
- Audit `world/save/{world_map_codec,save_catalog,world_meta}.*` and the chunk
  baseline path. Reject incompatible worlds before writing. Preserve current
  post-load delta relabeling. Never reuse retired IDs.
- Version the new region representation and related sections together. Store
  a stable key dictionary, set memberships, sparse instance data and a
  world-owned snapshot of resolved generation definitions with explicit
  defaults, operation versions, salts, material-role bindings and relevant
  dependency fingerprints. Serialize portable keys and lossless values.
  Never serialize pointers, native layouts or process IDs. Validate lengths,
  indices, owners, duplicate keys and cross-section consistency before use.
- New worlds snapshot their generation content at creation. Recompile that
  snapshot on load, including for unexplored chunks. When snapshots become
  required, bump the format and reject worlds without one. Test
  changed, missing and reordered assets. A removed feature file is harmless
  when its complete snapshot and dependencies remain usable. If operation
  versions, block mappings or other essential dependencies cannot be restored
  exactly, fail before writing with an actionable compatibility diagnostic.
  Keep the original save intact. Protect existing saves from older readers
  silently ignoring essential new sections.
- Keep display-only icons, translations and UI styling outside generation
  identity. Let missing presentation fall back to a key or no icon on reload.
  Prove that changing only artwork leaves region and tile streams unchanged.

**Exit** — Compare reference and candidate before and after save/reload,
including fresh generation next to edits. Confirm feature keys survive shuffled
registration. Ensure a changed definition affects new worlds only.

## 4. Migrate generation in vertical slices

Start at `world/generation/{world_generator,sphere_generation,landforms,
terrain_sampler,surface_sampler,location_generator}.*` and
`landmark_topology.*`. Trace into `world/hydrology/`, `world/weather/`,
`world/chunk/`, flora, preview and saves. The sequence below is development
order. It does **not** prescribe runtime pass order. Capture the exact two
runtime schedules first, including version-conditional branches, barriers and
the distinction between reading original candidates and finalized flags.

For each slice, port the asset and its readers together. Keep a temporary
adapter for unmigrated consumers if needed. Run Gate A after every slice on
the whole mixed pipeline. Check unaffected features as well as migrated ones.
Do not enable both implementations for the same effect. Stop at the first
difference, isolate the earliest divergent stage, fix it and rerun. Keep
migration switches test-only and remove them at final cutover.

### Gate D — regional selectors

1. Implement typed comparisons, ranges, membership, negation, all/any, climate,
   elevation, biome, crust, vegetation, water distance, flow, neighbors, tags
   and existing features. Support independent seeded rolls and shared field
   sampling with explicit coordinate transforms. Preserve the Torus tileable
   fields and Sphere direction fields, even for otherwise identical rules.
2. Port Beach, Coral Reef, Permafrost, Desert Dunes, Clearing, Dense Forest,
   Burned Area and Dead Zone placement. Keep topology-specific absences.
   Preserve changes to vegetation, removal of dense forest, later removal of
   marine flags and distinct roll order. Test equality at every threshold.
3. Support cell and site candidates, footprints, priority/exclusion, member
   writes, post-pass removal, fallback scans and deterministic reductions
   before the first dependent family. Use topology helpers for signed images,
   clipped partial cells and rotations. Keep worker reads race-free.

### Gate E — effects and materials

- Extract `vegetation_flags.hpp`, ground-cover, soil and flora effects into
  ordered operations. Preserve regional blending, patch noise, independent
  detail rolls, pile heights, substrate and fertility. In the reference ash
  patches use **Burned Area** weights. Do not move them to Dead Zone.
- Replace hardcoded lookups in `TerrainNeighborhood::captureRegion` and related
  chunk, LOD and simulation readers. Bind ash, basalt, volcanic vent, salt
  crust, permafrost and glacier materials through asset slots. Bind shared
  frozen water and snow deposit roles in a separate world material definition.
  Resolve once against the block registry. Validate required solid, fluid,
  thermal and phase behavior as applicable. Preserve legacy optional behavior
  where a version explicitly requires it.
- Distinguish visual layers from physical processes. A new block selected for
  an inert layer must not accidentally create a heat source. Route vent heat,
  lava, freeze/thaw and snow through explicit effects and shared contracts.
  Limit weather changes to required bindings. Defer a general material physics
  redesign. Test alternate compatible blocks and invalid role bindings.
- Share the same evaluated geometry, layer order, bounds and effects across
  detailed columns, tile filling, natural shapes, collision, sky/roof queries,
  LOD, edit baselines and preview. Avoid parallel approximation formulas.

### Gate F — landforms, one row per reviewable slice

| Slice | Extract and configure | Required edge checks |
| --- | --- | --- |
| Plateau and Crater | Radial profiles, selected footprints, overlap priority, lowest untouched fallback roll, pools | Small worlds with and without candidates, seam overlaps, volcano exclusions |
| Salt Flats and Badlands | Cluster selection, noisy edges, common minimum elevation, flattening, uplift, erosion, shore fade | Partial cells, pan levels on every member, dry veto after water, crust and flora |
| Volcano | Stable site selection, cone and summit profiles, merge rule, vent, materials, dry probes, lava volume and thermal source | Peak/base bounds, overlapping cones, soil on flanks, water contact, cooling, edits, atlas anchor |
| Ravine | Directed multi-region strip selection, owner recovery, curved carving | Six-region cells, two-to-five member strips, selector on every member, clipped and rotated images |
| Cliff | Ridge ownership, exclusion, projected roof and overhang | Three-by-three cells, post-hydrology rejection of entire cell, supporting walls, LOD |
| Glacier | Site selection, accumulated depth, substrate and exposed walls | Neighbor influence, crest snow, rock below, ice placement |

Use reusable footprint, profile, displacement, layer and blending operations
where they reproduce the exact math. Preserve analytic formulas where a point
curve would only approximate them. Derive conservative influence and height
bounds for each operation. Reject unsupported extents or extend captures and
indexes before accepting them. Check global queries against captured local
queries, including just outside influence.

### Gate G — water and climate

- **Oasis, Swamp, Marsh.** Reuse pocket and mosaic operations. Match local
  datum, water depth, bank eligibility, river precedence, vegetation, reservoir
  identity and changes after disturbance. Preserve dune/lake reclassification.
- **Lake, Delta.** Expose derived basin and distributary results as rule inputs.
  Keep river routing and fluid solvers native. Preserve depression replay,
  coastal cleanup, fan relabeling during creation and loading, and downstream
  invalidation. Never approximate a generated water body with a climate roll.
- **Sea Ice, Ice Sheet, Ice Grave.** Preserve overlapping flags, interpolation,
  freeze depths, snow, climate modification and suppression rules. Keep Torus
  bands distinct from Sphere caps. Verify `features/ice_profile.*`, `surface_ice.*`,
  `polar_snow.hpp`, reservoir initialization and weather updates. Check zero,
  partial and full-depth ice, deep water, seams and older versions.

**Exit** — All 24 definitions active through the asset path. Require exact
region, tile and consumer comparisons, including every intermediate cleanup
stage. Demonstrate a new composite landform and an independent clone of an
existing family in test assets without adding native feature cases.

## 5. Gate H — atlas icons and other consumers

**Every feature can independently declare top-down and side-view icons.**
These are optional presentation assets. The current volcano is a procedural
symbol drawn from its generated owner. Other flags also affect surface color,
ice cracks, forest/wetland decoration, refinement and symbol suppression.
Keep these channels separate so adding a symbol never changes the surface.

Example fragment inside a mod feature definition, using illustrative keys:

```json
{
  "atlas": {
    "anchor": "owner",
    "priority": 20,
    "top_down": {
      "texture": "features.frozen_crater_top",
      "pivot": [0.5, 0.5],
      "min_px": 6,
      "max_px": 30
    },
    "side": {
      "texture": "features.frozen_crater_side",
      "pivot": [0.5, 0.85],
      "min_px": 11,
      "max_px": 30
    }
  }
}
```

1. Use transparent images in `assets/textures/features/` and manifest texture
   keys. A view may instead select a reusable procedural drawing operation
   with parameters. Support exactly one source per declared view. Omitted
   view means no symbol there. Never substitute the other orientation. Check
   texture existence, size limits, normalized pivot from the upper left and
   positive ordered width bounds. Preserve image aspect ratio. Diagnose bad
   references at authoring time. A missing cosmetic on an otherwise usable
   save must not invalidate terrain.
2. Move the existing overhead caldera and side mountain profile drawing into
   reusable procedural styles selected by the base volcano JSON. Retain the
   other existing raster branch where applicable. Preserve palette, snow,
   dimensions, occlusion, legibility at planetary zoom and exact anchor.
   Do not replace procedural art with an approximate static image. Ensure
   both styles and texture icons work under unrelated mod feature IDs.
3. Trace `world/preview/preview_{stage,build,symbols,raster,atlas,surface}.*`.
   Replace the feature-specific scan in `drawVolcanoes` with generic symbol
   candidates. Carry stable identity, world-space anchor, footprint, relief,
   style and priority. One mark per canonical instance, with explicit region
   centre anchoring for ownerless flags. Use the real summit for volcanoes.
   Preserve the current descending peak then ascending X/Z order. Define
   deterministic layer, priority and stable key/owner tie-breaks for mods.
   Respect rivers, peaks, trees, occupied pixels, water, clipping and margins.
4. Use `side` for illustrated profile views and `top_down` for overhead and
   planet compositions. Follow the existing request flags and separate terrain,
   relief and decorated outputs. Preserve the early return for actual sampled
   surface views where feature icons were absent. Do not paint icons into
   terrain-only buffers. Keep Torus periodic copies, Sphere nonperiodic atlas
   edges, fold thinning and current projection behavior. Resize and pan by
   reprojecting world coordinates. Never reroll placements for a viewport.
5. Provide immutable decoded CPU pixels to the worker rasterizer. Reuse the
   preview sprite pipeline where suitable. No GPU access or disk reads per
   symbol. Include presentation revision in relevant preview cache keys,
   preserve cancellation, and support staged generation and completed worlds.
   Keep spatial and full scans equivalent.
6. Replace fixed-bit iteration in `states/create_world_state.cpp` with localized
   feature labels and stable ordering. Supply a readable fallback for mods.
   Audit gameplay inspection, filters, map legend and terrain shading for
   remaining implicit identity checks. Keep legacy labels and order.

**Tests** — Freeze pre-migration CPU raster outputs at fixed sizes and seeds.
Compare base symbol anchors, occupancy and pixels exactly for side, overhead,
planet and terrain-only outputs. Extend `preview_atlas_keeps_planetary_volcano_icons_visible`,
`preview_symbols_anchor_to_terrain_and_avoid_water`,
`preview_sphere_planet_thins_symbols_across_folds` and
`sphere_landmark_volcano_preview_matches_generated_centre`. Use two visibly
different asymmetric test sprites to verify orientation, pivot, alpha and
clamping. Cover single-view and no-icon definitions, absent textures, ownerless
regions, multi-region deduplication, clipping, competing priorities, seams,
folds, resize, cancellation and cache refresh. Swap only the icons and rerun
Gate A. Verify visually in world creation on both topologies when a display
is available. Record screenshots or state exactly what remains unverified.

## 6. Gate I — performance, cleanup and delivery

Measure the same build, hardware, seeds, worker limits and workloads as Gate A.
Report repeated timings and variance, peak memory and allocations, separating
loading from region generation, column sampling, chunk generation, LOD and
preview. Initial regression budgets are 10% for region generation and 5% each
for column sampling, chunk generation and LOD. Investigate overruns and report
unresolved ones. Never relax exactness for speed. Stress many inactive features
and dense overlapping effects. Verify no new per-column heap allocation.

Optimize only measured costs. Prebind parameters, group operations by stage,
reuse identical field samples, index spatial instances and skip absent effects.
Do not reassociate arithmetic or share samples with different precision,
coordinate frames, seeds or evaluation semantics. Rerun parity after each
optimization.

Suggested commands from the repository root after configuring tests:

```sh
cmake --build build --target world_logic_tests --parallel 8
ctest --test-dir build -N -R 'game\.world\.(feature_|landform_|sphere_|preview_|volcano_)'
ctest --test-dir build --output-on-failure --no-tests=error -j 4 \
  -R 'game\.world\.(feature_|landform_|sphere_|preview_|volcano_)'
cmake --build build --parallel 8
ctest --test-dir build --output-on-failure --no-tests=error -j 4 -LE device
```

Register new quick comparisons under `game.world.feature_*`. Verify actual
discovery and run the full offline differential command separately. Document
its exact invocation and reference build procedure in the test guide before
Gate A closes. Repeat in Release. Use bounded build parallelism throughout.
Before rebuilding after asset changes verify the shader compiler path, run
`python3 generate_assets.py`, review the manifest including block ordering,
and check copied assets for stale files. Follow the localization workflow for
new strings. Run the app and exercise changed resources where supported.

### Final acceptance checklist

- [ ] All 24 base definitions ship in JSON. No feature-specific dispatch by
      name, enum, block key or asset order in the generation path.
      New features can combine existing operations and declare either icon.
- [ ] Every migration slice has a comparison report. Final runs show zero
      missing records, zero region mismatches and zero tile mismatches.
      Existing fingerprints remain unchanged. Include coverage per topology,
      version, feature, stage, region, chunk and tile count.
- [ ] Fresh generation, snapshot reload, adjacent new chunks,
      saved edits, previews and world queries agree with their references.
      Test missing dependencies without overwriting saves.
- [ ] A test-only mod exercises a new ID, placement, composite geometry,
      alternate material, effects, both texture icons and save round-trip.
      Removing it from a new game's content restores exact base output.
- [ ] Report benchmarks, memory and remaining limitations. Remove temporary
      production bridges and duplicate generators only after the full gate
      passes. Retain the independent reference procedure and regression suite.
- [ ] Write `docs/modding/features.md` with a minimal feature, composite
      landform, top-down and side artwork, operation reference, units, ordering,
      conflicts, material roles, validation errors, manifest regeneration and
      save behavior. Update affected guides and handoffs in the same change.
