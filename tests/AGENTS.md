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
documentation and test instrumentation), overlays the reviewed trace and owner
instrumentation from 46d0f1d, builds under `build/gate-a-veto/ref` and
checks all four unmodified sphere fingerprints. Use a fresh destination as
its first argument to build another copy. Keep the archived source directory
beside the build because the executable reads its assets there. Only the
vendored dependency directories are linked from the checkout. Keep their
versions fixed. Never copy candidate code or assets into the frozen tree.

Build the candidate separately in the same environment (Release Clang,
DEV_BUILD and BUILD_TESTING enabled). With Python 3.9+ available at configure
time, use these commands from the root.

```sh
cmake --build build --parallel 6 --target feature_export world_logic_tests
ctest --test-dir build --no-tests=error --output-on-failure -j 2 \
  -R 'game\.world\.(feature_baseline_|sphere_landmark_.*baseline$)'
python3 tests/integration/feature_compare.py \
  --reference build/gate-a-veto/ref/tests/feature_export \
  --candidate build/tests/feature_export --output build/gate-a-veto/run --controls
```

CTest checks T8, S8, T64 and S64. The full seven-case offline
command compares two separate reference runs first and then compares every
record against the candidate. Add `--case S64` for a single case. Use separate
output directories for simultaneous runs. Each run replaces its own records.
The six negative controls independently change a hydrology coverage bit,
an owner radius bit, membership, a height bit and a tile block, then omit
a whole chunk.

The corpus is `tests/fixtures/feature_cases.json`. Each chunk is [x,y,z]
in traversal order. Each optional sites entry names a centre chunk in a
region with that final feature and at least one non-air tile in the chunk.
Include the chunks immediately above and below each centre. Case settings
override the common seed settings. The settings list follows the header in `FIELDS` from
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
