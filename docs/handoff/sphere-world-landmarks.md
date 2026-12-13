# Handoff: sphere-world landmark parity

Status: **in progress; steps 0-5 are done. Torus remains the reference
implementation.**
Prepared on 2026-12-12.

This plan covers the landmark work deferred in
[`sphere-world.md`](sphere-world.md). It does not change `IDEA.md`.

## 1. Goal and scope

Sphere worlds currently have a continuous base surface, climate, rivers and
basic biome flags, but none of the landmark families that make a Torus world
recognisable. This plan brings the same families to `SphereOctahedral` without
changing Torus generation or existing Torus saves.

Landmarks in this plan:

- volcanoes, including basalt, summit vent, lava pool and thermal source;
- cliffs, including attached overhangs;
- ravines, including the bounded strip landmark introduced by generator 48;
- plateaus and craters;
- badlands and salt flats;
- oasis, swamp and marsh wetlands;
- floodplains;
- landmark water bodies and their reservoir identities;
- landmark trees (massive species), which are already partly sphere-aware;
- deltas and mangroves as an optional final family.

Ice Grave is deliberately excluded. It is a Torus polar-band layout and the
existing sphere design says sphere worlds use ordinary latitude-driven polar
climate. Sphere natural-shape ramps are also not a prerequisite; a sphere can
carry the same landmark logic on full cubes first. Visual parity for cliff
overhangs and ravine walls may be improved later by that separate migration.

The target is not merely that the feature flags exist. A landmark must have the
same behaviour in every consumer:

- region selection and map labels;
- detailed chunk columns, collision and meshing;
- distant terrain and LOD material/surface sampling;
- generated hydrology, pockets and reservoir accounting;
- flora, tree and ground-cover exclusion;
- preview raster, symbols and landing selection;
- save/load round-trip and old-world compatibility.

## 2. Current state and blockers

The deferred limitations are recorded in `sphere-world.md`. The code-level
blockers are:

1. **No sphere landmark selection.** `WorldGenerator::generateSphere()` runs
   `generateSphere` in `generation/sphere_generation.cpp` and never executes
   the Torus `generateFeatures()` pass in `generation/world_generator.cpp`.
   The sphere feature pass only sets sea ice, ice sheet, glacier, permafrost,
   beach, desert dunes, clearing, dense forest, coral reef and lake/oasis flags.
2. **Sphere terrain shaping skips every landmark field.**
   `TerrainSampler::normalHeightsAt()` returns the continuous sphere base and
   hydrology carve immediately. It never applies `VolcanoField`,
   `LandmarkField`, `RavineField`, cliff shaping or landmark ceilings.
3. **Sphere hydrology skips landmark water.** `GeneratedHydrology::build()`
   calls `landmarks.buildWater(world)` only for non-sphere worlds. Oasis,
   swamp, marsh and floodplain pockets therefore do not exist on a sphere.
4. **Landmark geometry assumes independent X/Z wrapping.** `landforms.cpp`
   uses `WorldWrap::deltaf`, `wrapRegion`, `wrapRegionZ`, independent X/Z
   periods and periodic `SoilGenerator::field` noise. That is invalid on the
   octahedral atlas, where canonicalization uses the joint block parity and a
   seam image can be rotated 180 degrees.
5. **Bounded cell layouts assume a finite map edge.** Cliff cells, ravine
   cells and badlands/salt clusters currently either clip at the world edge or
   require the whole candidate to fit inside the grid. A sphere has no edge.
6. **Torus feature selection is a large ordered pass.** Wetlands depend on
   rivers, aquifer saturation and `LayersGenerator`; floodplains depend on
   reaches; volcanoes remove competing features; cliffs and ravines run after
   other families. A sphere port must preserve that order and its conflict
   rules.

Landmark trees are the exception. `placeTreeLandmarks()` already checks
`blocksAtlasSeam` and is used by `WorldEntry` and `ChunkManager` on a sphere.
Their remaining work is verification, habitat parity and preview symbols, not a
full family port.

## 3. Design rules

- **Canonical identity stays canonical.** A landmark owner, feature flag,
  ravine selector, placed body and reservoir record belong to one canonical
  region/tile/object. Distinct required signed images share that identity.
- **Evaluate local geometry in the caller's signed chart.** An owner is
  described by its canonical centre, radius and salt. A sampled column tests
  the required local images of that owner using `SurfaceTopology`; it never
  wraps X and Z independently.
- **Global searches use canonical region IDs and finite image candidates.**
  Feature selection, overlap scans, cell membership and BFS must terminate on
  the finite atlas graph. They must not enumerate the infinite unwrapped
  tiling.
- **Seam-crossing candidates are supported by default.** A plateau, cone,
  ravine strip, wetland mosaic or pan may cross any outer edge, side midpoint or
  South-corner sector. If a family cannot reasonably be represented across a
  seam, the fallback is to reject only that candidate near the seam, never to
  invent a per-axis wrap.
- **Noise has one author for each shape.** Torus keeps periodic
  `SoilGenerator::field`/`unit` paths unchanged. Sphere small-scale fields use
  the shared spherical field or a seeded 3D noise evaluated from
  `sphere_octahedral::directionFromAtlas`; they are C0 across seams, with the
  accepted derivative crease at the inner equator and octant lines.
- **Torus is byte-for-byte.** Every shared refactor is guarded by
  `world.isSphere()` or a new sphere generator version. Record a Torus
  region/chunk hash baseline before touching shared code and keep the existing
  Torus tests green.
- **Feature versioning.** Add a sphere landmark generator version after the
  current `SphereHydrologyVersion`. Existing sphere saves keep their current
  maps. A new sphere world gets the new version and the landmark families.
- **Order of operations in the surface path.** Base surface, then broad and
  bounded landmarks, then ravines, then hydrology carve, then cliff overhangs.
  Hydrology must be built from the same shaped base so reaches and outlets
  follow the benches, cones and pans. `baseOnly` probes still skip landmarks.

## 4. Implementation steps

Each step must build, run its focused tests and keep the Torus baseline green
before the next step. Steps 0 and 1 are shared foundations; steps 2-8 are
independent family slices once those foundations exist. Do not expose a
partially shaped family in a new world until its terrain and hydrology paths
both exist.

### Step 0: baseline and seam-safe landmark kernel

**Files**

- `src/game/world/generation/landforms.{hpp,cpp}` or a small new
  `generation/landmark_topology.{hpp,cpp}` registered in the game target and
  the headless `world_logic_cpu` test library.
- `src/game/world/generation/terrain_sampler.{hpp,cpp}` only for helper
  storage, not behaviour yet.
- `tests/unit/game/world/sphere_topology_tests.cpp` and
  `tests/unit/game/world/landform_tests.cpp` (or a new focused test file).

**Work**

1. Record the pre-change Torus baseline (region-array hash and representative
   chunk hashes) if it is not already asserted by
   `game.world.torus_baseline_region_and_chunk_hashes`. Record a small sphere
   baseline for a fixed seed and atlas size: region flags, heights and river
   summary.
2. Add bottom-level helpers that all landmark fields can share:
   - nearest required owner image at a signed point or canonical tile;
   - signed chart delta and distance from a sample to an owner centre;
   - finite enumeration of canonical regions touched by a footprint or region
     cell, including rotated images;
   - topology-aware four- and eight-neighbour region steps;
   - canonical cell ownership for 3x3, 6-region and cluster cells using
     floor division, with a clear rule for the last partial cell;
   - sphere-safe small-scale noise sampling, or a documented adapter to
     `SurfaceField`.
3. Store `SurfaceTopology` in `VolcanoField`, `LandmarkField` and
   `RavineField` (from `TerrainNeighborhood` during a halo build, from
   `World::topology()` during a global `buildWater`). Keep the Torus branch
   delegated to the existing `WorldWrap` periods.
