# Gate A reference log

The clean starting revision was `fb08e705eb77a304bd26b83462f31be3a093427b`.
Only the plan changed since 9ca028d. The Git tree for assets was
`35820023af7b6c27c8a86185801a5e524d697546`. Local Release build on x86_64
Fedora used Clang 22.1.8, CMake 4.4.0, Ninja, C++20, -O3 -DNDEBUG, DEV_BUILD
and BUILD_TESTING on. Both generators are 92. Torus uses projection 0,
SphereOctahedral uses 1. Keep the original source and assets together.

## Placement inventory for fresh generation

T8 and S8 denote seed 20261212 at 8×8 on Torus and Sphere respectively.
They exercise the pipeline, **not** every positive branch. T64 and S64
denote the same seed at 64×64 for discovery. Rows identify where to look
for coverage, not proof that the feature occurs. Use canonical z then x.
Climate, height, humidity and river strength are float, metre heights,
distance and shared levels are int. Hash rolls use double with the uint32
feature seed XOR the indicated four ASCII bytes unless specified.

| Order | T8, T64 • world_generator.cpp | S8, S64 • sphere_generation.cpp |
|---|---|---|
| 1 | Clear flags during height generation. Classify climate and trace rivers before generateFeatures. Water includes shore. | Clear during atlas construction. Use ocean mask after climate and oriented rivers. |
| 2 | Per region apply climate, dunes, salt, badlands, relief, volcano, clearing, reef, density and aquifer survey in that order. | Climate and forest pass first. Water exits after ice and reef. Then separate salt, badlands, relief, volcano and wetland passes. |
| 3 | Crater fallback, relief volcano veto, rare vegetation, ravines, cliffs, wet veto, glaciers, salt levels. | Same fallback and veto, no rare vegetation rolls. Ravines, clipped cliffs, glaciers, salt levels. |
| 4 | Above 512 on either axis preflight hydrology. Remove wet cliffs and conflicting salt provinces, rebuild until stable, add depression pans. | Refine hydrology then remove wet cliffs. No Torus salt retry loop. |
| 5 | Relabel deltas then classify standing water before final preview. | Same order with aquifer oasis exception. |

### Writers and downstream effects at version 92

Each shared row applies to both fixture pairs above unless qualified.
Read the ordered table first. All flags also feed the map codec, preview
stage and region inspection via region_enum_maps and create_world_state.
The two terrain paths to check are TerrainSampler and SurfaceSampler.

