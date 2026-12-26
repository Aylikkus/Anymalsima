# Handoff: diffuse skylight

Status: **Stages 1–4 implemented for detailed blocks.** Related handoffs cover
[sky light](sky-light.md) and [gameplay light queries](light-query.md).

## Goal

A person standing under a high cliff or an elder tree branch should be able
to distinguish grass, soil and stone even where no sunlight reaches the
ground from overhead. A crop in the same spot still receives zero direct
sunlight. A deep cave should remain as dark as it is today.

The voxel sky field loses at least one of its 15 levels per step
away from direct light. Beyond 14 steps, even a wide opening to the sky can
contribute nothing. Before stage 3, `surfaceSunLight` in `shaders/world_surface.sh`
multiplied the whole daylight response by exposure. Increasing the spread
distance would also carry light farther down tunnels. Raising the minimum
brightness would brighten sealed rooms and nights.

## Keep three quantities distinct

| Quantity | Meaning and use |
| --- | --- |
| Direct sky exposure | Existing attenuated overhead light from `SkyHeightMap::directSky` (0–15). Plants and farming keep their existing thresholds. |
| Diffuse sky exposure | New, time-independent estimate of daylight reaching a place from the surrounding sky and nearby lit surfaces. Rendering and future NPC perception share it. |
| Artificial light | Existing emitters, colour, attenuation and occlusion. Keep their contribution independent of sky visibility. |

Keep block sunlight values and plant growth checks unchanged. The published
voxel field (`Tile::lightLevel.sun_exposure`)
already includes lateral spread. It cannot tell a caller whether a tile has
direct overhead light. Keep the new field separate and derived on the CPU.
No NPC behaviour or full `LightQuery` implementation is part of this work.

## Compatibility

Legacy lighting behaviour and old save compatibility are out of scope.
The implementation may replace internal algorithms, caches and storage
formats. If the format changes, old saves may be rejected without migration
or a legacy loading path. No format change is required for its own sake.

## Estimate how much sky is visible

1. **Sample the surrounding sky.** Start with a coarse grid about four tiles
   apart, 8–16 horizontal directions, several upward angles and increasing
   sample distances. Include shallow angles so a high branch can block the
   zenith while leaving much of the sky visible. Use the sky heightmap and
   available terrain and structure geometry to estimate the visible fraction.
   Tune spacing, angles and reach against the scenes below and measured cost.
2. **Check local enclosure.** Refine with nearby voxels, including shaped and
   compound tiles. Reject paths through solid walls, ceilings and floors.
   Refine near openings and only interpolate between samples that can share
   light. Two points at the same horizontal coordinates may be outdoors and
   in a cave below it. Neither absolute height nor distance below the highest
   block establishes enclosure.
3. **Allow a little bounce.** Spread a limited amount of daylight from exposed
   surfaces over short, unobstructed paths. Attenuate quickly with distance
   and around corners. A cave mouth can pick up light while a passage beyond
   a bend stays dark. Artificial emitters must never seed this spread.

A key prototype question is how to represent gaps below opaque structures.
The heightmap records the highest opaque tile and spans **above** it.
A column top alone cannot distinguish a suspended branch from a solid
pillar. Test both at the same top height. Use actual geometry where loaded,
and evaluate what additional structure or terrain data the coarse estimate
needs elsewhere. Keep uncertain unloaded estimates conservative. Document
their limits before relying on them for distant NPC decisions.

## Compute once, share across views and queries

- Build and cache visibility asynchronously. Refresh affected samples,
  including neighbouring regions within sampling reach, after terrain edits,
  construction, tree growth or cutting, and sky or structure revisions.
  Discard stale worker results. Match samples across chunk and world seams.
- Keep exposure independent of the camera and clock. Apply local daylight
  when shading or querying. Sunset and sunrise should change illumination
  without rebuilding visibility. Keep sunless layers dark.
- Use the refined field near the player and the coarse estimate for distant
  terrain, joins, structure slabs and unloaded queries. Blend consistently
  during streaming and changes in level of detail. Missing data should
  neither flash full daylight nor suddenly black out an elder's shadow.
- Give the future [LightQuery](light-query.md) access to the same CPU samples
  without GPU readback or a loaded camera view. NPC vision and stealth can
  use total illumination. Plant checks continue to read direct sky only.

## Render outdoor shade

