# Gate B implementation log

Started clean at 87c2c6c43c663a574ad6547d685d28e380af23ff with assets tree
35820023af7b6c27c8a86185801a5e524d697546. Since the planning revision,
Gate A added probes and tightened supported save layouts. Both generators
remain 92, Torus projection 0 and sphere projection 1. Local build uses
Clang 22.1.8, CMake 4.4.0, Ninja, C++20 Release (-O3 -DNDEBUG), DEV_BUILD
and BUILD_TESTING enabled. Keep the Gate A fingerprints fixed.

## Step 1. Parse regional placement definitions

Release CTest feature_schema and feature_schema_errors passed (2 cases,
0.03 s). One valid rule and 16 rejection inputs cover schema, duplicate
members, types, topology and numeric boundaries. No generation changes.
Reference resolution and asset loading follow separately.

## Step 2. Compile regional schedules

Step 1 landed in dd3b2db. The compiler assigns zero-based uint16 IDs by
key, resolves one optional prerequisite per writer and builds immutable
schedules per topology. Release app, world_logic_tests and feature_export
built. Four schema and compiler cases passed in 0.05 s, including both
input orders, five graph failures in both orders and the strict temperature
boundary. The generator does not execute these schedules.

## Step 3. Load the beach definition through the asset interface

Step 2 landed in 68dd893. ResourceManager defers the features group until
the ordinary data checks pass. Headless callers use the same
`features::loadCatalog` and retain `IAssets::getCatalog<features::Catalog>()`
before handing data to readers. Registration is for the loading thread.
An invalid replacement leaves the old snapshot available. Regenerating the
manifest added only the features group. The copied manifest and beach file
match the source files.

Release app, world_logic_tests and feature_export built. Run
`ctest --test-dir build -R '^game.world.feature_' --output-on-failure`.
Seven focused tests passed in 3.61 s. The beach comparison uses the
headless content fixture because Torus generation needs layer assets.
At seed 20261212 it agreed on all 4096 regions of each topology, with
300 T64 and 240 S64 beaches. Sphere tests include the early ocean exit.

The twelve Gate A checks passed in 50.54 s of test time. T1, S1, T8, S8,
T64, S64, T64_flora, S64_fold and T513_4 quick exports covered 18,566
final region records, 172 chunks and 704,512 tile records in their primary
streams. No fingerprint changes. Also ran T8 and S8 worker variations and
T8 cancellation/restart. These exercise the unchanged generator. Only
the beach comparison evaluates compiled rules against generated regions.

## Step 4. Compare climate rules before hydrology

Resumed clean at c7cd0f1 (step 3), assets tree
28de160e8234219741b6a613124279023ecca041, same Release configuration
and generator/projection versions as above.

The separate feature_climate executable checks the Torus regional pass
and sphere climate pass before hydrology can remove water features.
Build it alongside feature_export, world_logic_tests and app. The two
integration binaries share the instrumented generator object files.
The frozen exporter and expected records stay unchanged.

Release passed ten focused tests in 7.87 s. At seed 20261212 each rule
matched all 4096 regions per topology (40,960 comparisons). Positive
memberships at placement were as follows.

| Rule | T64 | S64 |
|---|---:|---:|
| Sea ice | 781 | 297 |
| Ice sheet | 227 | 155 |
| Permafrost | 329 | 524 |
| Beach | 300 | 240 |
| Coral reef | 1100 | 394 |

These cover initial placement only. Torus uses the water land classes
including shore. Sphere reads the connected ocean mask. The JSON priority
of the reef rule preserves its different place in each pass.

All twelve Gate A quick, variation and cancellation tests passed in 51.89 s.

## Step 5. Bind ordered mineral layers

Step 4 landed in c7b98c8. The compiler now resolves soil effects after
block and material registration, including the permafrost substrate.
Weights use strict double comparisons. A mod fixture binds basalt and
salt crust in authored order. Reject unsupported operations, duplicate
writes, malformed weights, unknown blocks, missing materials and incompatible
block capabilities. These first two roles accept opaque, inert tagged
rock. Vent heat, shared ice and snow require separate contracts.

Release app, world_logic_tests and feature_climate built. All twelve
focused cases passed in 7.37 s, including the two new binding cases.
The copied permafrost definition matched the source. The next step
exercises the compiled operations independently of gameplay.