4. Add tests that are independent of any family:
   - an owner and sample on the same side of every edge, and on opposite
     sides, produce the expected local distance;
   - a footprint that reaches a side midpoint is found through both required
     images and no canonical region is missed;
   - canonical cell ownership is unique at every region, and a cell crossing
     the seam enumerates the finite set of member regions;
   - sphere noise is equal from both sides of an outer edge and at both poles;
   - Torus helper results are unchanged.

**Tests**

- `game.world.sphere_landmark_*` focused cases for edges, corners, side
  midpoints and poles.
- Existing `game.world.torus_baseline_region_and_chunk_hashes`,
  `game.world.sphere_*`, `game.world.wrap_*` and `game.world.preview_*`
  remain green.

**Acceptance**

- New helpers are used by tests but no landmark family is selected or shaped
  yet.
- No visible Torus or sphere change; existing hashes match.
- The helper API is sufficient for a footprint that crosses a seam; no
  per-axis modulo remains in the new path.

### Step 1: sphere feature pass, shaping spine and hydrology hooks

**Files**

- `src/game/world/generation/world_generator.cpp` and `.hpp` (extract reusable
  selection rules from `generateFeatures`).
- `src/game/world/generation/sphere_generation.cpp` (call the shared pass after
  base features and rivers, before hydrology).
- `src/game/world/generation/terrain_sampler.{hpp,cpp}` (sphere post-shaping
  spine).
- `src/game/world/hydrology/generated_hydrology.cpp` and `.hpp` (enable the
  sphere landmark owner).
- `src/game/world/save/world_meta.hpp` (new sphere landmark version).
- `src/game/world/preview/*` only if the existing flag-driven raster needs a
  sphere capture hook.

**Work**

1. Add a sphere landmark generator version after `SphereHydrologyVersion`.
   Keep existing sphere saves on the old generator path.
2. Extract the shape-independent eligibility rules from the Torus feature pass:
   `siteEligible`, dry-land checks, river veto, water distance, ice/glacier,
   land type, climate and vegetation. The extraction must not change Torus
   selection order.
3. Run the shared feature pass for a sphere after the baseline biome/feature
   pass and after rivers. Keep Ice Grave disabled. Use `assets` for
   `LayersGenerator`; `generateSphere` currently discards `assets`.
4. Convert the sphere height path in `normalHeightsAt` from
   `base -> hydrology carve` into a shared post-processing sequence:
   `base -> volcano -> bounded landmarks -> ravine -> hydrology carve` when
   not `withoutLandforms`. Broad and bounded landmarks must be applied before
   carve so rivers follow final benches, cones and pans.
5. Enable `GeneratedHydrology::build` to call the sphere-aware
   `landmarks.buildWater(world)` when the world version has sphere landmarks.
   Keep the existing Torus behavior unchanged.
6. Enable `landmarks.resolveReachStages` for the sphere and verify that
   `landmarks.regionCeiling`, `ceilingAt`, `waterAt`, `needsLocalGround`,
   `connectedAt` and `mayContainBody` route through the seam-aware field.
7. Choose one simple family as the vertical slice for this step. Plateau or
   crater is preferred because it exercises footprint ownership, shaping,
   overlap and hydrology exclusion without lava or reach stages.

**Tests**

- A selected plateau/crater has the same surface height when sampled from both
  sides of every outer edge and at the South-corner sectors.
- The feature flag exists exactly once per canonical region and is stable
  across worker counts and cancellation.
- Sphere hydrology sees the shaped base and does not create a phantom bench,
  pocket or river clearance.
- An old sphere save (generator below the new version) loads with no landmark
  flags and no water-body records.
- Torus baseline hashes and feature-selection tests remain unchanged.

**Acceptance**

- One family is visible through flags, detailed columns, LOD and preview.
- The shared feature pass is the only selection authority for both shapes.
- No family beyond the vertical slice is enabled yet.

### Step 2: plateaus and craters

**Files**

- `src/game/world/generation/world_generator.cpp` (selection and small-world
  fallback).
- `src/game/world/generation/landforms.{hpp,cpp}` (`LandmarkField`,
  `landmarkFootprint`, overlap and ceiling rules).
- `src/game/world/generation/terrain_sampler.cpp` (already through step 1).
- `src/game/world/preview/*` if symbol placement or label rules need the
  footprint.

**Work**

1. Select `FeatureMask::PLATEAU` and `FeatureMask::CRATER` from sphere
   regions with the same land, height, river and climate rules as Torus.
2. Resolve two nearby wide relief sites by stable owner key using
   topology-aware distance, including pairs whose footprints meet across a
   seam.
3. Preserve the small-world fallback that chooses the best unused crater roll
   when no crater was selected.
4. Make `LandmarkField::at`, `shape`, `regionCeiling`, `ceilingAt` and
   `dryAt` return the same result from either image of a seam-crossing owner.
5. Keep volcanic, wetland, river and cliff conflict removal ordered exactly as
   on Torus.

**Tests**

- Bench and rim heights across an outer edge, a side midpoint and a South
  corner.
- Overlap rejection at a seam; no new overlap introduced by images.
- No landmark inside a river bed or marine region.
- Detailed chunk columns agree with the LOD sampler.
- Preview marks the same canonical site that gameplay generates.

**Acceptance**

- Plateau/crater parity is complete for selection, shape, water exclusion,
  LOD, preview and save/load.

### Step 3: volcanoes

**Files**

- `src/game/world/generation/world_generator.cpp` (province, size and conflict
  selection).
- `src/game/world/generation/landforms.{hpp,cpp}` (`VolcanoField`).
- `src/game/world/generation/terrain_sampler.cpp` (basalt, vent, lava and dry
  summit paths).
- `src/game/world/hydrology/generated_hydrology.cpp`,
  `src/game/world/hydrology/lava_flow.*` and thermal-source tests as needed.
- `src/game/world/preview/*`.

**Work**

1. Select volcano provinces, cluster cores and background sites on sphere
   region coordinates with stable hashes. A province that crosses a seam must
   use the same owner key and size on both sides.
2. Make `VolcanoField` find the nearest required image of each cone, so a cone
   footprint crossing a seam shapes both sides continuously.
3. Preserve the summit form: crater floor, rim, dry summit, basalt substrate,
   one vent block, lava pool and thermal vent source.
4. Keep the volcano conflict removal of crater, dunes, salt, badlands,
   plateau, ravine and cliff.
5. Verify that hydrology refuses water in the summit and that lava is not
   treated as water in the generated reservoir ledger.

**Tests**

- A cone straddling an outer edge has continuous rim and floor heights from
  both sides.
- Exactly one vent column and one lava pool per owner; thermal source registers
  and removes correctly after chunk load/unload.
- Hydrology has no water in the summit; volcano dry test matches.
- Preview draws the cone at the generated centre.
- Torus volcano tests remain unchanged.

**Acceptance**

- Volcano selection, shape, materials, lava, thermal source, preview and
  hydrology are equivalent in behaviour on Torus and sphere.

### Step 4: cliffs

**Files**

- `src/game/world/generation/landforms.{hpp,cpp}` (`CliffCell` sphere
  ownership).
- `src/game/world/generation/terrain_sampler.{hpp,cpp}` (`cliffLandmarkAt`,
  `heightsAt`, `cliffIntersects`).
- `src/game/world/generation/surface_sampler.cpp` and
  `src/game/world/lod/*` for distant cliff cells and roofs.
- `src/game/world/generation/world_generator.cpp` (selection order and
  conflict rules).

**Work**

1. Define canonical 3x3 cliff cells on the square atlas. Every region belongs
   to exactly one cell; a cell crossing the seam is still one owner, and its
   ridge is reconstructed from the caller's signed image.
