# Testing Guidelines

See the [repository guidelines](../AGENTS.md) and [CTest skill](../.agents/skills/ctest-game-testing/SKILL.md).

## Location & Organization

Keep all project-owned automated tests in this top-level tree. Organize unit tests by the production module they cover and put cross-module scenarios in integration tests. The intended layout is:

```text
tests/
  CMakeLists.txt
  unit/game/world/    # Tiles, coordinates, raycasting, meshing, lighting
  unit/game/items/    # Block/material definitions and validation
  unit/engine/        # Settings, serialization, signals, math utilities
  integration/       # World pipelines, streaming, save/load, cancellation
  fixtures/          # Small, read-only JSON and compatibility examples
  support/           # Shared builders, fake assets, synchronization helpers
```

Create these files/directories as tests are implemented. Additional modules can add `unit/<module>/`. Do not put tests or fixtures in runtime `assets/`.

## Coverage Priorities

Prioritize crucial gameplay rules: air/solid/liquid classification; coordinate and chunk-edge behavior; raycast hits/misses; sunlight attenuation; visible mesh faces and material selection; seeded generation invariants; stale-result rejection and teardown during jobs. Read dimensions and axis conventions from current code.

Cover supporting engine behavior where gameplay depends on it, particularly settings/save compatibility and data validation. Test inventory, needs, and movement rules as behavior is implemented; avoid tests that merely restate component fields.

## Naming & Execution

Use `*_tests.cpp` files and CTest names such as `game.world.chunk_boundaries`. Label by level and domain, for example `unit;gameplay;world` or `integration;gameplay;threading`. Default logic tests should run without a window, GPU, audio device, or network. Label device-dependent tests separately.

Coding agents usually run inside a sandbox with no display server, GPU, or audio device; for example, `./build/src/app/app` fails there with an X authorization error. Prefer headless tests that exercise production logic directly, and validate changes through CTest instead of launching the app. Opt-in device targets such as `lod_render_smoke` may not run in that environment. Device targets need a GPU and a display: mark them as such in their CMake comment and source header, never register them in the default CTest suite (or give them a `device` label excluded from default runs), and list them under "Device targets" in `README.md`. Without a display, do not run them. When a change needs visual or interactive confirmation, say that it is unverified and give the user manual reproduction steps.

CTest registration and a small Release-safe check/registration helper are implemented in `CMakeLists.txt` and `support/test.hpp`. Add cases to the driver and CMake registration together; each CTest case runs in its own process. See `README.md` for build, filtering, and sanitizer commands. Use deterministic inputs, bounded synchronization, and writable scratch paths under the build tree. No numeric coverage threshold is currently required.

### Gate A frozen exporter

From the repository root with the vendored dependencies installed, run
`bash tests/support/build_feature_reference.sh`. This needs the original Git
objects, Clang, CMake and Ninja. The script archives f7debf8 (fb08e70 plus
documentation and test instrumentation), overlays the reviewed trace, owner,
full-chunk, query, reload and controlled instrumentation pinned by the script,
builds under `build/gate-a-final/ref` and checks all four unmodified sphere
fingerprints. Use a fresh destination as its first argument to build another
copy. Keep the archived source directory beside the build because the
executable reads its assets there. Only the vendored dependency directories
are linked from the checkout. Keep their versions fixed. Never copy candidate
code or assets into the frozen tree.

Build the candidate separately in the same environment (Release Clang,
DEV_BUILD and BUILD_TESTING enabled). With Python 3.9+ available at configure
time, use these commands from the root.

```sh
cmake --build build --parallel 6 --target feature_export world_logic_tests
ctest --test-dir build --no-tests=error --output-on-failure -j 2 \
  -R 'game\.world\.(feature_baseline_|sphere_landmark_.*baseline$)'
python3 tests/integration/feature_compare.py \
  --reference build/gate-a-final/ref/tests/feature_export \
  --candidate build/tests/feature_export --output build/gate-a-final/run --controls
```

CTest checks T1, S1, T8, S8, T64, S64, T64_flora, S64_fold and T513_4 against
frozen digests, plus single- and multi-worker, reversed request order, cold
cache and cancellation/restart variations on T8 and S8. The full twelve-case
offline command compares two separate reference runs first and then compares
every record against the candidate. Add `--case S64` for a single case. Use
separate output directories for simultaneous runs. Each run replaces its own
records. The ten negative controls independently change a hydrology coverage
bit, an owner radius or region ceiling bit, membership, a height bit, an old
tile block, an omitted chunk, a full-chunk tile block, a query material, a
reloaded tile block and a controlled threshold result.

The corpus is `tests/fixtures/feature_cases.json`. Each chunk is [x,y,z]
in traversal order. Square cases use `size`; rectangular cases use explicit
`width` and `height` (T513_4 exercises the Torus preflight path). Each optional
sites entry names a centre chunk in a region with that final feature and at
least one non-air tile in the chunk. Include the chunks immediately above and
below each centre. T64_flora samples generated plants and root metadata near a
surface forest, S64_fold crosses signed sphere folds and seams, and T1/S1 are
bounded worlds with no eligible landmark sites. Case settings override the
common seed settings. The settings list follows the header in `FIELDS` from
height_seed through energy. Float values use decimal unsigned bit patterns.
The text stream starts with feature-v1 and resource IDs, followed by final
regions (z,x), then each chunk's columns (z,x) and tiles (z,y,x), x fastest.
Layer fields are counted lists of type, block, data ID, thickness, depth,
saturation bits and topsoil. Soil adds depth, cover ID, density, sediment
and exposed rock. Review the [coverage log](../docs/handoff/feature-reference.md)
before interpreting a pass. Keep old digests and coordinates fixed.