## Step 6. Exercise compiled soil operations

Step 5 landed in 7ba6263. Apply resolved operations in array order on
the selected owner's clipped soil, before ground cover. The evaluator
takes a span, topology, sampled weight, submersion state and soil column.
It performs no registry lookup or allocation. Gameplay retains the original
sampler. The new tests check exact and adjacent double thresholds, dry and
submerged surfaces, an empty column, a one-metre layer, splitting, and
reversed operation order.

The first comparison assumed both shapes produced frozen substrate.
Generator 92 sets regional permafrost on both but excludes this landmark
family in sphereLandmarkFamilyEnabled. The asset now explicitly scopes
the substrate operation to Torus. A positive-weight sphere fixture verifies
that the effect itself skips that topology. Do not enable new sphere terrain
as part of this migration.

The feature_permafrost_columns fixture uses a 5×5 world with feature seed
5678 and forced membership at (2,2). It samples 256 columns per topology,
comparing ordinary output with a copy of the halo where only the original
permafrost material binding is disabled. The compiled effect receives the
original landmark weight. All 512 columns matched on both layer metadata
and cover. Landmark generation remains unchanged.

Release app, feature_export, feature_climate and world_logic_tests built.
All 58 cases matching `^game.world.(feature_|landform_)` passed in 35.02 s
with three CTest workers, including all twelve Gate A checks. Verified the
copied definitions and unchanged block file order.

## Step 7. Bind generation inputs to the world

Resumed clean at bcf625a (step 6), assets tree
a8815550ce022b373ee91506e469489893f95a84, same Release configuration
and generator/projection versions. With a supplied catalog, generation
binds one immutable context after shape resolution and before the first
pass. The context selects a regional schedule and preserves the feature
seed's uint32 bit pattern. Both topologies, all terrain halo capture paths,
stage frames and river clip inputs retain the world's binding. Native
headless probes can still omit the catalog. The climate comparison now
reads its schedule through the generated world.

Release app and the three headless targets built. Five focused tests passed
in 2.93 s, including both climate barriers (40,960 comparisons), stage and
river clip delivery, and retention of an old catalog by a surviving halo.

## Step 8. Capture the creation catalog and retire cancelled results

Step 7 landed in 8e01e50. The creation state captures the catalog on
the owning thread and passes it into WorldGenTask. Replacement still joins
the old worker. Cancellation also clears completed but undelivered worlds,
stages and clips, including cancellation between completion and update.
The feature snapshot is independent of the ordinary block and rock assets,
which must still outlive jobs using them.

Release app and world_logic_tests built. Five preview task and cancellation
cases each passed ten consecutive runs (0.45 s). The replacement fixture
uses the full headless rock definitions for the sphere wetland pass.

## Step 9. Rebind the context on save reload

Step 8 landed in 719a8b4. Load World captures the installed catalog before
launching its async job. After checking the saved topology and projection,
readWorldMap binds the saved feature sub-seed and current catalog before
replaying hydrology. This is temporary Gate B behavior. Gate C still needs
the saved feature identity and dependency checks.

Release app and all three headless targets built. Six map and save cases
passed in 0.08 s. The Torus fixture verifies unchanged world_map.dat bytes
and a negative saved sub-seed. The sphere fixture verifies that the restored
shape and the base halo share the loaded context.

## Step 10. Retain the snapshot for preview builds

Step 9 landed in 4d54cea. Atlas, regional, backdrop and site inputs capture
their feature binding on the UI thread from a provisional stage or a
finished world. Existing streamers still retire their workers before the
widget releases the world. A blank water placeholder has no world data.

Release app and headless targets built. All 181 feature, preview and save
cases selected by `game.world.(feature_|preview_|sphere_world_save_catalog)|game.save.`
passed in 29.85 s with three CTest workers. This covers replacing the source
and releasing the old context after the last reader. No interactive display
check was performed.

## Step 11. Compare candidate exports with the catalog installed

Step 10 landed in 3483479. The candidate exporter loads the shipped
definitions after ordinary content. It checks the feature seed, shape and
catalog identity at generation, then checks the new binding after save
reload and on terrain halos from both worlds. The archived exporter and
expected fingerprints are unchanged.

