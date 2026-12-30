# Gate H atlas icons and other consumers

Started clean at 0581219 with assets tree
ba67c7ca4bdbd422cc82f937819355abf030af31 and no local changes. Generator
92 on both shapes, projection 0 on Torus and 1 on Sphere. Ninja Release,
Clang 22.1.8, CMake 4.4.0, C++20 with `-O3 -DNDEBUG`, `DEV_BUILD` and
`BUILD_TESTING` enabled. No intervening generator, projection, save-format or
base reference changes were pending.

## Implementation

| Slice | Commit | Change |
| --- | --- | --- |
| Atlas schema | 44c0fc7 | Optional `atlas` objects on feature definitions, decoded CPU texture access, immutable compiled views, presentation revision and base volcano procedural style selection. Atlas metadata and pixels are excluded from generation snapshots. |
| Generic symbols | b9ca30f | Generic feature symbol candidates with stable identity, owner/footprint/relief, deduplication and deterministic ordering. Existing caldera and side mountain drawing are selected procedural styles; the simple side branch is retained. Frozen base raster outputs match exactly. |
| Texture icons and caches | ef094a3 | RGBA texture sprites with pivot, alpha, aspect ratio, width clamps, clipping and occupancy rules. Presentation revisions refresh atlas caches and staged/completed symbol sources. Region inspection uses stable localized labels with mod-key fallback. |
| Extended checks | 4b0e571 | Expanded pre-existing volcano preview tests to prove absent presentation leaves terrain untouched, icon drawing does not mutate terrain-only buffers, fold thinning changes only the icon pass, and generated sphere summits receive the real raster mark. |

All 24 base definitions remain generation-compatible. Only the base volcano
declares atlas metadata, selecting `caldera` for `top_down` and
`mountain_profile` for `side`. Any other feature ID can select the same
styles or a texture icon. Texture authoring lives under
`assets/textures/features/` and uses manifest keys; no base texture was added
because the shipped base content remains procedural.

Symbol candidates carry layer, priority, peak/relief, stable key and owner.
Sorting is ascending layer, descending priority, descending peak, ascending
world X/Z, ascending feature key and ascending owner key; earlier marks claim
occupied pixels. Volcanoes use their real owner summit. Cliffs, badlands,
salt flats and glaciers resolve their canonical owners; ownerless flags and
fallback owner anchors use the canonical region centre. `top_down` is used by
overhead and planet passes, `side` by illustrated/profile passes, and an
omitted view never substitutes the other orientation.

Presentation revisions hash atlas metadata and decoded RGBA pixels. Atlas,
regional and site preview caches use the revision or the published symbol
snapshot, and staged frames scan cells while completed worlds use a spatial
index with matching pixels. Saved worlds restore generation rules from the
snapshot without requiring cosmetic assets; missing icons fall back to no
symbol rather than invalidating terrain. Changing only texture pixels keeps
the snapshot and `world_map.dat` bytes identical.

## Verification

Frozen pre-migration CPU raster outputs were captured before rendering
changes and checked by `game.world.feature_atlas_base_raster_parity`:

| Output | SHA-256 |
| --- | --- |
| Illustrated side atlas, 16 regions, 512 px, seed 90 | `2838eafe3b588f463a0157af082dc3b3e00710b12064a1ecf5ba07696a768516` |
| Pre-migration terrain buffer | `a15c74337c430382580e73d2f77130cc2f65861b2d50287f7fbbec1de719cdf2` |
| Simple side atlas | `9a91f4975def6b511130f7961c0bfd562bff5ce537f4c2b9b5ef54cd3f19e9d9` |
| Overhead atlas | `d5859486def8440b9be40cf87471e083783201a62d7654b8378952d31f9a3447` |
| Torus planet composition | `f36d19bf0ea8468a920d6d15298973ef61d3300782c44e01c29179745ed940d7` |
| Sphere planet composition | `7164c56fd5412deaeff7067d1674f84a1c1af3f8dd5183cbf3c4915f50b249ab` |
| Sphere pre-migration terrain | `4ed3a8a428258f745000856bc73281ee8704dfd63a682d91a7b84511f49ea5b1` |

New quick cases under `game.world.feature_*` cover atlas schema and snapshot
separation, malformed references and textures, two asymmetric sprites with
orientation, pivot, alpha, aspect and clamp checks, single-view and no-icon
definitions, ownerless region anchors, procedural styles under unrelated mod
IDs, multi-region cliff deduplication, priority/layer/key ordering, frame
clipping, water suppression, spatial/full/stage parity, cancellation,
presentation revision rebuilds, save/reload without cosmetic assets, and
legacy/mod inspection labels. Existing planetary volcano, symbol anchoring and
sphere fold tests were extended as listed above. The preview label ran 123
cases in 7.89 s during implementation (`ctest -j 4 -R
'game\.world\.(feature_atlas_|preview_)'`).

The complete offline Gate A comparison ran in Release against the independent
reference at `build/gate-a-newref/ref/tests/feature_export`:

```sh
python3 tests/integration/feature_compare.py \
  --reference build/gate-a-newref/ref/tests/feature_export \
  --candidate build/tests/feature_export --output build/gate-h-full --controls
```

All twelve cases matched every region, placement stage, owner, geometry,
chunk, column, tile, query, reload and controlled stream. Coverage was 53,382
regions, 205 chunks, 52,480 columns and 839,680 tiles. Every original digest
was unchanged and all ten negative controls were detected. Candidate export
times summed to 76.173 s.

The full default Release suite passed 1,218 of 1,218 tests in 102.44 s with
four workers, including the frozen feature baseline, artwork, worker,
cancellation, cache and reload variants plus the new atlas and preview
checks. `cmake --build build --parallel 8` built the app, tools and tests.
`python3 generate_assets.py` ran after the asset edit and left
`assets/definitions.json` and shader outputs unchanged.

## Outstanding gaps

- Interactive world creation and visual inspection were not performed in the
  headless environment. Icon visibility at planetary zoom and pivot
  appearance were verified through frozen CPU pixels, anchors and occupancy
  tests rather than screenshots.
- Gate I owns performance/allocation measurement, temporary bridge cleanup and
  final delivery documentation. No temporary production bridge was added for
  Gate H.
