# Gate D regional selectors

Starting revision 3c548d0dded274be6cff84b06920662f44b00809 was clean.
The assets tree was 1e9a9e86e99c910bb5f28a18c7b96265fbcb5894.
Gates A through C added the reference exporter, compiler, field samplers,
regional extension pass and format 6 snapshots. Native placement still
owned the shipped flags. Both generators use version 92 with projection
0 on Torus and 1 on Sphere. The local Ninja Release build uses Clang
22.1.8, C++20, -O3 -DNDEBUG, DEV_BUILD and BUILD_TESTING enabled.

## Step 1

93c6b7a extended the selector tree and bound tag and feature dependencies.
The existing samplers and independent rolls already used the required
coordinate transforms, explicit salts and precision. All 38 focused
Release checks passed in 4.87 s. T8, S8, T64 and S64 matched the retained
Gate A reference across all eight files per case in 24.89 s during the
build. This four-case check covers 8,320 regions, 144 chunks, 36,864
columns and 589,824 tiles.

## Step 2

49e61b7 replaced native placement for Beach, Coral Reef, Permafrost,
Desert Dunes, Clearing and Dense Forest on both topologies, plus Burned
Area and Dead Zone on Torus. Sea Ice and Ice Sheet remain native. The
climate pass publishes regional memberships at its barrier before
dependent landmarks. Torus captures Ice Grave eligibility before the
cluster pass writes flags, so worker reads no longer race those writes.
Geometry probes without full content use a selector-only fixture built
from the shipped feature files; the complete exporter keeps its explicit
catalog. All 40 focused Release checks passed, including the eight
shipped threshold cases and a Beach override proving that a changed
definition controls new worlds. T8, S8, T64 and S64 still matched
all eight Gate A records per case.

## Step 3

Spatial rules add `cell` and `site` strategies. A `cell` rule requires
`cell_regions` from 1 to 64 and reduces each clipped canonical cell by
lowest passing roll or canonical scan order. A `site` rule scans
canonical regions and greedily reserves non-overlapping footprints.
Optional `shape` selects square or disc footprints, `write` selects owner
or all member memberships, and `fallback` (`lowest_roll`) chooses the
lowest failing site when no candidate passes anywhere. `exclude_if`
checks optional predicates on every signed footprint image, including
rotated Sphere frames and composed neighbor offsets. `remove_when`
evaluates all stage vetoes against final memberships before clearing any
rule membership. The compiler validates these fields, dependency order
and the existing vegetation ordering, and rejects unsupported strategies
on `per_region`.

The new `feature_spatial_cells`, `feature_spatial_footprints` and
`feature_spatial_errors` cases cover clipped cells, strict roll
thresholds, lowest-roll fallback, site tiling, square and disc members,
wrapped and rotated footprints, neighbor-rotation composition,
owner/member writes, `exclude_if`, post-pass removal, transactional
cancellation and schema and dependency diagnostics. All 57
`game.world.feature_*` checks passed in 31.26 s. The 43 non-baseline
focused checks passed in 4.69 s. T8, S8, T64 and S64 matched all 32
retained Gate A records byte for byte in 21.01 s. The full Release suite
passed 1188 tests in 102.79 s on four workers. Gate D is complete; Gate E
(materials and effects) is next.