2. Select `FeatureMask::CLIFF` after other surface families, exactly as Torus
   does, and reject cells whose centre is water, river, lake, delta, wetland,
   floodplain, volcano, ravine or other landmark.
3. Apply the cliff landmark in the sphere `heightsAt` path after normal
   post-shaping, preserving the ordinary floor and projecting roof fields.
4. Ensure `SurfaceSampler`/LOD use the same cliff cell and roof data as near
   chunks, including at rotated images.
5. Keep the old per-edge roof behavior for compatible saved generator
   versions; only new sphere worlds use the landmark version.

**Tests**

- A ridge crosses an outer edge and a side midpoint; the roof top, underside,
  floor and gap match from both images.
- Detailed columns, LOD and structure/sky queries report the same cliff.
- An asymmetric ridge at a rotated image is not mirrored incorrectly.
- No cliff cuts a river, lake, wetland, volcano or other landmark.
- Existing Torus cliff tests remain green.

**Acceptance**

- Cliff selection and overhang geometry are seam-correct on sphere, with
  matching near/LOD output.

### Step 5: ravines

**Files**

- `src/game/world/generation/landforms.{hpp,cpp}` (`RavineStrip`,
  `RavineField`).
- `src/game/world/generation/world_generator.cpp` (cell and selector pass).
- `src/game/world/generation/terrain_sampler.cpp` (ravine shaping and ceiling).
- `src/game/world/preview/*` and save codec tests.

**Work**

1. Define the six-region ravine cell lattice on the sphere. A cell may cross
   an outer edge; a strip that does so keeps one owner key and is reconstructed
   from its signed image.
2. Select a strip that starts on upland and ends on lower ground, using the
   existing scoring and selector deterministic order. Store the selector on
   every canonical member region so a chunk halo can recover it.
3. Make `RavineField` sample the strip in the caller's chart and apply the same
   head/mouth fade and depth.
4. Keep ravines away from rivers, water, wetlands, floodplains and every
   lifted landmark. Preserve the legacy edge-lift behavior only for old
   generator versions.
5. Verify save/load of the selector and that a chunk at either side of a seam
   reconstructs the same strip.

**Tests**

- A strip crosses an outer edge: depth and centreline agree from both sides.
- A strip at a pole or South corner has no missing member region.
- Selector round-trip and deterministic choice across worker order.
- No ravine on water, ice, river, wetland or lifted landmark.
- LOD and detailed terrain use the same ravine dent.

**Acceptance**

- Ravine selection, geometry, save data, preview and LOD behaviour match Torus.

### Step 6: badlands and salt flats

**Files**

- `src/game/world/generation/landforms.{hpp,cpp}` (`LandformCluster`,
  `clusterAt`, `fitsWorld`, `distanceAt`, `weightAt`).
- `src/game/world/generation/world_generator.cpp` (cluster selection and salt
  pan level).
- `src/game/world/generation/terrain_sampler.cpp` (cluster shaping, shore
  fade, substrate).
- `src/game/world/hydrology/generated_hydrology.cpp` for dry pan replay.

**Work**

1. Define cluster cells on the sphere. The cluster reference region and cell
   are canonical; a cluster may cross a seam. Replace `fitsWorld` for sphere
   with a finite-atlas fit rule that also rejects a radius larger than half the
   atlas.
2. Select badlands and salt flats with the existing dry-land, climate, river
   and ice vetoes. Keep one cluster per cell and the same stable owner key.
3. Evaluate cluster distance and noisy margins with seam-aware images and
   sphere-safe noise.
4. Resolve one salt-pan level per province from the lowest actual base height,
   shared by every member region. Keep `landform_level_m` persistence and
   distant replay.
5. Apply the badlands lift/erosion and salt-pan dent before hydrology carve;
   keep the shore fade continuous across seams.

**Tests**

- A badlands cluster crosses an outer edge and continues its lift.
- A salt pan crossing a seam keeps one flat level and no region wall.
- Cluster overlap is rejected deterministically at a seam.
- Salt crust excludes ordinary trees and plants.
- LOD material and detailed columns match; hydrology has no water in the pan.
- Torus cluster tests remain unchanged.

**Acceptance**

- Badlands/salt-flat selection, terrain, material, preview and hydrology are
  seam-correct.

### Step 7: wetlands: oasis, swamp and marsh

**Files**

- `src/game/world/generation/world_generator.cpp` (wetland selection,
  `LayersGenerator` use, oasis roll).
- `src/game/world/generation/landforms.{hpp,cpp}`
  (`wetland_cluster`, `LandmarkField` pockets, water table, mosaic).
- `src/game/world/hydrology/generated_hydrology.cpp` (sphere
  `buildWater`, pockets, ceilings, reach clearance).
- `src/game/world/trees/tree_generator.cpp` and flora generation for bank and
  salt habitat.
- `src/game/world/preview/*`.

**Work**

1. Run wetland selection on sphere with `LayersGenerator` and the captured
   region data, keeping the same aquifer thresholds and sparse oasis roll.
2. Define wetland province candidates on the sphere. A province may cross a
   seam; the same smooth field and fade apply from either image.
3. Build the one-tile mosaic from sphere-safe noise and shape the scrape
   before hydrology carve. The local water table must follow the lowest part
   of the site, not the macro region height.
4. Enable sphere `buildWater` so oasis/swamp/marsh pockets exist globally, and
   keep their body IDs above `LandmarkBodyBase` and below runtime edits.
5. Make `resolveReachStages`, river clearance, ceiling and `needsLocalGround`
   queries seam-aware. Ensure a wetland pool still yields to a reach when the
   river is close.
6. Keep oasis banks, salt exclusion and ordinary tree/flora rules aligned
   between generated chunks, distant LOD and preview.
7. Preserve `removeWetLandmarks` for worlds without water support.

**Tests**

- Oasis, swamp and marsh produce open water and a valid reservoir body on a
  sphere.
- A wetland crossing a seam has a continuous mosaic and water table.
- Wetland water yields to a river; adjacent-region break and ice adoption
  still work.
- Landmark water volumes and save/load round-trip are stable.
- Trees avoid salt crust and use oasis banks on sphere.
- Torus landform wetland tests remain unchanged.

**Acceptance**

- Wetland selection, terrain, water, reservoir accounting, flora/tree habitat
  and preview are equivalent to Torus.

### Step 8: floodplains

**Files**

- `src/game/world/generation/world_generator.cpp` (floodplain selection).
- `src/game/world/generation/landforms.{hpp,cpp}` (floodplain owner,
  neighbour joins, width).
- `src/game/world/hydrology/generated_hydrology.cpp` and
  `generated_rivers.cpp` (reach stage, clearance, bank carve).
- `src/game/world/generation/terrain_sampler.cpp`.

**Work**

1. Select floodplain regions on sphere with the same river, lowland, gentle
   valley and delta-exclusion rules.
2. Build floodplain neighbour bits through `SurfaceTopology`, so a plain that
   continues across an outer edge does not fade on the seam side.
3. Carry the reach stage and width through sphere-oriented river spans, and
   carve the outer bank above the reach stage.
4. Keep the delta rule: a coastal mouth claims the delta and the floodplain
   bench starts inland.
5. Make distant water and reservoir views use the same stage and body.

**Tests**

- A floodplain reach crosses a seam: stage, width and bank height agree from
  both sides.
- Adjacent floodplain regions join without an inner fade.
- A floodplain never creates a pond; its water follows the reach.
- Delta/floodplain exclusion is preserved.
- Reservoir volume and save/reload remain stable.

**Acceptance**

- Floodplain selection, banks, reaches, water and preview match Torus
  behaviour on a sphere.

### Step 9: deltas and mangroves (optional family)