The adjacent `records.stages` file uses placement-v1. Each pass in the
case's ordered stages list contributes one record per canonical region,
with the same scalar fields as final and lake coverage in place of preview
water (-1 before a lake survey). Repeated passes are significant. For
example, T64 removes a cliff at (25,63) and rebuilds hydrology. Trace
only completed passes, after row workers have joined. The regular game
and world_logic_tests compile without the recording implementation.

The adjacent `records.owners` file uses owners-v1. Read the first region
sequence just after salt heights are resolved and the second at publication.
Each region starts with its conservative ceiling. Optional records describe
landmarks in that region's terrain sampler, including shared province
references, pocket bodies, ravine selectors, cliff cells, glaciers and cones.
Cliffs and ravines repeat per member. The final water pass independently
reconstructs the world water field and writes delta fans and their outlets
in cross-shore order. The fixture counts are records, not unique sites.
The checker compares both streams in order and verifies the frozen digests.
Use a fresh reference root when upgrading from an older instrumentation
revision. A binary missing either companion file fails the comparison.

The separate `records.veto` stream uses the same geometry fields. It
records fallback before volcano exclusion, cliffs before coarse screening,
and every completed hydrology survey before wet exclusions, including
Torus preflight when present. The order and counts belong to each case.
Keep the existing published and pre-hydrology geometry hashes unchanged.

The adjacent `records.full` stream uses details-v1. It generates each declared
chunk through production ChunkManager with a fixed worker pool, then writes
the complete 4096-tile slab including displacement roots, sparse root edits,
positioned pieces, generated flora and the per-column polar snow pack through
a real SnowSettlement adapter. Header counts delimit variable piece and plant
records. `ANYM_FEATURE_WORKERS` selects the pool size and
`ANYM_FEATURE_REVERSE` reverses request order without changing canonical
records.

The adjacent `records.queries` stream uses queries-v1. For every chunk column
it records the SurfaceSampler column, material and cover probes, initial
surface, cliff and structure queries; it also records LOD bands and sampled
mesh heights, fixed dated weather, every signed image of the chunk's canonical
point resolved through the topology, collision ray hits and cells, a box-shape
landing cast, and reservoir pool/local-cell identities touching the chunk.
`ANYM_FEATURE_COLD_CACHE` replaces the shared SurfaceInputCache with one
sampler per chunk.

The adjacent `records.reload` stream uses reload-v1. It saves the world map and
touched current-format region files, applies deterministic replace/remove
edits to the first and last surface-bearing declared chunks, saves the snow
ledger, then reloads through a fresh ChunkManager and writes all 4096 tiles,
pieces, flora, root metadata and snow packs for every chunk. Both edited and
untouched chunks are compared.

The adjacent `records.controlled` stream uses controlled-v1. It probes strict
Ice Grave and every flora climate boundary on both sides, including the exact
float boundary, and exercises compound chunk piece storage, geometry queries
and the current chunk codec round trip. `ANYM_FEATURE_CANCEL_CHECK` first runs
a canceled WorldGenerator and verifies it publishes no world before the normal
restart. `ANYM_FEATURE_ALLOCATIONS` prints the operator-new allocation count;
`ANYM_MEASURE=1` enables the production phase/RSS recorder.

The candidate also runs `game.world.feature_artwork_T8` and
`game.world.feature_artwork_S8`. Setting `ANYM_FEATURE_ARTWORK=1` replaces
the albedo and normal texture keys of each material in memory. Both runs
check the same frozen streams, including reload and adjacent generation.
No original file or reference binary changes.

### Gate I performance harness

`tests/benchmarks/feature_performance.cpp` is the shared CPU harness for
loading, region generation, column sampling, chunk fill, distant surface/LOD,
preview atlas and stress catalogs. It links production code only and uses the
same fixed workloads as the Gate A corpus: seed 20261212 at 8x8 and 64x64 on
both shapes, four representative chunks per shape, a 256 px atlas and a
1024-sample LOD patch. The candidate build defines `FEATURE_BENCH_CATALOG` and
reports allocation counts and bytes from overridden global `operator new`.
Run from the repository root:

```sh
cmake --build build --parallel 8 --target feature_performance world_logic_tests
build/tests/feature_performance --check
build/tests/feature_performance --report 3
ctest --test-dir build --output-on-failure --no-tests=error \
  -R '^game\.world\.feature_performance$'
```

`--check` is the quick CTest gate (`game.world.feature_performance`): every
workload generates and fills a chunk, column sampling allocates no per-column
memory on a warm call (the first call only pre-sizes seven fixed caches), and
512 inactive rules plus the maximum 28 additional weight channels, 7 surface
patches and overlapping density/quality effects compile and sample without
per-column allocations. `--report [repeats]` prints wall and CPU
median/mean/sd/min/max and allocation ranges per phase; repeat at least three
times and compare sequential runs on the same machine. The candidate uses the
same workload definitions as the reference; CPU medians help separate real
algorithm changes from scheduler/frequency noise on the large landmark chunks. `--stress-only` still loads the catalog and runs only
the stress cases.

To build the identical source against the frozen Gate A tree without copying it
into the frozen tree, run:

```sh
bash tests/support/build_feature_benchmark_reference.sh build/gate-a-newref
build/gate-a-newref/ref/tests/feature_performance_ref --report 3
```

The frozen reference has no feature catalog and therefore prints
`stress unavailable without the feature catalog`; its `--check` mode is not a
candidate gate because the pre-migration column path still allocates.
Keep reference and candidate runs sequential, use the same build type, and
record repeat variance, peak RSS and allocation counts in the Gate I handoff.
