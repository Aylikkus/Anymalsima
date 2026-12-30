# Gate I performance, cleanup and delivery

Started clean at `eac87c26738e7e3553edd45e9cfbe99d7d0dd3a7` (Gate H recorded)
with assets tree `d575fe21bbc1bb4637965345be01e656858cd3e1` and no local
changes. Generator 92 on both shapes, Torus projection 0, Sphere projection 1.
Exclusive file format 6, feature operation suite 4, RGNS v4, FSET v1, FGEN v1
and FINS v1. The local Ninja Release build uses Clang 22.1.8, CMake 4.4.0,
C++20 with `-O3 -DNDEBUG`, `DEV_BUILD=ON` and `BUILD_TESTING=ON` on an AMD
Ryzen 7 3700X (16 hardware threads) with 27 GiB RAM. No asset files changed
between the start and final trees; `assets` tree remains
`d575fe21bbc1bb4637965345be01e656858cd3e1`.

The frozen Gate A reference tree remains at `build/gate-a-newref/src` with its
Release build at `build/gate-a-newref/ref`. Its feature exporter was built at
`build/gate-a-newref/ref/tests/feature_export` and the shared benchmark source
was built separately against it by `tests/support/build_feature_benchmark_reference.sh`.

## Implementation

| Slice | Commit | Change |
| --- | --- | --- |
| Baseline | `e539b34` | Recorded the starting revision, toolchain, cache/format versions, baseline timings and stress workloads. |
| Rock boundary allocation | `d31ca44` | Replaced the per-column `std::vector<RockBlendSource>` in `TerrainNeighborhood::rockAt` with a four-element stack array, preserving the deterministic blend sort and tie order. |
| Flat memo caches | `4b66526` | Replaced per-insert `unordered_map` node allocations in terrain shape, cliff-owner and natural-shape memo tables with reusable open-addressed caches. |
| Benchmark harness | `8703b89` | Added `tests/benchmarks/feature_performance.cpp` and `game.world.feature_performance`; it reports phase timings, wall/CPU variance, allocation counts/bytes and peak RSS, with fixed Gate A seeds, shapes, sizes and representative chunks. |
| Vegetation cleanup | `a6630be` | Removed the duplicate native vegetation tuning/functions from `vegetation_flags.hpp`; `World`/`TerrainNeighborhood` now use the compiled catalog effects exclusively, and tests cite compiled weights/factors/patches. |
| Landform cleanup | `136a431` | Removed hardcoded duplicated landform defaults from `LandformProgram`/`IceProfile`; parsed JSON supplies every active profile. The partial-selector fixture now compiles shipped landform rules, and unit probes bind an explicit test context instead of relying on a hidden C++ generator. |
| Test-only mod | `37a6c72` | Added `tests/fixtures/features/test_only_mod.json` and `feature_mod_roundtrip`: new ID, both topology placements, ordered composite `local_relief` bench+bowl, alternate `ash` material (`blocks.sand`), quality/density/surface-patch effects, both texture atlas views with asymmetric pixels/pivots, exact base parity when removed, and format-6 save round-trip. |
| Reference benchmark | `88e572a` | Added `tests/support/build_feature_benchmark_reference.sh` to compile the same harness against the frozen Gate A tree without copying candidate code or assets into it; preview now carries the bound catalog where available. |
| Sampling allocation fix | `9006b8a` | Pre-sized chunk sampler memo tables and measured the cold column path; stress and normal column sampling allocate only a small fixed set of cache buffers (8 allocations cold, 0 on repeat). |
| Stress checks | `e8dda63` | Added 512 inactive-feature and maximum overlapping-effects stress catalogs to the quick gate and verified their warm column sampling allocates no per-column memory. |
| Sample stability | `b12a877`, `be33f63`, `76eb667`, `05d4fed`, `287c102` | Repeated LOD/preview/chunk/column samples for bounded variance and report CPU time beside wall time. |
| Sampling optimization | `b18160f` | Added `TerrainNeighborhood::hasFeatureWeights()` to skip weight evaluation where no captured region can feed a channel, and restructured `features::sampleWeights` to visit each 3x3 region once and test all channels, preserving exact per-channel distances and noise order. |
| Documentation | `1c224df` | Expanded `docs/modding/features.md` with a complete composite/icon/mod example, validation diagnostics and save behavior; documented the Gate I harness and reference build in `tests/AGENTS.md`. |

## Final benchmark

Both binaries were run sequentially on the same machine with the same harness
source and `--report 5`. Each row is the wall median in ms unless noted; medians
come from 5 region runs, 12 cold column samples, 4 LOD samples, 12 chunk fills
or 3 preview runs as applicable. `alloc` lists the [min..max] allocation count
per sample. Reference runs print no stress case because the frozen pre-catalog
API has no feature catalog.