All 28 feature cases passed in 23.11 s on three workers. T8 and S8 also
matched fresh double runs of the independent exporter in
`build/gate-a-newref/ref/tests/feature_export` with all ten negative controls.
The reference exporter source and trace helpers matched the pinned
instrumentation. Its test registrations predate the expanded corpus.
For example, after building the candidate, run the following from the
repository root with a frozen exporter from the Gate A procedure.

```sh
python3 tests/integration/feature_compare.py --case T8 --controls \
  --reference build/gate-a-newref/ref/tests/feature_export \
  --candidate build/tests/feature_export --output build/gate-b-context
```

Compared all eight streams of each candidate against the saved
`build/gate-a-final/run/<case>/reference` records with `cmp`. All 96 files
matched byte for byte, including reload, queries and controlled probes.
The twelve cases cover 53,382 regions, 205 chunks and 839,680 tiles.
The extra exports T96_42, T96_39 and S128_2 and all file comparisons took
41.46 s. The remaining outputs came from the focused runs above. The
generator still places features and fills tiles through the native path.

The complete Release CTest suite passed all 1,159 tests in 118.26 s with
three workers. No generator, projection or save version changed.

## Step 12. Bind shared regional noise fields

Started at 9568e5c with assets a8815550ce022b373ee91506e469489893f95a84.
The compiler resolves cross-file noise references and rejects incompatible
topologies. Each worker can reuse the last sample per field. Release app,
world_logic_tests, feature_export and feature_climate built. Nine focused
cases passed in 2.29 s on two workers, including exact samples at nine
coordinates on both maps in both file orders, signed seed offsets, rounded
thresholds and seven invalid definitions. Placement still uses native code.

## Step 13. Evaluate ordered regional rules in isolation

Step 12 landed in 4870ab8. A worker evaluates a region copy and stores
membership by compiled ID, including required or excluded earlier writers.
The only vegetation effect clears the local value before later reads.
Release app and the three test targets built. Twelve focused cases passed
in 2.23 s with two workers. Synthetic inputs exercise the inclusive 18 °C
boundary, strict humidity, vegetation writes, scratch reuse and seven
invalid rules. Neither the native generator nor assets changed.

## Step 14. Compare dunes, clearings and dense forest

Started at 6dae043. The three new files share a sphere climate field
and use separate Torus fields for dunes and clearings. Dense forest
reads the earlier clearing result. Regenerating the manifest added
only these files. All eight definitions and the manifest matched the
copies beside the Release app, which ran for a ten-second startup
check until stopped by timeout.

Release app, world_logic_tests, feature_climate and feature_export built.
Twelve focused checks passed in 2.32 s with two workers. For seed 20261212,
the comparison reconstructs pre-dune vegetation, clears input flags and
runs the compiled schedule at the native regional and climate barriers.
All 65,536 membership and 8,192 vegetation comparisons matched. Torus
and sphere had 12 and 32 dune regions, 6 and 142 clearings and 189 and
443 dense forest regions respectively. Gameplay still uses native placement.

The full Release suite passed all 1,163 tests in 125.69 s on three workers.
Compared the nine quick exports and fresh T96_42, T96_39 and S128_2
exports to the Gate A reference directory from Step 11. All 96 streams
matched byte for byte across 53,382 regions, 205 chunks and 839,680 tiles.
The three larger exports took 18.07, 17.18 and 28.27 s alongside CTest.
Generator, projection and save versions remain unchanged.

## Step 15. Compile seeded rolls and cross-stage clearing

Started at cf740c1, assets tree af73abc29f353111395ddd54ac30559a08ce40b2,
same Release configuration and generator/projection versions. Definitions
now bind to ordered stages; `rare_vegetation` follows `regional` and is
currently Torus only. Rules accept one `uniform` roll with an explicit
unsigned 32-bit salt and strict probability `lt` in (0, 1], a vegetation
`in` list, and `clears_feature` naming a target written in a strictly earlier
stage. Compilation validates the target topology, stage conflict, roll
fields and ordering before publishing. The evaluator runs each stage against
the same membership scratch and applies rolls through the original
`SoilGenerator::unit` hash with the feature seed.