| Feature | Selection, ownership and subsequent reads |
|---|---|
| ICE_GRAVE | Baseline °C < -15 in Torus candidate rows or sphere polar caps. Set vegetation NONE. ice_grave supplies column weight, cooling, deep ice and snow. |
| SEA_ICE | Water below -5°C. Cold surface ice and dry landmark exclusions. |
| ICE_SHEET | Water below -15°C, stacks with SEA_ICE. Ice depth and cliff exclusion. |
| CORAL_REEF | Water above 20°C. Flora still needs suitable ocean columns. Dry depression conversion clears all three water flags above including reef. |
| PERMAFROST | Nonwater below -5°C and humidity < .6f. PERM landmark substrate on Torus only. Sphere retains membership but excludes the owner in sphereLandmarkFamilyEnabled. |
| BEACH | Plains at water distance 1 above -5°C. Inspect soil and rock feature filters. |
| DESERT_DUNES | Plains/hills ≥18°C, humidity < .3f. Torus tileable float noise at seed offsets 13.37f, 7.91f divided by 320 > .35f. Sphere direction field at 11.5 > .35. Sets vegetation NONE, changes soil threshold and oasis eligibility. |
| CLEARING | Forest with field strictly between .6f and .7f. Torus tileable float noise at scale 80, sphere reuses double dune field. vegetation_flags blends across edges. |
| DENSE_FOREST | Forest above .7f humidity without clearing. Same blend. |
| BURNED_AREA | T only, nonempty vegetation, BURN < .005, clears dense. Ash field. |
| DEAD_ZONE | T only, independent DEAD < .005 with same eligibility and removal. Both rare bits may coexist. Assert both absent on S. |
| SALT_FLATS | SALT five-region cells, .05 chance. Torus centre above 10°C and humidity < .50f, veto badlands centre and wet cell. Record shared landform_level_m on members, lower interior heights. Recheck after water, inspect blocks.salt_crust. |
| BADLANDS | BADL .20 provinces, dry nonriver members. Both dry families block ordinary relief and aquifer competition. Recover cluster by cell, check partial sphere cells. |
| PLATEAU | PLAT < .005, hills with .58f < height < .70f. Owner flag, river square veto, compare footprint overlap. |
| CRATER | CRAT < .005 on relief land, wins simultaneous plateau. Missing-site fallback keeps first lowest eligible roll in canonical order. Check bowl and pool. |
| VOLCANO | Eligible owner above .88 in province or .9995 elsewhere. Torus pre-draws one uniform float per region from mt19937(feature_seed), Sphere hashes VLCS. Remove cones overlapping relief. VOLC geometry feeds vents, basalt, lava owner, chunk_lava and preview summit. |
| OASIS | Survey top 20 m, dune saturation > .20f and OASI < .02. Also added by actual dune lakes. Pond and bank queries. |
| SWAMP | Saturation > .28f with humidity > .40f, cluster strength > .60. SWAP wet core. |
| MARSH | Saturation > .18f or swamp fringe, cluster minimum .05 inclusive. MARS shallow water. |
| RAVINE | RAVS .22 per six-region cell. Store uint16 strip selector on each of 2–5 members. Recover rotated image for terrain. |
| CLIFF | CLIF .010 cell chance, centre owns 3×3 ridge. Check wet and landmark vetoes, roof underside, floor soil and bounds. |
| GLACIER | Interior owner below -5°C, no conflicting feature or river in 3×3. GLSE roll below .025 coast, .002 submerged, otherwise .004 + .014 smooth(relief/85). Earlier owner within ±3 wins. Raised ice geometry. |
| DELTA | Clear then mark actual fans in relabelDeltas. Check hydrology and shoal queries. |
| LAKE | Nonsea coverage ≥ 128²/8 except existing sphere oasis. Preview water uses ≥ 128²/2 or sea. Dry low nonocean with zero coverage becomes depression with vegetation NONE. |

## Supported save contract

The Gate C candidate loads only format 6, generator 92, with explicit shape
and projection. The frozen reference includes older generator paths.
They are outside the comparison. Unsupported save and ledger versions are
rejected before payloads are decoded; current saves on both topologies use
the gameplay and integration round-trip tests.

Lower-level geometry salts, tie and bound calculations and indirect
material and preview readers are exercised by the controlled corpus and the
existing focused tests below.

## First differential run • generator 92

- 2db803f recorded the starting inventory. f7debf8 added the v1 exporter.
  270ef8c pins that archive. 6c46882 adds the corpus and comparison driver.
