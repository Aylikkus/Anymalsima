# Gate F landforms

Started clean at cdbee13a9aa9542753672c08cba2de8b402223e2 after Gate E.
Assets tree 9ff714415b7a5819ab92a710e4de9dd09167e23d. Generator 92 on
both shapes, projection 0 on Torus and 1 on Sphere. Ninja Release, Clang
22.1.8, CMake 4.4.0, C++20 with -O3 -DNDEBUG, DEV_BUILD and BUILD_TESTING
enabled. Gates A through E added the frozen exporter, catalog, saved feature
sets, regional passes and material bindings. Keep those fixtures fixed.

## Implementation

The six asset changes use the same operation compiler and version 3 of
the saved feature operation suite. Older suites are rejected at snapshot
load. The generator, projections, set encoding and sparse instance layout
are unchanged. See the [authoring guide](../modding/features.md#landform-operations)
for units and profile fields.

| Slice | Commit | Focused check | Checks passed | Release seconds |
| --- | --- | --- | ---: | ---: |
| Plateau and Crater | cb76828 | Custom impact radius and fallback | 14 | 16.96 |
| Salt Flats and Badlands | ef9e9a0 | Shared lift on all members of a clipped sphere cell | 15 | 16.98 |
| Volcano | 6482a8a | Summit anchor, dry extent, molten top and disabled thermal block on both shapes | 16 | 17.06 |
| Ravine | fd6be2e | Two through five members, selector recovery and clipped layouts | 17 | 16.85 |
| Cliff | 0398b1a | Solid ridge with zero underside clearance | 18 | 16.83 |
| Glacier | fa0971e | Strict cold limit and neighboring ice through the outer edge | 19 | 17.17 |
| Snapshot | 859588d | Replacement strip ID, salt, selectors and duplicate ownership | 20 | 18.28 |
| Relief priority | 8d4602a | Higher priority wins simultaneous and adjacent rolls on both shapes | 20 | 17.41 |

Each row through the snapshot change adds a focused case. The priority
change extends the existing relief check. Each run also includes
the four sphere landmark fingerprints and the nine Gate A digest cases
T1, S1, T8, S8, T64, S64, T64_flora, S64_fold and T513_4. These cases
cover 18,566 regions, 172 chunks, 44,032 columns and 704,512 tiles. Times
are wall seconds with four CTest processes and include test setup.

Commit 3db2172 passes the world context to the shared geometry queries,
preview requests and saved instance readers. The compiled profile is
immutable. A compatibility slot has one owner per catalog. Another ID
can supply the operation, with the slot translated into that ID for
membership and instance storage. The same operation cannot have two
simultaneous owners. Native flags still serve consumers awaiting Gates G
and H. The headless path without a catalog retains the original constants.

## Bounds and ordering

- Relief uses the selected profile's salt, original float hill thresholds
  and double radius interpolation. A 1.5-region limit plus the six-tile
  jitter fits the two-region halo and three-region overlap scan. Height
  limits stay within the existing eight-metre allowance. Fallback compares
  against final owners. The preceding overlap pass reads original rolls.
- Pans and domes recover a shared cell from each member. A partial sphere
  cell clips its axes. Warp never exceeds the original footprint allowance.
  The pan datum survives reload on every member. Dome ceiling uses the
  rolled lift plus the existing twelve-metre allowance. Salt depression
  thresholds retain the original double product.
- Cone radius plus centre jitter is at most 192 tiles. The peak clips
  below the world ceiling. The same rise function supplies the nearest
  summit sample and the maximum across overlapping cones. Molten pools
  belong to the summit, separate from the shallow impact bowl.
- A strip bends at most 26 tiles with a rim half-width up to 12. Its
  selector fixes direction and ownership within one row of the six-region
  cell. Carving can only lower the surface.
- Ridges clip to their 3×3 cell and retain the wet-cell veto on both
  schedules. The width function is shared with LOD. The maximum rise
  stays within the existing 256-metre culling allowance.
- Ice extends at most 192 tiles and adds up to 30 metres to dry ground
  or sea level. Depth is measured back to the original bed, retaining
  the rock substrate and the crest classification used for snow.

## Verification

Run the slice checks from the repository root with a Release build.

```sh
cmake --build build --parallel 8 --target feature_export world_logic_tests
ctest --test-dir build --output-on-failure --no-tests=error -j 4 \
  -R 'game\.world\.(feature_baseline_|feature_landform_|sphere_landmark_.*baseline$)'
```

The independent Release exporter here is under `build/gate-a-newref/ref`.
Its instrumented sources match 3f2faa2. Its CMake test list predates the
additional digest cases, which run through the current comparison script.
For a fresh build use the [Gate A instructions](../../tests/AGENTS.md#gate-a-frozen-exporter)
and substitute that reference path below. Run the comparison and CTest
separately after the full build. Concurrent builds and exports can exceed
the five-second worker wait in the reload probe.

```sh
cmake --build build --parallel 8
python3 tests/integration/feature_compare.py \
  --reference build/gate-a-newref/ref/tests/feature_export \
  --candidate build/tests/feature_export --output build/gate-f-full --controls
ctest --test-dir build --no-tests=error --output-on-failure -LE device -j 4
```

The manifest adds only the five new feature files. The block order and
other sections match cdbee13. The copied manifest and feature files match
the source tree. The rebuilt app ran under a ten-second timeout without
diagnostics. Interactive world creation and visual inspection were not
performed. Gate H owns icon and label customization. Gate I owns dedicated
performance and allocation measurements.

### Final comparison

All twelve cases matched both independent reference exports. All ten
negative controls were detected on every case. The comparison covered
53,382 regions, 205 full chunks, 52,480 columns and 839,680 tiles plus
the owner, veto, query, controlled and save/reload streams. All regions
are compared in each case. Large worlds use the frozen chunk coordinates,
so this cannot establish parity at every tile for every seed.

| Case | Stages | Regions | Chunks | Columns | Tiles | Candidate seconds |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| T8 | 16 | 64 | 5 | 1280 | 20480 | 0.975 |
| S8 | 17 | 64 | 5 | 1280 | 20480 | 1.176 |
| T64 | 18 | 4096 | 67 | 17152 | 274432 | 9.286 |
| S64 | 17 | 4096 | 67 | 17152 | 274432 | 11.390 |
| T96_42 | 18 | 9216 | 12 | 3072 | 49152 | 11.787 |
| T96_39 | 16 | 9216 | 6 | 1536 | 24576 | 8.831 |
| S128_2 | 17 | 16384 | 15 | 3840 | 61440 | 17.101 |
| T64_flora | 18 | 4096 | 8 | 2048 | 32768 | 5.875 |
| S64_fold | 17 | 4096 | 8 | 2048 | 32768 | 8.134 |
| T513_4 | 18 | 2052 | 4 | 1024 | 16384 | 2.368 |
| T1 | 16 | 1 | 4 | 1024 | 16384 | 0.114 |
| S1 | 17 | 1 | 4 | 1024 | 16384 | 0.114 |

Candidate exports took 77.151 seconds in total.
The full Release build succeeded. All 1,204 non-device CTest cases passed
in 102.42 seconds, including the worker, cancellation, cache and artwork
variants. An earlier concurrent run used the old climate executable and
timed out waiting for an S64 reload worker. The sequential rerun used the
rebuilt executables and the original timeouts and expected digests.

## Generator 93 global exclusion

Generator 93 adds one generation-wide invariant: distinct terrain landforms
never overlap or intersect. `world/generation/landform_conflicts.*` collects
every selected badlands, salt flat, plateau, crater, volcano, oasis, swamp,
marsh, ravine, cliff and glacier instance, maps it to a seam-aware
Torus/Sphere footprint (with conservative bounds for noise-warped clusters),
and admits instances in the fixed order badlands, salt flats, plateau, crater,
volcano, region-local compositions, oasis, swamp, marsh, ravine, cliff,
glacier. A later instance that intersects an admitted one or shares a flagged
region with it is removed as a whole; ravine selectors and rejected salt
levels are cleared with the flags. Local-relief compositions are removed from
regions whose local footprint touches an admitted native landform. Large
hydrology and climate covers (lake basins, deltas, polar caps, ice sheets and
sea ice) remain governed by their existing water/climate exclusions and are
not terrain-footprint claims. Both generation paths run the pass before salt
pan levels and hydrology.