Added [burned area](../../assets/data/features/vegetation/burned_area.json) and
[dead zone](../../assets/data/features/vegetation/dead_zone.json) under the new
`vegetation` family, with their original BURN/DEAD salts and dense forest
clear. The generated manifest added only these two files; the copied manifest
and both definitions match the source tree. The all 35 `game.world.feature_*`
checks passed in 17.23 s on four workers, including the twelve frozen Gate A
baseline, variation and cancellation cases. The `feature_climate` comparison
matched all 4,096 regions on both maps: Torus at the regional and
rare_vegetation barriers and Sphere at climate plus final absence. T64 had 1
burned area, 4 dead zones and 189 final dense forests (from 189 before rare
clearing); S64 has none. Strict roll boundaries, salt selection, vegetation
`in`, stage isolation and clear ordering are covered by three new unit cases.

The twelve-case quick corpus with all ten negative controls passed in 83.98 s
and 558,012 KiB maximum RSS; every existing digest stayed identical. The full
Release suite passed all 1,166 tests in 102.72 s on four workers. No
interactive display check was performed. The generator still uses the native
placement path.

## Step 16. Add value samplers and compiled feature tags

Started at 294cab8, assets tree
06fb3fa04147ab97303d068d46f3a31ee910776f, same Release configuration and
generator/projection versions. Noise fields now support single-octave
`tileable_value` and `sphere_value` samplers alongside the existing fBm
samplers, plus an explicit optional `seed_salt` unsigned 32-bit value on
every sampler. Torus fBm fields keep their coordinate-offset semantics and
lazily construct one per-field Perlin lattice when production evaluation
needs it. The value samplers use the exact production `SoilGenerator::field`
periodic path and single-octave `Noise3D::value` direction path.

Definitions accept an optional top-level `tags` array of 1 to 16 unique
lowercase identifiers. Compilation builds sorted tag keys, per-feature tag
IDs and ascending feature lists per tag; queries are bounded lookups without
runtime strings. Tests cover shuffled definition order, both samplers against
production formulas at nine coordinates on each topology, seed salts, strict
range validation and malformed tag definitions. The ten shipped definitions
now carry semantic tags, including `vegetation`, `disturbance`, `water` and
`cold`. Tags do not change the native generation path.

The copied manifest and all ten feature definitions match the source tree.
Release app, world_logic_tests, feature_climate and feature_export built.
The 37 `game.world.feature_*` checks passed in 17.02 s on four workers,
including both climate parity checks and all twelve frozen Gate A baseline,
variation and cancellation cases. The twelve-case quick corpus with all
ten negative controls passed in 84.63 s and 605,736 KiB maximum RSS; every
existing digest stayed identical. The full Release suite passed all 1,168
tests in 103.27 s on four workers. No interactive display check was
performed.

## Step 17. Bind feature material roles and shared world materials

Started at 12785e4, assets tree
65e88a8fcbeea1af4a142e67c16e2bceb904fe22, same Release configuration and
generator/projection versions. Feature definitions now accept an optional
`materials` map for the six roles `ash`, `basalt`, `volcanic_vent`,
`salt_crust`, `permafrost` and `glacier`. A separate `kind: world_materials`
definition under `assets/data/features/materials/` binds the shared
`frozen_water` and `snow_deposit` roles; the manifest loader requires exactly
one such definition. Compilation resolves every role once against the loaded
block and material registries and publishes block IDs plus the shared role
pair in the immutable catalog. Inert roles reject thermal, light, flammable,
living-wood and ice-strength blocks; the vent role requires an active thermal
emission; glacier and frozen water require `ice_strength`; snow needs an inert
opaque terrain solid. Diagnostics identify file, ID, role path, block and
reason.

The shipped burned-area feature binds `ash` to `blocks.ash`, permafrost binds
its `permafrost` role, and the new
[world materials](../../assets/data/features/materials/world_materials.json)
file supplies `blocks.ice` and `blocks.snow`. The manifest gained only the new
file and the copied tree matches source. Tests compile all six roles plus the
world definition in both orders, accept alternate compatible blocks for every
role and a custom phase block, and reject malformed, duplicate, missing,
unknown and capability-incompatible bindings. Native readers still use their
existing lookups; Gate E will switch them to the compiled bindings.