In `shaders/world_surface.sh`, separate soft sky illumination from the
directional sun response. If local spread contributes to shade,
combine it with the new estimate using a maximum or bounded blend to avoid
counting the same light twice. Diffuse fill must never activate direct
sun highlights. Keep the existing brightness of open ground and preserve
artificial lighting, water attenuation and the minimum light level.

Use slightly warm sunlight and subtly cooler shade that retains material
colour. Keep the three broad directional bands, softening their contrast
and transitions in outdoor daylight. Preserve contact shadows and darker
undersides. Fade the added fill with local daylight so lamps remain
important at night.

Initial visual targets compare the same material at midday with open,
sunlit ground. These ratios guide screenshot review, not stored light levels.

| Surface | Relative brightness |
| --- | ---: |
| Sunlit ground | 100% |
| Sunlit vertical face | 75–90% |
| Ordinary outdoor shade | 65–80% |
| Under a large elder branch | 45–70% |
| Under an open cliff | 35–60% |
| Deep under a low overhang | 15–35% |
| Cave entrance | 5–25% |
| Deep underground | Existing darkness |

### Second pass on blocks and partial tiles

After broad shade looks right, reduce the contrast between exposed tops
and sides. Review the snow and shallow surface handling in
`shaders/block/block.frag`. For steps, slabs, slopes and compound shapes,
sample the air beside the exposed portion of the face. Blend across exposed
edges where appropriate, without borrowing light through a solid cap.
Small steps should read as continuous terrain while tall walls retain form.
Scale this softening by available outdoor daylight. Keep enclosed corners
and underground geometry distinct.

## Reproduce the CPU comparison

Run from the repository root with a configured test build.

```sh
cmake --build build --target world_logic_tests --parallel 6
ctest --test-dir build -R 'diffuse_|flora_catchup_uses_direct_sky' --output-on-failure
ANYM_DIFFUSE_PPM="$PWD/build/diffuse.ppm" build/tests/world_logic_tests diffuse_scenes
```

The optional PPM is a top-down orthographic cut through the first air
layer above sea level, with +X right and +Z down. Each panel covers 48 by
48 tiles, one pixel per tile. The fixture uses seed 426, replaces generated
tiles with fixed geometry and assumes a vertical sun at local noon. Solid
cross sections appear in dark grey.

Read left to right across each row for direct sky, published voxel sky,
visible sky fraction, original voxel-only daylight and stage 3 daylight.
The last two panels approximate a flat white top. The new response uses
the stronger of voxel exposure and the square root of diffuse exposure
including bounce in shade. Only overhead sun gives a highlight. These
panels omit artificial light, minimum brightness, materials and
postprocessing.

| Row, top to bottom | Direct / 15 | Voxel / 15 | Sky visible at centre |
| --- | ---: | ---: | ---: |
| High branch | 0 | 0 | 73% |
| Open cliff | 0 | 4 | 35% |
| Low roof | 0 | 0 | 16% |
| Narrow shaft | 15 | 15 | 2% |
| Bent tunnel | 0 | 0 | 0% |
| Sealed room with lamp | 0 | 0 | 0% |

These percentages measure visibility, independent of material brightness.
The branch and roof have identical footprints. The shaft retains a direct
view of the sun even though very little sky is visible.

### Prototype boundaries

`sky::DiffuseSkylight` takes read-only column and voxel lookups for one
geometry revision. Keep their backing snapshots alive and unchanged.
Use one sampler per worker and rebuild it after edits. Its horizontal
chunk slices sample every four tiles. Exact probes share the same cache
and can resolve individual doorways without interpolating through walls.
The diagnostics use exact probes for every pixel.

Each probe traces twelve azimuths at four elevations plus the zenith,
checking each crossed cell out to 48 tiles. Remaining light is reduced by
overhead attenuation at the endpoint. Obstacles beyond that range can be
missed. A single bounce from a brighter floor travels at most four clear
tiles horizontally. Loaded profiles and compound pieces use the same ray
opacity as block lighting. In missing slabs, the heightmap treats the
space below an opaque top as solid. This loses the gap beneath an unloaded
branch. Missing columns cannot establish an open sky path. Distant use
will need more geometry or explicit gap information.

## Stage 3 rendering

For detailed blocks, `DiffuseVolumes` schedules up to four builds on the
world pool. Each build shares the sunlight sweep's immutable opacity slabs
and sky tiles and copies direct exposure. It traces shaded air next to
geometry. The sampling radius includes the extra four tiles of bounce.
Column changes invalidate nearby jobs even when the published voxel light
stays the same. The main thread rejects stale results and refreshes the
affected volume borders. No derived light is saved.