This step is optional if “landmark” is interpreted strictly as the landform
families. Deltas are listed as a deferred complex Torus landmark in
`sphere-world.md` and should be included for full coastline parity.

**Files**

- `src/game/world/generation/world_generator.cpp` (`relabelDeltas`).
- `src/game/world/hydrology/generated_hydrology.cpp`,
  `generated_rivers.cpp` and preview river clipping.
- `src/game/world/preview/*`.

**Work**

1. Relabel delta regions after sphere hydrology from actual generated fan
   spans, as Torus does after its reaches exist.
2. Keep delta and floodplain mutually exclusive at a coastal mouth.
3. Add sphere mangrove selection on warm, humid, river-mouth coasts.
4. Make preview river strokes and delta symbols use the same canonical spans.

**Tests**

- A delta crossing a seam draws both sides and keeps one region label.
- No floodplain widens the delta mouth.
- Mangrove placement follows the same coast/river rules.
- Preview agrees with the generated hydrology.

**Acceptance**

- Coastline landmark parity is complete, or the omission is explicitly
  recorded as out of scope.

### Step 10: landmark trees, preview, persistence and final acceptance

**Files**

- `src/game/world/trees/tree_generator.{hpp,cpp}`,
  `src/game/world/preview/preview_symbols.*`, `preview_build.*` and sphere
  landing/preview code.
- `src/game/world/save/*` tests; `src/game/AGENTS.md`, `sphere-world.md`,
  this plan, and modding docs if a schema changes.
- `tests/benchmarks/*` only for measured baselines.

**Work**

1. Verify landmark tree placement on a sphere: habitat, water survey, spacing,
   seam rejection and preview symbols. Decide whether seam-crossing crowns
   remain rejected or are drawn through topology images; the current code
   rejects them, so “full” parity may require that final decision.
2. Verify every landmark symbol class used by Torus is present in the sphere
   preview (volcano, peak/relief, cliff, ravine, wetland, salt/badlands,
   landmark tree, delta). The raster itself is already mostly flag-driven;
   focus on symbol indexing, bounds and landing selection.
3. Add save/load coverage for sphere landmark flags, ravine selectors, landform
   levels, landmark water bodies and reservoir records. Confirm the existing
   region codec needs no new section.
4. Run the full default CTest suite, focused sphere seam suites, gameplay
   suites and a Release build. Record Torus and sphere generation, memory,
   chunk/mesh/light throughput and LOD measurements where the change could
   affect them.
5. Perform the device checks: create Torus and sphere worlds with the same
   seed, inspect previews, cross every seam and both poles, build on landmarks,
   save/reload, and compare terrain, water, materials, lighting and LOD
   continuity. If no GPU/display is available, record the checks as unverified.
6. Update `src/game/AGENTS.md` and the sphere handoff with what shipped, the
   generator version and any accepted visual limitation (for example cube-only
   cliffs until natural-shape ramps reach sphere).

**Tests**

- Full `ctest --parallel 8` and `ctest -L gameplay` in Debug and Release.
- Seam sweep for every family: all four outer edges, side midpoints, South
  corners, both poles, exact and off-axis routes.
- Deterministic runs with different worker counts and cancellation.
- Save/load of every landmark family and old sphere save compatibility.
- Torus baseline hashes and all existing Torus landmark tests unchanged.

**Acceptance**

- All families in scope pass the seam, LOD, hydrology, preview and persistence
  checks.
- No partially supported family is selectable in a new world.
- The plan’s Progress section records what is done and the remaining manual
  checks.

## 5. Cross-cutting invariants

These apply to every step:

- **Torus byte-for-byte:** no shared change may alter Torus region, chunk or
  save output. Keep the recorded hashes green.
- **Canonical identity, image presentation:** one landmark owner and one water
  body have one canonical record; required seam images are presentation and
  query views, not duplicate saves.
- **No independent axis wrap:** sphere canonicalization always uses the joint
  `(blockX + blockZ)` parity. Never introduce a per-axis modulo in landmark
  selection, footprint coverage or reservoir lookup.
- **Finite global searches:** feature selection, cluster overlap and BFS use
  canonical region IDs and finite image candidates. Local halo code may
  enumerate a bounded number of images.
- **Determinism:** selection depends on canonical coordinates, seed and
  generator version, never worker order or which image requested the chunk.
- **Order and conflict:** feature order and conflict removal stay identical to
  Torus. Volcano wins over other surface families; wetlands yield to rivers;
  floodplains exclude deltas; dry clusters exclude wetlands.
- **Version gates:** old sphere saves keep their maps. New families are
  introduced behind the new sphere landmark version; per-family internal gates
  are acceptable while the work is split across sessions.
- **No new save section unless required:** the region codec already stores
  features, ravine selector and landform level. Water bodies continue through
  the generated hydrology/reservoir path.

## 6. Build and validation commands

Use bounded build parallelism:

```bash
cmake --build build --target app world_logic_tests --parallel 8
ctest --test-dir build --output-on-failure -R 'sphere|landform|wrap|preview'
ctest --test-dir build --output-on-failure -L gameplay
```

For a focused step, run the new `sphere_landmark` cases plus the nearest
existing suites first, then the full suite before merging. Device checks are
separate from default CTest and must be reported as unverified when no
GPU/display is available.

## 7. Progress

Status legend: **Not started**, **In progress**, **Done**, **Blocked**.

**Current step: Step 8 — Floodplains (not started).**

| Step | Status | Last updated | Notes |
| --- | --- | --- | --- |
| 0. Seam-safe landmark kernel | Done | 2026-12-12 | Helpers and focused tests landed; no landmark family enabled yet. |
| 1. Sphere feature pass, shaping spine and hydrology hooks | Done | 2026-12-12 | Shared relief selection, sphere shaping spine and hydrology hook landed; only plateau/crater are enabled. |
| 2. Plateaus and craters | Done | 2026-12-12 | Shared small-world crater fallback, seam-consistent region/dry queries, LOD/preview/save coverage. |
| 3. Volcanoes | Done | 2026-12-12 | Seam-safe province selection, cone shaping, dry summit and preview/LOD coverage. |
| 4. Cliffs | Done | 2026-12-12 | Canonical 3x3 cell selection, seam-aware ridge/roof, dry-cell and post-hydrology water veto, LOD/preview coverage. |
| 5. Ravines | Done | 2026-12-12 | Canonical clipped cells, shared eligibility/selection, seam-image shaping, LOD/preview/save coverage. |
| 6. Badlands and salt flats | Done | 2026-12-12 | Canonical clipped cells, seam-aware cluster geometry, shared salt-pan level and dry-pan hydrology landed. |
| 7. Wetlands: oasis, swamp and marsh | Done | 2026-12-13 | Aquifer selection, seam-safe pools and banks, reservoir accounting and preview landed. |
| 8. Floodplains | Not started | — | — |
| 9. Deltas and mangroves (optional) | Not started | — | — |
| 10. Trees, preview, persistence and acceptance | Not started | — | — |

### Step 0 progress — Seam-safe landmark kernel

Status: **Done (2026-12-12)**

Done:

- Added `src/game/world/generation/landmark_topology.{hpp,cpp}`. The helpers
  cover nearest owner images and chart deltas, local owner-image coverage,
  signed and canonical region enumeration for tile/region bounds, topology-aware
  face and eight-neighbour steps, canonical cell ownership, and small-scale
  field/unit sampling.
- `fieldAt` delegates Torus to the existing periodic `SoilGenerator` path and
  Sphere to `SurfaceField::value`, so landmark noise shares the terrain field
  authority. `unitAt` hashes the canonical tile on Sphere and keeps the raw
  coordinate hash on Torus.
