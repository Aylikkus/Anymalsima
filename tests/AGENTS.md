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

### Feature climate check

`feature_climate` is the small headless integration executable for the two
feature placement barriers. `feature_trace_units` compiles the production
generator with `ANYM_CLIMATE_TEST`, which calls `feature_trace::capture`
before hydrology reclassifies land. The normal game and `world_logic_tests`
build without the recording implementation. Both shapes are registered as
`game.world.feature_climate_torus` and `game.world.feature_climate_sphere`.

### Feature performance harness

`tests/benchmarks/feature_performance.cpp` is the CPU harness for loading,
region generation, column sampling, chunk fill, distant surface/LOD, preview
atlas and stress catalogs. It links production code only, uses seed 20261212
for its fixed small workloads, and reports allocation counts and bytes from
overridden global `operator new`. Run from the repository root:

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
times and compare sequential runs on the same machine. `--stress-only` still
loads the catalog and runs only the stress cases.

For large-world profiling, `--sphere [side] [seed]` generates one sphere
world and prints its phase timings and peak RSS (seed defaults to 20261212),
and `--creation [side] [seed] [runs]` drives the creation screen's
`WorldGenTask`, preview atlas and river-clip workers across repeated runs.
Set `ANYM_MEASURE=1` to print the production phase/RSS tables and counters at
exit. The harness has no frozen reference build or baseline corpus; current
generation is the baseline, so use repeated measurements on the same machine
and build type when comparing changes.
