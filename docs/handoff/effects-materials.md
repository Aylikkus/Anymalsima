# Gate E effects and materials

Started clean at `ce0960f1afab4514980e35ef97fa3e93ae91e066` (Gate D
complete). The assets tree was
`1e9a9e86e99c910bb5f28a18c7b96265fbcb5894`. Both generators use version 92,
Torus projection 0 and Sphere projection 1. The local Ninja Release build
uses Clang 22.1.8, CMake 4.4.0, C++20 `-O3 -DNDEBUG`, `DEV_BUILD=ON` and
`BUILD_TESTING=ON`. Gate A fingerprints stay fixed.

## Step 1. Compile ordered feature effects and material roles

`b64d6df` recorded this starting state. `ef1faab` added the schema-1 `effects`
array and the compiled effect runtime. A feature may declare a
`region_weight` channel (`fade`, `warp`, `salt`) and ordered
`quality_floor`, `quality_cap`, `quality_sparse`, `tree_density`,
`flora_density`, `cover_density` and `surface_patch` operations with explicit
priority and optional shared channel references. `surface_patch` includes the
independent detail roll, threshold interpolation and optional pile bump; its
block comes from a bound material slot or a validated inert block.
`soil_effects` operations now also accept a bound material `role` instead of a
direct block key. Parsed defaults (priority, channel, quality floor ceiling,
sparse divisor and minimum) are frozen into snapshots.

The shipped Burned Area, Dead Zone, Clearing and Dense Forest definitions now
carry their original native tuning as operations, using the original salts,
float fade/warp precision, priorities and block-role references. Their
effects run through `World::vegetationAt`, `World::soilQualityAt` and the
ground-cover, flora, tree and terrain sampling consumers when a catalog is
bound; context-free probes keep the legacy functions as the optional
fallback. `TerrainSampler` evaluates surface patches and bumps only through
the compiled catalog, so changing a definition affects new worlds without a
native feature case. Ash patch noise remains on the Burned Area channel and
never moved to Dead Zone.

Added material-only definitions for the still-native landform passes:
`assets/data/features/landforms/volcano.json` binds `basalt` and
`volcanic_vent`, `salt_flats.json` binds `salt_crust` and its dry-surface
soil effect, and `glacier.json` binds `glacier`. `captureRegion` resolves all
six feature roles from the catalog (with the old optional name lookup only
for context-free/partial-selector fixtures). `ChunkManager` resolves shared
`frozen_water`/`snow_deposit` roles from the world material definition for
feature ice/snow columns, edit baselines and air-chunk bounds, and resolves
`basalt` for lava cooling. `GameplayState` resolves snow/ice rendering and
surface-ice/snow simulation identities from the same world roles and uses the
selected snow block's material for its snow shader layer. Inert role
validation continues to reject thermal/light sources, while the vent role
requires an emitting thermal block; all alternate and invalid bindings are
covered by the new focused tests.

## Step 2. Freeze operation suite and extend regression coverage

`ac3b85a` bumps the feature snapshot operation suite to 2 so suite-1 maps are
rejected explicitly instead of silently regenerating without the new ordered
effects. It adds focused cases for effect schema defaults, malformed and
unsupported operations, compiled-versus-native parity (regional blends,
quality, density factors, ash patches and bumps), live definition overrides,
a new mod feature exercising placement/effects/materials through world
generation, missing role bindings and incompatible inert blocks, alternate
material slots on every real consumer path, shared world material roles in
chunk generation, effect snapshot normalization, and mod generation with a
new ID/material.

## Verification

- Focused feature group: all 66 `game.world.feature_*` cases in the full
  Release suite passed, including both `feature_climate` topology barriers
  and the frozen Gate A baseline, variation, cold-cache, worker and
  cancellation digests.
- Full Release CTest: 1,197 of 1,197 tests passed in 108.57 s with four
  workers (`ctest --test-dir build --output-on-failure --no-tests=error -j 4
  -LE device`).
- Twelve-case Gate A differential corpus: all twelve cases (T8, S8, T64,
  S64, T96_42, T96_39, S128_2, T64_flora, S64_fold, T513_4, T1, S1) matched
  the independent reference and repeat digests with all ten negative
  controls detected (exit 0). Coverage: 53,382 regions, 205 chunks, 52,480
  columns and 839,680 tiles, plus the full query/reload/controlled streams.
  Candidate times ranged 0.114–18.256 s (sum 79.90 s on the Release build).
- Candidate generation remains generator 92 with Torus projection 0 and
  Sphere projection 1. All existing frozen digests remain unchanged.
- Copied app assets (`build/src/app/assets`) and `definitions.json` match the
  source tree.

## Outstanding gaps

- The remaining 14 regional features still select through their native
  placement passes; they now consume catalog material/effect slots where
  applicable. Gate F/G will move their placement and geometry into assets.
- Feature-specific preview colors, symbols and UI labels remain in Gate H.
- Interactive display/audio verification was not performed in this headless
  environment.
- Performance/allocation budgets remain Gate I; effect evaluation uses fixed
  inline channel storage and no per-column heap allocation, but full
  benchmark numbers were not recorded here.
