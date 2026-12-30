# Gate I performance, cleanup and delivery

Started clean at `eac87c26738e7e3553edd45e9cfbe99d7d0dd3a7` (Gate H recorded)
with assets tree `d575fe21bbc1bb4637965345be01e656858cd3e1` and no local
changes. Generator 92 on both shapes, Torus projection 0, Sphere projection 1.
Exclusive file format 6, feature operation suite 4, RGNS v4, FSET v1, FGEN v1
and FINS v1. The local Ninja Release build uses Clang 22.1.8, CMake 4.4.0,
C++20 with `-O3 -DNDEBUG`, `DEV_BUILD=ON` and `BUILD_TESTING=ON` on an AMD
Ryzen 7 3700X (16 hardware threads) with 27 GiB RAM.

The frozen Gate A reference tree remains at `build/gate-a-newref/src` with its
Release build at `build/gate-a-newref/ref`. Its feature exporter was built at
`build/gate-a-newref/ref/tests/feature_export`. No source, asset, generator,
projection or save format changes intervened between Gate A and this start.

## Baseline and method

Gate I compares the same benchmark source compiled against the frozen Gate A
tree (catalog-free pre-migration API) and the current candidate, with the same
seed, world sizes, chunks and worker settings. The benchmark is
`tests/benchmarks/feature_performance.cpp`; the candidate build defines
`FEATURE_BENCH_CATALOG` and loads the shipped manifest through
`features::loadCatalog`, while the reference build omits the macro and its
pre-migration API. Both use the same fixed workloads: T8/S8 (seed 20261212,
8x8) and T64/S64 (seed 20261212, 64x64), four representative chunks per shape,
256 px CPU preview atlas, one 64 KiB root-style LOD patch anchored on the first
chunk, and a deterministic 512-definition stress catalog plus a maximum
32-channel, 8-patch overlapping effects catalog.

Reference baseline (`build/gate-a-newref/ref/tests/feature_performance_ref
--report 1`, single run before cleanup):

| Metric | Reference |
| --- | ---: |
| T64 region generation | 1900.213 ms |
| S64 region generation | 1746.518 ms |
| T64 column sampling per chunk (median) | 1.880 ms, 1201..1755 allocations |
| S64 column sampling per chunk (median) | 1.074 ms, 1191..1784 allocations |
| T64 chunk fill (median) | 0.016 ms, 0 allocations |
| S64 chunk fill (median) | 0.026 ms, 0 allocations |
| T64 LOD patch (median) | 3.007 ms, 5303..15132 allocations |
| S64 LOD patch (median) | 9.531 ms, 9895..20625 allocations |
| T64 preview atlas (median) | 990.669 ms |
| S64 preview atlas (median) | 2059.287 ms |
| Process peak RSS | 237,903,872 bytes |

The initial candidate before the first measured optimization was within run
variance of the reference for generation, chunk fill, LOD and preview, and
matched the reference column allocation counts. The benchmark's allocation
counter identified one avoidable per-column heap allocation in
`TerrainNeighborhood::rockAt` (`std::vector<RockBlendSource>` reserve for
every boundary column of a chunk).

Planned slices:

1. Record the starting state and baseline.
2. Add the performance/stress harness, make its quick check enforce no new
   per-column heap allocation on repeated column sampling, and register it.
3. Remove measured per-column allocations (`rockAt`) and rerun parity.
4. Remove duplicate legacy generators/fallbacks and temporary migration
   bridges without changing generated output.
5. Add an end-to-end test-only feature mod fixture and final acceptance checks.
6. Run the full offline differential corpus and Release suite, measure final
   Release performance/variance/memory, verify asset manifest/copied assets,
   and write the final handoff and modding-guide updates.