- `VolcanoField`, `LandmarkField` and `RavineField` now retain the
  `SurfaceTopology` of their captured halo (and `World::topology()` for the
  global water build). No existing query behaviour or Torus output changed.
- Regional cell ownership is anchored at canonical multiples of the requested
  size. The final cell on each axis is clipped at the atlas edge; this keeps
  every canonical region in exactly one cell. A cell can still own a footprint
  that crosses a seam, because footprint bounds and cell bounds are separate.
- Registered the new source in the `game` and headless `world_logic_cpu`
  targets and added `tests/unit/game/world/landmark_topology_tests.cpp`.
- Recorded the pre-landmark sphere fingerprint as
  `17923104849896595937` for `generateSphere(20261212, 8)`. The fingerprint
  covers region coordinates, height, temperature, humidity, land height, water
  distance, feature flags, land/biome/vegetation class, ravine, landform level,
  river count and river endpoints/frames. It stayed unchanged in Step 1
  because that seed and atlas size select no relief site; the relief-bearing
  fixture is recorded in the Step 1 progress. Old saves keep their stored
  region arrays independently.
- The existing Torus baseline remains the recorded pre-change fixture
  (`game.world.torus_baseline_region_and_chunk_hashes`); no new Torus output
  was recorded because Step 0 does not change generation.

Validation:

- `ctest --test-dir build --output-on-failure -R 'sphere_landmark'` passed
  7/7.
- `ctest --test-dir build --output-on-failure -R
  'sphere|landform|torus_baseline'` passed 146/146.
- `ctest --test-dir build --output-on-failure -R
  'game.world.(wrap_|preview_)'` passed 120/120.
- `cmake --build build --target world_logic_tests --parallel 8` and
  `cmake --build build --target app --parallel 8` succeed.

Limitations / follow-ups:

- No landmark family is selected or shaped on a sphere yet. The fields only
  store the topology; Step 1 wires the helpers into production queries.
- `canonicalCellAt` clips the final cell at the canonical positive atlas edge
  rather than inventing a wrapping cell that would double-own a region. If a
  family's cell geometry cannot tolerate a clipped edge cell, that family needs
  its own explicit seam representation in its step.
- The sphere baseline fingerprint is a development fixture. Rebase it when
  Step 1 changes new-world output and note the old value in that step's record.
- No device or visual checks were performed; Step 0 has no visible output.

### Step 1 progress — Sphere feature pass, shaping spine and hydrology hooks

Status: **Done (2026-12-12)**

Done:

- Added `WorldMeta::SphereLandmarksVersion = 60` and moved the generator
  version to it. A sphere save below 60 keeps its stored region array and
  rebuilds the same uncarved/carved map as before; the landmark family gate in
  `LandmarkField::build`/`buildWater` and the hydrology `buildWater` hook both
  check the version.
- Extracted the shared Torus/sphere relief selection into
  `landforms::reliefSiteAt`, `landforms::riverInLandmarkSquare` and
  `landforms::reliefOverlapsSelected`. The Torus `generateFeatures` loop now
  calls those helpers at the same point and in the same order, so the Torus
  region/chunk baseline hash is unchanged. The sphere pass
  (`WorldGenerator::generateSphereLandmarks`) runs after the baseline biome and
  river passes and before hydrology.
- Enabled `FeatureMask::PLATEAU` and `FeatureMask::CRATER` as the step-1
  vertical slice. They share one relief selection and one `LandmarkField`
  profile path; no other family is selectable on a sphere yet. Ice Grave stays
  Torus-only.
- Made `LandmarkField` seam-aware for the enabled families:
  `ownerDistanceAt` uses the topology's nearest owner image on a sphere,
  `landmarkNoise` uses the shared spherical field, `landmarkUnitAt` hashes the
  canonical tile, `regionOwner` canonicalizes the signed region, and
  `connectedAt`/`mayContainBody` resolve pocket images through the topology.
  The Torus branches keep the original periodic `SoilGenerator` math.
- Converted the sphere height path in `TerrainSampler::normalHeightsAt` from
  `base -> hydrology carve` to
  `base -> volcano -> landmarks -> ravine -> hydrology carve` when landforms
  are enabled. `baseHeight` still skips the spine, and cliff overhangs remain
  off the sphere path until their step.
- Enabled the sphere landmark water owner in `GeneratedHydrology::build` for
  version 60 and kept `resolveReachStages` running for both shapes. The relief
  slice has no pocket, so the field stays empty for this step but the path is
  ready for wetlands/floodplains.
- Made the sphere free `regionCeiling(world, ...)` enumerate the finite signed
  region neighbourhood and test each owner's required images, so a plateau or
  crater crossing a seam still raises the chunk/LOD bound.
- Added focused tests:
  `sphere_landmark_relief_baseline`,
  `sphere_landmark_relief_selection_matches_shared_rules`,
  `sphere_landmark_relief_surface_is_seam_consistent`,
  `sphere_landmark_crater_surface_is_seam_consistent`,
  `sphere_landmark_relief_ceiling_covers_canonical_neighbours` and
  `sphere_landmark_old_versions_have_no_relief_flags`. The crater depth roll
  uses the continuous sphere field instead of a per-tile hash so the two
  aliases of an edge point do not get different depths; Torus keeps its
  original per-cell depth roll.
- Recorded the first relief-bearing sphere fingerprint as
  `13869064808094034141` for `generateSphere(20261212, 64)`. The older
  `generateSphere(20261212, 8)` fixture stays
  `17923104849896595937` because that seed and atlas size select no relief.

Validation:

- `ctest --test-dir build --output-on-failure -R 'landform|sphere|torus_baseline'`
  passed 149/149.
- `ctest --test-dir build --output-on-failure -R 'landform|sphere|wrap_|preview_'`
  passed 264/264.
- Full default `ctest --test-dir build -j 8` passed 1027/1027.
- `cmake --build build --target world_logic_tests --parallel 8` and
  `cmake --build build --target app --parallel 8` succeed.
- The recorded Torus region/chunk hash fixture passed unchanged.

Limitations / follow-ups:

- Only plateau and crater are enabled. Permafrost, oasis, wetlands, cliffs,
  ravines, volcanoes, badlands, salt flats, floodplains and deltas keep their
  Torus-only selection; a sphere gate in `LandmarkField` prevents baseline
  `PERMAFROST` or hydrology-added `OASIS` flags from shaping a phantom site.
- The small-world crater fallback and the full plateau/crater parity suite
  (preview symbol, detailed/LOD cross-check, save/load sweep) remain Step 2.
  The current overlap rule already rejects relief sites whose footprints meet
  across a seam.
- Sphere cliff overhangs and natural-shape ramps remain cube-only; the
  hydrology ceiling/lake path and the water-pocket families arrive with their
  own steps.
- No device or visual checks were performed. Terrain, bounds and selection are
  covered headlessly; a GPU/display check of the preview and saved sphere is
  unverified.

### Step 2 progress — Plateaus and craters

Status: **Done (2026-12-12)**

Done:

- Moved the small-world fallback into one shared
  `landforms::selectMissingCrater` path used by the Torus feature pass and the
  sphere landmark pass. It scans canonical region IDs, chooses the lowest
  untouched crater roll, and evaluates rivers and selected relief overlaps
  through the same seam-aware helpers. `landforms::reliefCraterRoll` exposes
  the crater roll so the two shapes cannot drift.
- Ran the fallback after the sphere relief selection and before hydrology. A
  small atlas that misses every natural rare crater roll now carries exactly
  one fallback crater; a world with an existing crater is unchanged.
- Made `LandmarkField::regionCeiling` canonicalize a signed region image
  through `SurfaceTopology` before the owner lookup, so a halo or hydrology
  caller gets the same relief bound from either image.