Release app, world_logic_tests, feature_climate and feature_export built.
All 39 `game.world.feature_*` checks passed in 17.18 s on four workers,
including both climate parity checks and the twelve frozen Gate A baseline,
variation and cancellation cases. The twelve-case quick corpus with all ten
negative controls passed in 84.42 s and 580,220 KiB maximum RSS; every
existing digest stayed identical. The full Release suite passed all 1,170
tests in 103.14 s on four workers. No interactive display check was
performed.

## Step 18. Bound placement footprints and halos

Started at 6507825, assets tree
65e88a8fcbeea1af4a142e67c16e2bceb904fe22, same Release configuration and
generator/projection versions. A placement may declare an optional `footprint`
object with `radius_regions` (0..10, default 0) and `halo_regions` (0..2,
default 0). Parsing checks exact integer ranges before narrowing to `uint8_t`;
compilation revalidates programmatic definitions and copies the bounded values
into both topology schedules. `Footprint` exposes the resulting side lengths
and footprint area. Candidate strategies still only consume per-region rules.

The focused `feature_footprint_limits` case covers defaults, the maximum
21×21-region footprint with its 5×5 halo, parse diagnostics for objects,
unknown fields, duplicates, fractions and each range, plus compile-time
rejection of hand-built out-of-range values.

## Step 19. Compile multi-target clears, vegetation writes and surface effects

Started at 7d4f522, assets tree
65e88a8fcbeea1af4a142e67c16e2bceb904fe22, same Release configuration and
generator/projection versions. `clears_feature` became the explicit
`clears_features` array (1..8 unique keys). Compilation rejects self clears,
unknown or topology-absent targets, targets not written in an earlier stage,
duplicate targets and same-stage reads of a feature another rule clears in that
stage. A rule may still read and clear the same earlier feature itself.
`set_vegetation` now accepts every vegetation type and writes the candidate
region before later rules read it; both shipped rare-vegetation definitions use
a one-element clear array.

`soil_effects` adds `replace_surface`, which replaces the first layer on dry or
submerged ground. It shares the surface write slot with `replace_dry_surface`,
so overlapping topologies with both are rejected while `replace_substrate`
still composes in array order.

The focused `feature_effect_writes`, `feature_stage_errors` and
`feature_soil_surface_writes` cases cover ordered vegetation writes, multi-target
clears, self consume, self-clear rejection, duplicate and capacity diagnostics,
same-stage clear/read conflicts and dry versus submerged surface replacement.

## Step 20. Check shared vegetation writes and finish Gate B

Started at b48197b, assets tree
65e88a8fcbeea1af4a142e67c16e2bceb904fe22, same Release configuration and
generator/projection versions. A rule that tests `vegetation` in a stage where
another rule writes vegetation must run after every such writer in that stage,
using the existing priority then lexical-ID order. A rule that both tests and
writes vegetation remains valid, and writes confined to another topology or
stage do not conflict. Diagnostics name the reader's `placement[].when` path
and the offending writer key. Topology-scoped soil surface writes on disjoint
maps are now explicitly covered as non-overlapping; an unscoped write still
conflicts with either scoped one.

The new `feature_stage_conflicts` case covers registration order, priority and
lexical ordering, cross-stage and cross-topology isolation, and a same-rule
read/write. `feature_soil_surface_writes` covers disjoint topology writes.
Gate B now has parsing, reference resolution, bounded footprints and halos,
ordered regional schedules, noise fields, rolls, tags, material bindings, soil
effects and stage write/read conflict diagnostics on the immutable catalog.
Generation remains on the existing native path until Gate C replaces the flag
runtime authority.

Gate B exit checks passed in Release: all 43 `game.world.feature_*` checks
including both `feature_climate` barriers and the twelve frozen Gate A cases;
the twelve-case quick corpus with all ten negative controls passed in 84.42 s
at 557,320 KiB peak RSS with every existing digest unchanged; and the full
Release CTest suite passed 1,174 tests in 101.70 s with four workers. The
copied feature definitions and manifest match the source tree. No generator,
projection or save version changed, and no interactive display check was
performed. Gate C can replace the fixed feature flag as runtime authority.
