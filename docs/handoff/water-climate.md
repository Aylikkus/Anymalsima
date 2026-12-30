# Gate G water and climate

Started clean at b678d8f055c3649699723aba0331b231f859dfed with assets
044bc387ddd9d84e96e4cf48158c67a4b3ea8deb. Gate F added compiled geometry
owners and saved aliases. Generator 92, Torus projection 0 and Sphere
projection 1. Ninja Release, Clang 22.1.8, CMake 4.4.0, C++20, -O3
-DNDEBUG with DEV_BUILD and BUILD_TESTING enabled. Use the independent Gate A
exporter described in [Gate F](landforms.md) and keep all original digests
and coordinates.

## Implementation

The feature operation suite remains 4. All 24 base definitions now drive
generation through the compiled catalog: nine regional, eight landform, two
vegetation and five water profiles, plus the separate world material
definition. No generator, projection or region-layout version changed.
Authoring fields and defaults are in the [modding guide](../modding/features.md).

| Slice | Commit | Change |
| --- | --- | --- |
| Aquifer wetlands | 1cef350 | Oasis, Swamp and Marsh pockets, mosaic selection, bank widths and dune lake relabeling use `pocket` and `mosaic` profiles. Shared survey keeps core-to-fringe fallback and failed dune rolls. |
| Lake and Delta | 5912e6c | Basin coverage, desert admission, sphere pocket replay, distributary strength, width, outlet labels and fan marking use `basin` and `distributary` profiles while routing and flood fill stay native. |
| Marine ice and polar caps | 3906a94 | Sea Ice and Ice Sheet placement run through regional rules; their physical depth, Sphere cold-water threshold and Ice Grave cap/snow settings come from `frozen_cover` and `polar_cap` profiles. Shared consumers read the same profile. |
| Local composition and clone | e88321a | `local_relief` composes ordered bench and bowl layers under a new key and placement. Test fixtures build a bench-plus-bowl composite and an independent bowl clone without native feature cases. |
| Sheet identity | 04dc565 | Terrain sampling returns physical depth and sheet class together, so a changed sheet depth keeps surface-preview classification. |
| Partial catalog defaults | f59bcf5 | Material-only partial catalogs retain frozen-cover defaults; full catalogs only enable installed landform operations. |

## Verification

Focused checks during the slices covered the new banks and strict threshold
boundaries, custom lake and fan profiles, custom sheet and snow depths
through terrain, weather and snow baselines, and the composite fixture on
both topology templates with save/reload.

The complete offline Gate A comparison ran in Release against the independent
reference at `build/gate-a-newref/ref/tests/feature_export`:

```sh
python3 tests/integration/feature_compare.py \
  --reference build/gate-a-newref/ref/tests/feature_export \
  --candidate build/tests/feature_export --output build/gate-g-full --controls
```

All twelve cases matched every region, placement stage, owner, geometry,
chunk, column, tile, query, reload and controlled stream. Coverage was
53,382 regions, 205 chunks, 52,480 columns and 839,680 tiles. Every original
digest stayed unchanged and all ten negative controls were detected. The
command passed in 4:09.71 wall time with 597,400 KiB peak RSS; candidate
export times summed to 77.515 s.

The full default Release suite passed 1,208 of 1,208 tests in 99.47 s with
four workers and 746,808 KiB peak RSS, including the frozen feature baseline,
variation, cold-cache, worker, reload, ice, surface-ice, polar-snow, seam and
older-version checks. The application and copied runtime assets built
successfully.

## Outstanding gaps

- Gate H owns authored icons, symbol pins, preview styles and UI labels.
- Gate I owns performance measurement, cleanup and final delivery checks.
- Interactive world creation and visual inspection were not performed in the
  headless environment.