- Made the free `landforms::dryAt` seam-aware on a sphere: it canonicalizes the
  tile and region and compares volcano owners with
  `landforms::seam::ownerDistance`. No sphere volcano is selectable in this
  step, so terrain output is unchanged, but the water-exclusion probe is ready
  for step 3 and no longer uses independent X/Z wrapping.
- Confirmed the enabled plateau/crater paths already sample a seam-crossing
  owner through `ownerDistanceAt`, `landmarkNoise` and the shared spherical
  field; `at`, `shape`, `ceilingAt` and `surface` agree from both images at an
  outer edge and the South corner.
- Added focused coverage:
  `sphere_landmark_small_world_crater_fallback`,
  `sphere_landmark_relief_seam_queries_agree`,
  `sphere_landmark_relief_overlap_rejects_seam_pair`,
  `sphere_landmark_relief_avoids_rivers_and_marine_regions`,
  `sphere_landmark_relief_lod_matches_detailed_columns`,
  `sphere_landmark_relief_preview_keeps_canonical_flags` and
  `sphere_landmark_relief_map_round_trip`.
- Rebased the small-atlas sphere fingerprint from `17923104849896595937` to
  `6148617124888216928` for `generateSphere(20261212, 8)`. The relief-bearing
  `generateSphere(20261212, 64)` fixture stays `13869064808094034141`
  because that atlas already selects a natural crater and the fallback does
  not run.

Validation:

- `ctest --test-dir build --output-on-failure -R 'sphere_landmark'` passed
  20/20.
- `ctest --test-dir build --output-on-failure -R
  'landform|sphere|torus_baseline|wrap_|preview_'` passed 275/275.
- The existing Torus region/chunk hash fixture passed unchanged, confirming
  the shared fallback refactor is byte-for-byte for the recorded baseline.
- `cmake --build build --target world_logic_tests --parallel 8` succeeds.
- The LOD test compares a generated relief owner's detailed chunk column with
  `SurfaceSampler::height`; the map round-trip test compares the shaped
  surface after reinstalling the `world.json` shape/version authority.
- The preview test checks that the finished preview stage carries the same
  canonical relief flag and region height as the generated map.

Limitations / follow-ups:

- The preview raster has no dedicated plateau/crater symbol in either shape;
  it is flag- and height-driven. Step 10 owns the final symbol audit and any
  landing-site styling.
- No device or visual checks were performed. A GPU/display inspection of a
  sphere preview and a saved relief world remains unverified.
- Sphere cliff overhangs and natural-shape ramps remain cube-only; they are
  independent of plateau/crater parity.
- The fallback runs with the same conflict mask as Torus, but the other dry
  families (badlands, salt flats, wetlands) are still sphere-gated until their
  own steps.

### Step 3 progress — Volcanoes

Status: **Done (2026-12-12)**

Done:

- Added `landforms::volcanoSiteSelected`: a stable hash of the canonical
  region with the shared province chance (`88%` inside an active province,
  `0.05%` background). The sphere feature pass selects the broad relief sites
  first and volcanoes second, matching the Torus order, then applies the same
  conflict mask (`CRATER`, `DESERT_DUNES`, `SALT_FLATS`, `BADLANDS`, `PLATEAU`,
  `RAVINE`, `CLIFF`). `selectMissingCrater` already treats `VOLCANO` as a
  conflict, so the fallback never takes a summit.
- Owner identity stays canonical: the key, province cell and size class come
  from the canonical region coordinate, so both atlas images of a
  seam-crossing footprint describe one cone.
- `VolcanoField` now resolves every distance through the seam kernel. `at`,
  `shape`, `ceilingAt`, `dryAt`, `summitIntersects` and the nearest-owner
  choice use `seam::nearestOwnerImage` on a sphere and keep the original
  independent X/Z `WorldWrap` math on a Torus. The vent-centre test uses the
  signed chart delta, so a rotated image still selects exactly one vent
  column.
- Sphere volcano shaping is gated to `SphereLandmarksVersion`: an old sphere
  save keeps its stored map even if a fixture or hand-edited region happens to
  carry the flag. Torus keeps its existing `VolcanoVersion` gate.
- Made the global sphere `regionCeiling(world, ...)` include a volcano's
  `peakY` through every required image of its centre, so chunks and LOD cannot
  clip a cone that crosses an atlas edge.
- The existing terrain spine and hydrology already called `VolcanoField` on a
  sphere once owners existed. The dry-summit probe now reaches the same field,
  and the generated reservoir query is covered by a focused test that checks
  the vent column has no water. Lava remains an independent liquid outside the
  water ledger.
- Added focused tests:
  `sphere_landmark_volcano_surface_is_seam_consistent`,
  `sphere_landmark_volcano_selection_is_canonical`,
  `sphere_landmark_volcano_vent_lava_and_dry_summit`,
  `sphere_landmark_volcano_preview_matches_generated_centre`,
  `sphere_landmark_volcano_lod_matches_detailed_columns` and
  `sphere_landmark_old_versions_have_no_volcano`.
- Rebased the `generateSphere(20261212, 64)` fingerprint from
  `13869064808094034141` to `16800346884085733480`. The small
  `generateSphere(20261212, 8)` fixture stays `6148617124888216928` because
  that atlas selects no eligible cone.

Validation:

- `ctest --test-dir build --output-on-failure -R 'sphere_landmark'` passed
  25/25.
- `ctest --test-dir build --output-on-failure -R
  'landform|sphere|torus_baseline|wrap_|preview_'` passed 281/281. The
  recorded Torus region/chunk hash fixture passed unchanged.
- Full default `ctest --test-dir build -j 8` passed 1040/1040.
- `cmake --build build --target world_logic_tests --parallel 8` succeeds.

Limitations / follow-ups:

- No device or visual checks were performed. The preview raster is flag- and
  owner-driven and the new tests compare its canonical owner centre with the
  generated sampler; a GPU/display inspection of a sphere world with volcanoes
  remains unverified.
- Thermal vent registration is unchanged by this step. The existing
  shape-independent `volcano_vent_registers_and_removes_thermal_source` Torus
  test remains green; no sphere-specific tracker code was added.
- A dense province can still hit the pre-existing `VolcanoField::MaxOwners`
  cap exactly as a Torus can. Raising it would alter Torus output and belongs
  to a separate bounded-headroom decision.
- Seam-crossing preview symbols are still drawn once at the canonical owner
  centre. Step 10 owns the final preview symbol/seam audit.

### Step 4 progress — Cliffs

Status: **Done (2026-12-12)**

Done:

- Added `landforms::cliffSiteSelected` as the shared deterministic cell roll.
  Torus and the sphere feature pass now use the same chance/salt and the same
  canonical cell anchor, so a clipped atlas-edge cell cannot roll differently
  from its signed image.
- The sphere landmark pass selects `FeatureMask::CLIFF` after relief, volcano
  and the small-world crater fallback. Cells are canonical 3x3 regions; the
  final partial cell is clipped, never wrapped, and only the cell centre
  carries the flag. A cell is rejected when its centre or any member region is
  water, shore, river, lake, delta, wetland, badlands, salt flat, relief,
  volcano, ravine, ice sheet or glacier.
- Generated water is checked after hydrology. `removeWetSphereCliffs` walks
  canonical cells and drops a selected cliff if a lake, ocean, reach or wet
  landmark touches the cell. Cliffs are roof-only, so this does not require a
  hydrology rebuild. The cell bounds are canonical and the ridge fades before
  them, so the check introduces no per-axis modulo.
- Made `cliffLandmarkAt` seam-aware. A sphere column canonicalizes its region
  to find the owning cell, resolves the nearest signed image of the canonical
  owner centre with `nearestPointImage`, rotates the ridge direction by the
  returned turn and transforms the cell rectangle with the same image. The
  floor, projected roof, underside and gap therefore agree from both sides of
  a seam, including a rotated image.