| Workload / phase | Reference | Candidate | Delta | Candidate alloc |
| --- | ---: | ---: | ---: | ---: |
| T8 region generation | 9.818 | 9.718 | -1.0% | 3,663 |
| S8 region generation | 124.723 | 128.121 | +2.7% | 3,839 |
| T64 region generation | 1823.530 | 1831.048 | +0.4% | 646,561 |
| S64 region generation | 1651.821 | 1635.146 | -1.0% | 1,093,029..1,093,950 |
| T64 columns/chunk | 2.110 | 1.480 | -29.9% | 12..274 |
| S64 columns/chunk | 0.719 | 0.534 | -25.7% | 8..185 |
| T64 warm columns repeat | 0.083 | 0.065 | -21.7% | 0 |
| S64 warm columns repeat | 0.189 | 0.176 | -6.9% | 0 |
| T64 chunk fill | 0.015 | 0.014 | -6.7% | 0 |
| S64 chunk fill | 0.025 | 0.025 | 0.0% | 0..19 |
| T64 surface column | 0.002 | 0.002 | 0.0% | 1..853 |
| S64 surface column | 0.001 | 0.001 | 0.0% | 1..994 |
| T64 LOD patch | 1.330 | 1.384 | +4.1% | 5,303..10,658 |
| S64 LOD patch | 3.365 | 2.411 | -28.4% | 9,895..15,246 |
| T64 preview atlas | 451.817 | 422.190 | -6.6% | 245,153..259,743 |
| S64 preview atlas | 735.571 | 649.276 | -11.7% | 483,941..706,595 |

Budget checks apply to the fixed workloads: region generation stayed within
the 10% budget (worst wall median +2.7% on S8; CPU median -2.1%), column
sampling improved well inside the 5% budget (-25.7% or faster), chunk fill
was 0 to -6.7%, and LOD was +4.1% wall on T64 (CPU median -0.3%) and -28.4%
on S64. No budget overrun is unresolved. Heavy landmark/delta chunks account
for most wall-time variance (e.g. T64 column sd 14.862 ms, max 53.295 ms);
the CPU-time medians track the same direction and confirm the optimizations
rather than a wall-clock speedup from scheduling. Process peak RSS was
336,949,248 bytes for the reference and 339,378,176 bytes for the candidate
(+0.7%). Loading measured separately: reference content load 1.822 ms; candidate
content load 2.226 ms plus feature catalog parse/compile 1.236 ms (6,857
allocations, 752,152 bytes), with generator 92 and both projection versions
unchanged.

### Stress workload

Candidate-only stress covers a 512-definition inactive catalog (`520` rules
per topology; compile 16.362 ms, 81,021 allocations) and a dense catalog with
all 32 weight channels, 92 quality effects, 4 density effects and 8 surface
patches (compile 1.537 ms, 11,290 allocations). Generating T8 took 11.413 ms
with inactive rules and 9.635 ms with dense effects (baseline T8 9.718 ms).
Cold column sampling allocated 8 fixed buffers and warm sampling allocated
0 per-column allocations in both stresses; total stress wall allocations were
108,327 / 15,286,453 bytes. The quick CTest gate asserts the same fixed-buffer
and zero-warm-allocation behavior.

## Verification

- Full Release CTest suite (`ctest --test-dir build --output-on-failure
  --no-tests=error -j 4 -LE device`): **1,220 of 1,220 passed**, 109.27 s
  reported test time (109.37 s elapsed), peak RSS 740,916 KiB under GNU time.
  New `game.world.feature_performance` passed (5.84 s) and
  `game.world.feature_mod_roundtrip` passed (0.84 s).
- Complete offline Gate A differential corpus, run in Release against the
  independent frozen reference:

  ```sh
  python3 tests/integration/feature_compare.py \
    --reference build/gate-a-newref/ref/tests/feature_export \
    --candidate build/tests/feature_export --output build/gate-i-full --controls
  ```

  All twelve cases matched every final/placement/owner/veto/full/query/reload/
  controlled stream and all ten negative controls were detected. Coverage:
  53,382 regions, 205 chunks, 52,480 columns and 839,680 tiles. Every original
  digest remained unchanged. Wall time 4:07.03, peak RSS 601,740 KiB;
  candidate export times summed to 74.273 s. The frozen reference procedure
  and `tests/support/build_feature_reference.sh` remain intact.
- Asset checks: verified `build/external/bgfx.cmake-1.143-9241-532/cmake/bgfx/shaderc`,
  ran `python3 generate_assets.py` (exit 0, no manifest/shader diff, no block
  reordering), rebuilt the full app and all test tools, and verified
  `assets/` matches `build/src/app/assets/` after removing three stale copied
  files from older changes (`data/blocks/vegetation_v2.json`,
  `data/items/furniture/wall_bracket.lua`, `data/items/small/book.lua`).
  `assets/definitions.json` retains all 25 feature-group files in the original
  order.

## Cleanup and remaining compatibility notes

- Duplicate legacy vegetation tuning and its context-free fallback are gone;
  compiled effects are the only live implementation.
- Hardcoded landform tuning defaults are gone; the catalog compiler fills
  every active profile from JSON and the partial-selector fixture compiles
  shipped JSON definitions instead of a C++ duplicate.
- Per-column heap allocations in the boundary rock blend and routine terrain
  memoization were removed. Warm column sampling is allocation-free; the first
  warm-up allocates eight fixed cache buffers per sampler.
- The frozen Gate A exporter and its archived sources remain the independent
  reference; no candidate source or asset was copied into that tree.
- Interactive rendering and app-driven visual inspection were not performed
  in this headless environment. Preview tests and frozen raster digests cover
  the CPU artifacts; manual launch remains an optional display check.
- Persisted RGNS v4 membership still uses compact compatibility bit slots for
  the existing base feature keys, and partial-selector unit fixtures without
  full block registries retain a role-name material fallback. Full production
  catalogs bind materials through asset roles; new feature identities,
  placements, effects, composites and icons require only JSON. No generator,
  projection, save format or operation-suite version changed.