- [Build and replay instructions](../../tests/AGENTS.md#gate-a-frozen-exporter)
  and [exact inputs and membership counts](../../tests/fixtures/feature_cases.json).
  The initial reference was built from the starting archive plus the four
  test files verified byte-for-byte against f7debf8. Both builds used the
  Release configuration above. The CPU was a Ryzen 7 3700X.
- Four original sphere baselines and both new quick checks passed. Reference
  versus repeat and reference versus candidate each had zero differences
  and no missing records. All four injected faults failed in every case.
  All 72 blocks, 25 rocks, 14 soils and 3 covers matched by ID and key.

| Case | Final regions | Distinct flags | Chunks | Air bound true | Column records | Tiles | Reference / repeat / candidate seconds |
|---|---:|---:|---:|---:|---:|---:|---|
| T8 | 64 | 10 | 5 | 1 | 1,280 | 20,480 | .064 / .064 / .064 |
| S8 | 64 | 11 | 5 | 1 | 1,280 | 20,480 | .214 / .214 / .214 |
| T64 | 4,096 | 17 | 67 | 32 | 17,152 | 274,432 | 2.571 / 2.468 / 2.520 |
| S64 | 4,096 | 17 | 67 | 24 | 17,152 | 274,432 | 1.967 / 2.018 / 1.967 |

Times include process startup, data loading, generation and writing.
The verified run took 18.71 s including comparisons and controls, about
31,500 candidate tiles per second end to end. GNU time reported maximum
RSS 157,576 KiB. An earlier discovery run took 19.01 s. No allocation
counts or isolated phase timings yet.

T64 includes all 64 vertical chunks at chunk X/Z 236/28 in glacier region
29/3. S64 does the same at 60/12 in volcano region 7/1. Repeated columns
are counted for each vertical chunk. These are region memberships, not
proof of hitting a particular vent or ice boundary. Across sizes T lacks
oasis, cliff, plateau, volcano, salt flats and badlands. S lacks delta,
oasis, cliff, plateau and salt flats, plus the intentionally absent burned
area and dead zone. The corpus covers one seed and selected chunks only.

## Placement barriers and reconstructed geometry • generator 92

d8bd752 adds trace points after completed passes. 6f806e4 freezes the
ordered stage lists and lake coverage. eadaf2b exposes read-only test access
to reconstructed owners, 82a10d3 exports them and f2589cb checks the new
stream. 0e5ae7f adds T64 and S64 to the quick CTest group. The reference
uses f7debf8 plus the nine archived instrumentation files listed in
`tests/support/build_feature_reference.sh`. All nine were verified against
82a10d3. The original feature-v1 digests and four sphere fingerprints stand.

| Case | Passes | Intermediate region records | Geometry records | Observed transitions |
|---|---:|---:|---:|---|
| T8 | 16 | 1,024 | 176 | Fallback adds a crater. The relief veto removes a volcano at (7,1). |
| S8 | 17 | 1,088 | 160 | Five wetland labels, a fallback crater and three lake labels. |
| T64 | 18 | 73,728 | 9,033 | Hydrology veto removes the cliff at (25,63) and triggers a second survey. One fan has three outlets. |
| S64 | 17 | 69,632 | 8,666 | 58 badlands members, two volcanoes, 27 ravine members, four glaciers and 331 lake labels. |

The two geometry snapshots include 16,640 canonical region ceilings.
The remaining 1,395 records describe the sampler's owners and their
relationships, plus a separately reconstructed water field and actual
delta fans. The 19 T64 ravine members resolve to seven strips and the 27
S64 members to twelve. All three members of the clipped T64 cliff cell
resolve to the same ridge before hydrology. None retain it at publication.
The T8 volcano only appears in placement records because it is gone before
the first geometry snapshot.

All 105 focused terrain and sphere landmark tests and four feature cases
passed in Release. Both reference replay and candidate comparison matched
all three streams, including the original 589,824 tiles. Every case detected
all six injected corruptions. Separate T8 checks rejected empty, missing,
extra, duplicated, truncated and reordered records in each companion file.

The isolated offline run took 24.80 s with 160,820 KiB maximum RSS.
Candidate export times including generation and disk writes were .114,
.214, 3.320 and 2.820 s in table order. A simultaneous run with the
focused CTests took 42.62 s. These are instrumentation costs, not isolated
game timings.

## Pre-veto geometry and positive sites

46d0f1d adds a separate geometry stream before exclusions. It captures
the T8 volcano at (7,1) before the relief check and every hydrology retry.
21948fb pins that instrumentation for the independent build.

Three additional offline worlds cover the gaps in final membership.

| Case | Seed | New sampled sites | Chunks |
| --- | ---: | --- | ---: |
| T96_42 | 42 | volcano, badlands, oasis, cliff | 12 |
| T96_39 | 39 | plateau, salt flats | 6 |
| S128_2 | 2 | plateau, salt flats, cliff, oasis, delta | 15 |

The seven worlds cover all 24 Torus families and all 22 Sphere families.
Burned areas and dead zones must remain absent on Sphere. Each named
site has a three-chunk vertical sample centred on a non-empty chunk.
This checks membership and sampled terrain, without proving that each
effect wins every overlap or that the sample spans its full height.

The Release comparison matched two independent reference runs and the
candidate across 43,136 regions, 177 chunks and 724,992 tiles. All seven
cases detected all six negative controls. The run took 133.38 seconds
with 661,420 KiB peak RSS while other targets were building.

## Current-save cleanup

- `8bc291c` requires world format 5 and generator 92, explicit topology and
  projection, and rejects other metadata before loading or publishing.
- `9d44288` requires the current region layout and rejects retired feature
  bits while retaining the two current river path encodings.
- `3105726` removes obsolete non-chunk section versions and the
  `trees.dat` import. Only current flora, tree, voxel, terrain-edit, light,
  sky, falling and placed-item payloads decode.
- `2cb4a21` accepts chunk encoding v6 and v7 only, removes legacy root flags
  and restores no obsolete tree bark or root shape. Tree growth reconciles
  only current-version stamps.
- `0d7166c` requires `RSVR` v15, `LAVA` v2 and `SNOW` v6, removing old
  water/snow migrations and the v5 ground-snow rebase.
- `bf50112` drops remaining older-generator assumptions from gameplay startup.

All 1,132 CTests passed in Release (92.57 s wall time), including rejection of
old chunk, section, water, lava and snow versions and current save round trips.
The full seven-case offline comparison was rerun after the cleanup and matched
the frozen reference across all 43,136 regions, 177 chunks and 724,992 tiles.
All six negative controls failed as required. The run took 128.69 s with
716,764 KiB peak RSS.

## Full production streams, queries, reloads and variations

- `1d4a168` adds `records.full` from production ChunkManager generation
  (every tile, root displacement, root edit, piece metadata, generated
  flora and a SnowSettlement projection of every column's starting pack) and
  `records.queries` (surface/material/cover/roof/water probes, LOD bands and
  sampled mesh heights, fixed weather, all signed topology images, collision
  ray hits and cells, box-shape landing casts, and reservoir identity rows).
- `e724687` adds `records.reload`: current-format world map, touched region
  files, edited and untouched chunks and snow ledger through a fresh loader.
- `0242f76` adds rectangular dimensions and the T64_flora, S64_fold and
  T513_4 cases: generated plants and roots, signed sphere folds/seams at both
  poles and side midpoints, and the Torus preflight threshold above 512
  regions on a 513×4 world.
- `a14e70a` and `3f2faa2` register quick digests for the new cases plus
  single-worker reversed cold-cache and multi-worker reversed variations.
- `6c9177f` adds controlled threshold probes on both sides of the exact float
  boundary for Ice Grave and every flora climate rule. `2921e6f` adds the
  allocation counter and the one-region T1/S1 no-landmark worlds. `588c684`
  adjusts the owner control to mutate a region ceiling when no landmark
  exists. `704f52a` exercises compound chunk piece geometry and the current
  chunk codec round trip.
- The frozen reference remains f7debf8 plus reviewed instrumentation pinned
  in `tests/support/build_feature_reference.sh`. All four sphere
  fingerprints pass and every earlier feature-v1 digest is unchanged.

The twelve-case corpus now contains 53,382 regions, 205 chunks, 52,480
columns and 839,680 tiles. It covers all 24 Torus and all 22 Sphere
reachable feature families, intentional Sphere absence of burned areas and
dead zones, and no-landmark worlds on both topologies. Every declared chunk
is compared in full; the larger worlds remain sampled region sets, not an
exhaustive claim over every seed or every chunk.

The final Release differential run matched two independent reference runs
and the candidate across all twelve worlds and all ten negative controls:
it took 247.11 seconds with 596,244 KiB peak RSS. The complete CTest run
passed 1,140 tests in 98.32 seconds, including the frozen digests, controlled
thresholds and worker/cache/cancel variations. Measured on fixed exporter
workloads, T8 used 331,951
allocations and 18.8 MiB peak RSS; T64 used 9,871,604 allocations and
54.3 MiB peak RSS. T64's measured generation phases were 1.168 s for
feature selection, 2.516 s for hydrology total, 1.764 s summed across six
reach certifications and 1.793 s across three reach-profile passes
(parallel wall time).

Gate A is complete for the current generator and save format. Remaining
scope belongs to Gates B–F: extracting feature definitions into data
without changing these frozen outputs. The corpus deliberately samples
large worlds and does not claim exhaustive seed coverage; the reference
procedure remains runnable for every migration slice.