The block shader reads the existing cover atlas at sampler 5, now RGBA8.
Red holds cover density, green diffuse exposure, blue direct exposure and
alpha readiness. A pending sample uses the voxel estimate. Rebuilds keep
the last complete volume until replacement. The shared surface shader
uses local daylight to fade the added fill to zero at night. The artificial
light volume, water attenuation and minimum light are independent. Moving
the sun does not invalidate samples.

Partial-face sampling is refined in stage 4. Distant terrain, foliage and
item consistency remain for stage 5. These other draw paths use the shared
colour ramp with their existing exposure estimates. Dense shaded geometry can
take longer to converge. Profile this and the larger atlas in stage 6.

## Stage 4 surface refinement

Shaped and compound cells now supply a diffuse sample for their open air.
`DiffuseVolumes` finds a free point inside each shaded partial cell (above its
profile or inside its largest free interval), samples from that point instead
of the possibly solid cell centre, and keeps its green channel. Exact probes
still share the sky caches; bounce paths check the cell's own geometry before
leaving it.

`block.vert` samples the air cell beside the exposed face: flat faces read the
cell across the face (above a slab, below a thin floor), while inset sloped and
vertical faces read their own cell's free air rather than borrowing through a
cap. `ChunkMesher` stores each shaped side face's depth below its top rim in
the existing owner attribute; compound cells without a legacy profile leave it
deep. `block.frag` softens side faces toward their own top-facing sky near
that rim, scaled by local outdoor daylight. Opaque caps have zero volume values
and cannot feed this fill. Snow side faces use the same air sample above their
rim. The shared colour ramp keeps its three directional bands but caps direct
sun on vertical faces and widens its daylight transitions.

Distant terrain, foliage and item paths still use the shared ramp with their
existing exposure estimates; they receive the daylight ramp softening but no
partial-face volumes.

### Reproduce the Vulkan comparison

With a display and Vulkan device, run from the repository root.

```sh
cmake --build build --target lod_render_smoke --parallel 6
SMOKE_RADIUS=4 SMOKE_FREEZE_ANIM=1 build/tests/lod_render_smoke build/diffuse-stage3 4000 diffuse
```

The harness writes `build/diffuse-stage3_0.ppm` through `_23.ppm` in
groups of three (noon, sunset, midnight). The fixed landscape uses height
seed 1234 and feature seed 5678. The camera faces along +Z at the same
grass, soil and limestone strips for every view.

| Frames | Scene | Midday grass brightness relative to open ground |
| --- | --- | ---: |
| 0–2 | Open ground | 100% |
| 3–5 | High wood canopy | 67% |
| 6–8 | Open cliff | 46% |
| 9–11 | Low roof | 33% |
| 12–14 | Narrow shaft | Wall in view |
| 15–17 | Bent tunnel | Enclosed |
| 18–20 | Sealed room | Lamp off |
| 21–23 | Same room | Lamp on |

The ratios compare mean screenshot luma in a 160 × 100 grass patch at
(260, 535) on the 1280 × 720 captures, using RGB weights 0.2126, 0.7152
and 0.0722. They are visual checks for this fixture. The sealed room
had the same mean brightness at all three times for each lamp state.

## Delivery and validation

1. **Diagnostics.** Capture fixed views with repeatable seeds, camera and
   local time. Compare existing voxel sky, diffuse visibility and final
   daylight separately.
2. **CPU prototype.** Compare an open cliff, high elder branch, low roof,
   narrow shaft, bent tunnel and sealed room. Check that closing an opening
   removes the fill and reopening it restores it. Verify unchanged direct
   values, tile light values and growth eligibility with headless tests.
3. **Shader integration.** Compare midday, sunset and night in the same
   scenes. Check that shaded grass keeps its colour, cave interiors stay
   dark and a lamp still illuminates a sealed room.
4. **Surface refinement.** Review grassy stairs, slopes, partial tiles and
   full walls above and below ground. Check thin floors for light leaks.
5. **Distance consistency.** Walk from distant terrain into an elder forest.
   Check terrain, wood, crowns, ordinary foliage, ground plants and world
   items across chunk boundaries, initial lighting and detail transitions.
   Future characters should use the same local illumination.
6. **Query preparation and profiling.** Compare loaded and unloaded samples
   with the camera elsewhere. Verify a shaded position can have zero direct
   exposure and positive perceived daylight. Measure worker time, cache
   memory, upload cost and frame times during elder approaches and repeated
   edits before settling sampling resolution and GPU storage.
