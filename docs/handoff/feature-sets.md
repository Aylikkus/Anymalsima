# Gate C implementation log

Started clean at 372c6fcfe80eebbb5e1b8d134dc2fde851ec9d16, assets tree
1e9a9e86e99c910bb5f28a18c7b96265fbcb5894. Gates A and B added the frozen
comparison suite and an immutable compiler. Native placement still runs.
Generator 92, Torus projection 0, sphere projection 1, input format 5.
Clang 22.1.8, CMake 4.4.0, Ninja, C++20 Release (-O3 -DNDEBUG),
DEV_BUILD and BUILD_TESTING on.

## 1. Compare storage layouts

Run `clang++ -std=c++20 -O3 tests/integration/feature_set_bench.cpp -o build/feature_set_bench && build/feature_set_bench`.
The 2048² synthetic grid cycles through 256 combinations. Dense adds
three words of mod membership. Times in ms for a cached edit, a query
sweep and 5×5 captures at stride four include a query of each captured
value. Bytes count membership arrays and lookup payload, excluding common
region data and builder scratch.

| Layout | Fixture | Bytes | Edit | Query | Capture |
|---|---|---:|---:|---:|---:|
| interned | base | 16785408 | 1.32 | 2.50 | 3.46 |
| hybrid | base | 33554432 | 4.15 | 2.77 | 1.53 |
| interned | dense | 16785408 | 1.05 | 2.39 | 3.14 |
| hybrid | dense | 33562624 | 3.98 | 3.77 | 3.49 |

Checksums matched (53611705 and 75056333). Choose hybrid for fast base
capture and independent native edits. The interned best case assumes all
transitions known up front. Native generation has many in-place changes
across row workers and after reload. Keeping these edits local avoids
synchronizing a mutable set table or enumerating all possible transitions.

## 2. Carry sets through native generation

Step 1 landed in 7d861f4. Region stays 64 bytes and hydrology Ground stays
16. The Release feature run (17.49 s) passed all frozen comparisons and
the new 96-key case. One lifetime assertion expected the catalog to expire
while the retained hydrology still owned it. Check release after both
owners are reset in the next run. Saving overflow is guarded until the
dictionary codec lands.

## 3. Resolve consumer filters

Step 2 landed in ccd48fa. Step 3 (8158cfa) keeps historical English
spellings alongside namespaced IDs. Each required entry must match,
any forbidden match rejects. Missing namespaced keys are absent. A
context accompanies layers, cover, soil, flora and trees. The region
hover panel lists additional keys without requiring localization.

## 4. Freeze compiler inputs

Retain canonical schema-1 inputs in key order with numeric placement,
footprint and noise defaults made explicit. Capture ordered dependency
fingerprints as definitions enter storage. Block order matters because
existing chunk and terrain records use numeric block IDs. Rendering assets,
translations and the material image library are outside these hashes.

## 5. Version the map and restore its context

Step 4 landed in f9fef82. Format 6 requires generator 92. RGNS v4 stores
row-ordered set indices. FSET v1 stores a sorted dictionary of stable keys
and sorted member lists. FGEN v1 pins the generator, operation suite,
topology, projection, seeds, ordered dependencies and normalized feature
definitions. FINS v1 groups canonical members by kind and owner. It stores
one selector per ravine and one level per pan. Reconstruct the remaining
geometry from the saved seed and generator, including clipped sphere cells.
Restore the compact per-member fields before building terrain halos.
The catalog checks world.json before hydrology replay and retains Torus
delta relabeling. Existing chunk files keep their generated baselines.
The old format cannot be opened for gameplay and the world map cannot
be replaced with a different generation snapshot.

The first combined Release run passed 94 feature, save and landmark cases
in 23.24 s with four workers, including lifetime release, two distinct
salt owners, shared ravine selectors, corruption and missing sections.

## 6. Publish additional memberships

Step 5 landed in 605bb58. Execute additional per-region writers in schedule
order against the native barrier, then publish a new immutable overflow
pool. Reuse the prior binding when there are no additional writers. The
Torus standing_water tag participates in wet landmark exclusion. The
extension fixture uses seed 20261212, 4×4 on both shapes and 81 definitions
in both orders. It verifies 80 simultaneous memberships, a later clear,
preview and halo lifetime, and map round trips. The original placement
passes stay native until Gate D.