- Gated landmark cliffs on a sphere to `SphereLandmarksVersion`. Older sphere
  saves keep the legacy per-edge roof behavior; their stored maps are not
  reinterpreted.
- `SurfaceSampler` uses the same sphere version gate for `hasCliffCell`,
  `hasCliffRoof` and `hasCliffGeometry`, so detailed chunks, structure/sky
  queries and LOD agree on whether a cliff exists.
- The preview is flag-driven and carries the canonical cliff bit unchanged;
  there is no dedicated cliff symbol yet.
- Added focused coverage:
  `sphere_landmark_cliff_baseline`,
  `sphere_landmark_cliff_selection_is_canonical`,
  `sphere_landmark_cliff_surface_is_seam_consistent`,
  `sphere_landmark_cliff_lod_matches_detailed_columns`,
  `sphere_landmark_cliff_map_round_trip` and
  `sphere_landmark_old_versions_have_no_cliffs`. The selection case replays
  the canonical cell rule, verifies every member is dry and checks that only
  cell centres carry the flag. The seam case finds a shaped roof near an atlas
  edge and compares floor/top/underside/owner through every required image.
- Recorded the cliff fixture `generateSphere(27, 64)` as
  `4878284874929918188`. The relief-bearing `generateSphere(20261212, 64)`
  fixture stays `16800346884085733480` because that atlas has no cliff cell
  that passes the water/river veto. The 8-region fixture stays
  `6148617124888216928`.

Validation:

- `ctest --test-dir build --output-on-failure -R 'sphere_landmark'` passed
  32/32.
- `ctest --test-dir build --output-on-failure -R
  'sphere|landform|torus_baseline|terrain_cliff|wrap_|preview_'` passed
  292/292. The recorded Torus region/chunk hash fixture passed unchanged.
- `ctest --test-dir build -j 8` passed 1046/1046.
- `cmake --build build --target world_logic_tests app --parallel 8`
  succeeds.

Limitations / follow-ups:

- No device or visual checks were performed. The seam, LOD and shape paths are
  covered headlessly; a GPU/display inspection of a sphere world with a cliff
  remains unverified.
- The preview raster has no dedicated cliff symbol or seam-drawn stroke. Step
  10 owns the final symbol/seam audit.
- The sphere feature pass is stricter than Torus at selection time: it rejects
  a cell if any member is wet, where Torus relies on the post-hydrology removal
  pass alone. The result is the same visible rule (no ridge cuts water), but a
  cell that Torus would briefly select and later remove is never selected here.
- A clipped edge cell still fades to zero exactly at the canonical atlas edge;
  its rotated signed image carries the physical continuation. This matches the
  existing cell-edge fade and leaves the seam line itself unchanged.

### Step 5 progress — Ravines

Status: **Done (2026-12-12)**

Done:

- Added the shared ravine eligibility and selection authority in
  `landforms.{hpp,cpp}`: `ravineRegionEligible`, `ravineStripEligible` and
  `selectRavines`. The Torus feature pass now calls the same helpers at its
  original point in the order, so the recorded Torus baseline is unchanged.
- Defined canonical sphere ravine cells in `ravineStripAtCanonicalCell` and
  `sphereRavineStripForRegion`. Cells are anchored at canonical multiples of
  `RavineCellRegions`; the final cell on each axis is clipped, so every
  canonical region belongs to exactly one cell and no wrapping cell can
  double-own an edge region. A one-region-wide clipped cell still supports the
  perpendicular axis; the per-selector builder rejects layouts that do not
  fit. The selector is stored on every member region, and both aliases of a
  clipped edge cell reconstruct the same owner key and seed.
- The sphere feature pass calls `selectRavines` after the shared relief,
  volcano, conflict and small-world crater passes and before cliffs, matching
  the Torus order. Ravines are vetoed on water, rivers, lakes, wetlands,
  floodplains, volcanoes, relief, badlands, salt flats, permafrost and dunes.
- `RavineField::build` gates sphere ravines on `SphereLandmarksVersion`, reads
  the signed halo slots directly, and reconstructs the strip from each
  member's canonical coordinate. `hit`, `inside`, `intersects` and `shape`
  resolve the strip's nearest signed image and flip its direction for a
  `Rotate180` image; when the nearest start points away from a short strip the
  sampler enumerates the bounded required images that can reach it. Warp and
  roughness noise use `seam::fieldAt`, so the dent and its curve are C0 across
  every atlas seam. The Torus branch keeps the original independent X/Z wrap
  and periodic `SoilGenerator` noise.
- The strip is shaped in the sphere spine before hydrology, so generated
  reaches, lakes and outlets see the final dent. LOD and detailed chunks use
  the same `TerrainSampler` path; the preview carries the canonical flag.
- Added focused coverage:
  `sphere_landmark_ravine_baseline`,
  `sphere_landmark_ravine_selection_is_canonical`,
  `sphere_landmark_ravine_surface_is_seam_consistent`,
  `sphere_landmark_ravine_lod_matches_detailed_columns`,
  `sphere_landmark_ravine_map_round_trip`,
  `sphere_landmark_ravine_clipped_edge_cell` and
  `sphere_landmark_old_versions_have_no_ravines`.
- Recorded the ravine fixture `generateSphere(90, 64)` as
  `14644340753605240538`. Rebasing the slice changed the relief fixture
  `generateSphere(20261212, 64)` to `2330839022307863298` (was
  `16800346884085733480`) and the cliff fixture `generateSphere(27, 64)` to
  `7033634635781964195` (was `4878284874929918188`). The 8-region fixture stays
  `6148617124888216928`.

Validation:

- `ctest --test-dir build --output-on-failure -R 'sphere_landmark_ravine'`
  passed 6/6.
- `ctest --test-dir build --output-on-failure -R
  'sphere|landform|torus_baseline|wrap_|preview_|hydrology'` passed 366/366.
- Full default `ctest --test-dir build -j 8` passed 1053/1053.
- `cmake --build build --target world_logic_tests --parallel 8` and
  `cmake --build build --target app --parallel 8` succeed.
- The recorded Torus region/chunk hash fixture passed unchanged, confirming
  the shared selection refactor is byte-for-byte for the recorded baseline.

Limitations / follow-ups:

- No device or visual checks were performed. The seam, LOD, clipped-cell and
  map round-trip paths are covered headlessly; a GPU/display inspection of a
  sphere world with ravines remains unverified.
- The preview raster has no dedicated ravine stroke; it carries the canonical
  region flag like the other flag-driven sphere landmarks. Step 10 owns the
  final symbol and seam-drawing audit.
- A clipped edge cell keeps its strip inside the canonical atlas; its mirrored
  required image carries the physical continuation across the seam. This
  matches the unique-ownership rule used by cliffs and avoids a per-axis wrap.

### Step 6 progress — Badlands and salt flats

Status: **Done (2026-12-12)**

Done:

- Added `landforms::clusterAtSphere`. A sphere owns badlands and salt flats
  through the canonical clipped cell (`seam::canonicalCellAt`), so the final
  partial cell at an atlas edge keeps its own anchor and both atlas images of
  a region reconstruct the same owner. `LandformCluster` now carries the cell
  extents, the captured `SurfaceTopology`, `containsCellRegion`, `fitsSphere`
  and `cellEdgeDistance`. `fitsSphere` rejects a footprint wider than half the
  atlas. The Torus `clusterAt`/`fitsWorld` path is unchanged.
- Cluster distance, the noisy superellipse margin and the badlands cell-edge
  fade now resolve the nearest required owner image through the seam kernel
  and use `seam::fieldAt` for sphere noise. The edge fade measures the shorter
  arc inside the clipped cell, which is invariant under a `Rotate180` image.
  Torus keeps the original periodic `SoilGenerator` field and independent X/Z
  deltas.
