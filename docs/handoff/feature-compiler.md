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

### Remaining Gate B work

Extend the [initial schema](../modding/features.md) beyond local predicates
and a single prerequisite. Add shared samplers, distributions, tags, bounded
footprints, effects, block capability resolution and stage-specific conflict
checks. The asset snapshot is not yet a per-world generation context.
World, preview and neighborhood ownership, job retirement and replacement
tests remain open. Keep generation on the existing path during Gate B.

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
