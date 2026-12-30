# Gate C implementation log

Started clean at 372c6fcfe80eebbb5e1b8d134dc2fde851ec9d16, assets tree
1e9a9e86e99c910bb5f28a18c7b96265fbcb5894. Gates A and B added the frozen
comparison suite and an immutable compiler. Native placement still runs.
Generator 92, Torus projection 0, sphere projection 1, input format 5.
Clang 22.1.8, CMake 4.4.0, Ninja, C++20 Release (-O3 -DNDEBUG),
DEV_BUILD and BUILD_TESTING on.

## 1. Compare storage layouts

At 7d861f4, the prototype used four words per dense set.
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

Checksums matched (53611705 and 75056333). The hybrid prototype won
base capture and allowed independent native edits. The interned best case assumes all
transitions known up front. Native generation has many in-place changes
across row workers and after reload. Keeping these edits local avoids
synchronizing a mutable set table or enumerating all possible transitions.

## 2. Carry sets through native generation

Step 1 landed in 7d861f4. Region stays 64 bytes and hydrology Ground stays
16. The Release feature run (17.49 s) passed all frozen comparisons and
the new 96-key case. One lifetime assertion expected the catalog to expire
while the retained hydrology still owned it. The revised case passed after checking
release when both references are reset.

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
standing_water tag participates in wet landmark exclusion. The
extension fixture uses seed 20261212, 4×4 on both shapes and 81 definitions
in both orders. It verifies 80 simultaneous memberships, a later clear,
preview and halo lifetime, and map round trips. The original placement
passes stay native until Gate D.

## 7. Reload with changed assets

Step 6 landed in ff3ac4e. In the first full run a clock test that serializes
metadata without a map failed. Commit 98d74d5 restored that use while the
map reader still requires positive dimensions. Commit 6620407 isolates
errors in the installed creation definitions from the reload path. The
4×4 seed 123456 case reverses file order, changes a threshold, removes the
source and confirms that an old halo retains the original membership.
A mismatched block registry, incompatible seed, format 5 and an attempted
replacement leave the original metadata and map bytes intact.

Commit cdebf6c checks the eight frozen streams after substituting every
material albedo and normal texture key on T8 and S8. The focused run
passed 9 tests in 5.01 s with three workers, including clock, art,
dense save/reload and sphere cluster checks.

## 8. Repeat the benchmark with the production pool

Run from the checkout root.

```sh
clang++ -std=c++20 -O3 -Isrc/game tests/integration/feature_set_bench.cpp -o build/feature_set_bench
build/feature_set_bench
```

The final harness uses the production sparse pool in both layouts. The
interned variant uses a four-byte handle for the entire set. The hybrid
stores the eight-byte Set directly. The dense fixture combines 88 shared
keys and 8 independent keys. Each query reads two native flags and one mod
key. Timings below are medians of three runs in ms. Payload bytes include
the sparse vectors and their capacities but exclude allocator overhead.

| Layout | Fixture | Bytes | Edit | Query | Capture |
|---|---|---:|---:|---:|---:|
| interned | base | 16781336 | 1.58 | 4.96 | 6.05 |
| hybrid | base | 33554456 | 4.16 | 4.16 | 6.75 |
| interned | dense | 16982016 | 1.58 | 70.50 | 88.88 |
| hybrid | dense | 33755136 | 4.16 | 62.50 | 83.30 |

Checksums matched (53611705 and 58972853). The production results favor
interning for cached edits, memory and base capture. The hybrid keeps
edits independent even on a cache miss, stays within the dense Region
budget and won both query sweeps and dense capture. The extra membership
payload costs 16 MiB per 2048² array before struct packing. These are
synthetic storage workloads. End-to-end performance budgets remain Gate I.

## 9. Verify the format change against Gate A

Commit d9b10f9 shares the standing-water exclusion across both shapes.
Commit ecdcf17 contains the production benchmark above. At f23ab90 the
sphere reload test checks the restored topology and generator directly.

The [independent comparison](feature-reference.md) took 386.76 s with
657680 KiB peak RSS. Each reference repeat matched the frozen digest and
all ten negative controls were detected for each case. A final export
against the retained Gate A records took 97.46 s. All 96 streams matched
byte for byte, including reload and fresh terrain next to saved edits.
No expected fingerprints changed.

| Shape | Cases | Placement stages summed over cases | Regions | Chunks | Columns | Tiles |
|---|---|---:|---:|---:|---:|---:|
| Torus | T8, T64, T96_42, T96_39, T64_flora, T513_4, T1 | 120 | 28741 | 106 | 27136 | 434176 |
| Sphere | S8, S64, S128_2, S64_fold, S1 | 85 | 24641 | 99 | 25344 | 405504 |

The Gate A feature coverage and its gaps still apply. Gate D begins
migration of the 24 native features. Format 6 has no format 5 importer.
Verification was headless. Interactive hover text and travel across
a saved boundary were not checked in the app.

The final standalone Release run passed 1182 of 1182 tests in 105.06 s
with `ctest --test-dir build -j4 --no-tests=error --output-on-failure`.
During concurrent exports the diffuse scene test failed once and passed
20 isolated repeats. Overlapping suites and relinking also produced a
sphere worker timeout and three launch failures. All passed in the
standalone run.