- The sphere feature pass now selects salt flats and then badlands before the
  relief pass, matching the Torus order. It reuses `siteEligible`, dry-land,
  climate, river and ice vetoes, and suppresses relief inside a clustered dry
  province. Salt also rejects a cell whose covered regions are water, shore or
  river and compares the badlands footprint through the seam kernel. Each
  selected cluster stamps only the regions its footprint reaches.
- Sphere region humidity is the baseline climate field blended with a strong
  proximity-to-water term, so raw `humidity < .50` would reject every warm
  equatorial cell. `sphereClimateHumidity` inverts that known blend before
  applying the same Torus dry-climate threshold. This is sphere-only and only
  affects new worlds; it does not change Torus selection.
- `resolveSphereSaltPanLevels` samples the lowest actual uncarved base height
  over the province cell (not the region macro height), subtracts four metres,
  and writes the shared level into `landform_level_m` on every member region.
  The level is persisted by the existing region codec and is available to a
  halo or a distant LOD patch without reaching the reference region.
  `LandmarkField::build` reads the owning member's level on a sphere and skips
  the reference-region refinement that would otherwise replace it.
- `LandmarkField::shoreFadeAt` now resolves a sphere sample to the signed region
  image nearest the captured halo centre, so a far preimage of an edge point
  reads the same water-distance cell. The badlands lift/erosion and the salt
  dent are applied in the existing pre-hydrology `normalHeightsAt` spine.
- `saltFlatAt` has a sphere branch over canonical tiles and seam-aware neighbours
  so ordinary flora and trees are excluded from an exposed crust. Generated
  hydrology marks a sphere salt province as a dry boundary and refuses standing
  water there; the Torus salt/depression replay is unchanged.
- Added focused coverage:
  `sphere_landmark_badlands_selection_is_canonical`,
  `sphere_landmark_badlands_surface_is_seam_consistent`,
  `sphere_landmark_salt_selection_and_shared_level`,
  `sphere_landmark_salt_pan_surface_is_seam_consistent`,
  `sphere_landmark_cluster_lod_matches_detailed_columns`,
  `sphere_landmark_cluster_map_round_trip`,
  `sphere_landmark_old_versions_have_no_clusters` and
  `sphere_landmark_salt_excludes_ordinary_plants`. The seam cases sample every
  topology image of a canonical point and require the same shaped height.
- Fixtures: the 8-region sphere baseline stays `6148617124888216928`. Step 6
  rebased `generateSphere(20261212, 64)` to `13676433218884929253` (was
  `2330839022307863298`), `generateSphere(27, 64)` to
  `7402039065012631267` (was `7033634635781964195`) and
  `generateSphere(90, 64)` to `3176980642274586466` (was
  `14644340753605240538`), because clustered dry provinces now run before
  relief. New development fixtures select salt on `generateSphere(2, 128)` and
  badlands on `generateSphere(36, 64)`.

Validation:

- `ctest --test-dir build --output-on-failure -R 'sphere_landmark'` passed
  47/47 (including the eight new cases).
- `ctest --test-dir build --output-on-failure -R
  'landform|sphere|torus_baseline|wrap_|preview_|hydrology'` passed 375/375.
  The recorded Torus region/chunk hash fixture passed unchanged.
- Full default `ctest --test-dir build -j 8` passed 1061/1061.
- `cmake --build build --target world_logic_tests --parallel 8` and
  `cmake --build build --target app --parallel 8` succeed.

Limitations / follow-ups:

- No device or visual checks were performed. Selection, seam images, LOD,
  hydrology, map round-trip and preview flags are covered headlessly; a
  GPU/display inspection of a sphere world with badlands or a salt pan remains
  unverified.
- The preview raster is still flag-driven. There is no dedicated badlands or
  salt-pan symbol or seam-drawn stroke; step 10 owns the final symbol audit.
- The sphere humidity blend means the same dry-climate threshold needs a
  sphere-specific inversion. If the sphere humidity generator is recalibrated,
  `sphereClimateHumidity` must be updated with it.
- A 64-region test atlas is too coarse for a warm continental dry lowland, so
  natural salt selection is exercised on a 128-region atlas. The geometry and
  old-version cases use a synthetic edge-cell pan to stay fast and focused.
- Cluster overlap between selected salt and badlands candidates is compared
  through the seam kernel, but the dedicated generated-overlap fixture from the
  plan was not added; the canonical cell layout keeps members of one family
  disjoint, and the dry-cluster selection test covers member ownership.

### Step 7 progress — Wetlands: oasis, swamp and marsh

Status: **Done (2026-12-13)**

Done:

- Sphere generator 65 uses the shared 20-metre aquifer survey and the existing
  two-percent oasis roll. Marsh and swamp provinces use canonical clipped cells
  and resolve the same centre and fade through either atlas image. Test-only
  generation without asset definitions skips the aquifer pass.
- Swamp and marsh use a spherical one-tile mosaic. Each scrape uses the lowest
  uncarved ground in its bank neighbourhood and keeps downhill cells open.
  Oases use their local spill rim and the existing moist-bank habitat.
- Generated hydrology owns one canonical body per qualifying wetland region.
  Its storage curve counts the wet columns and their resting surface fill.
  Reaches have clearance across the bank in both terrain shaping and water
  projection. Breach surveys follow the joint seam rule. Edits and ice
  use the existing reservoir ledger and save format.
- Detailed columns, distant sampling and fine atlas preview use the generated
  waterline. Distant patches subdivide in wetland regions, so a dry sample
  cannot hide an isolated pool. Trees and flora use the same oasis bank and
  salt-crust tests as the detailed terrain.
- Sphere saves through generator 64 retain their existing terrain and water.
  Torus generation stays at version 64 with its existing standalone shallow
  puddles and dry landmark cleanup.

Validation:

- Built `app` and `world_logic_tests` with `--parallel 8`.
- All 12 focused tests passed, including generated selection with the shipped
  rock definitions, signed-image water and bank sampling, reach clearance,
  breach surveys, ice and reservoir round-trips, and the Torus hashes.
- Full CTest passed 1072/1072.

Limitations / follow-ups:

- For a visual check, generate a 128-region sphere with seed 2 and inspect
  oasis banks and mixed marsh/swamp terrain at local zoom. GPU visual
  validation remains pending.

### Step 8 progress — Floodplains

Status: **Not started**

Done:

- Nothing recorded yet.

Validation:

- Nothing recorded yet.

Limitations / follow-ups:

- Nothing recorded yet.

### Step 9 progress — Deltas and mangroves (optional)

Status: **Not started**

Done:

- Nothing recorded yet.

Validation:

- Nothing recorded yet.

Limitations / follow-ups:

- Nothing recorded yet.

### Step 10 progress — Trees, preview, persistence and acceptance

Status: **Not started**

Done:

- Nothing recorded yet.

Validation:

- Nothing recorded yet.

Limitations / follow-ups:

- Nothing recorded yet.

## 8. Open decisions

1. **Seam-crossing scope:** support seam-crossing landmarks (this plan’s
   default) or start with a seam-clipped milestone that rejects candidates near
   an atlas edge. Seam clipping is cheaper but is not proper parity.
2. **Delta/mangrove scope:** include step 9 or record it as a separate
   coastline feature.
3. **Landmark trees at seams:** keep the current `blocksAtlasSeam` rejection or
   add topology-image crowns for full parity.
4. **Sphere natural shapes:** generator 62 applies the shared ramp and corner
   rules to sphere terrain, including atlas seams. The usual cliff and river
   eligibility exclusions apply on both world shapes.
5. **Performance budget:** decide the acceptable generation-time increase for
   landmark selection and shaping on large sphere atlases before optimizing.
