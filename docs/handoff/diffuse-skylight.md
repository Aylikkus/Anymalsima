# Handoff: diffuse skylight

Status: **Stages 1–6 implemented.** Related handoffs cover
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
opacity as block lighting. Missing slabs use the known air gaps described in stage 6.
Otherwise space below the opaque top stays solid. Missing columns cannot
establish an open sky path.

## Stage 3 rendering

For detailed blocks, `DiffuseVolumes` schedules up to two builds on the
world pool. Each build shares the sunlight sweep's immutable opacity slabs
and sky tiles and copies direct exposure. It traces shaded air next to
geometry. The sampling radius includes the extra four tiles of bounce.
Each build records the chunk columns read by adjacency checks and rays,
including missing columns. Changes in the slab's own column cancel it.
For other changes the main thread checks the actual dependencies at
publication and on later updates. A burst of changes can delay a rebuild
until three quiet frames have passed, with a twelve-frame cap on that
delay. The main thread refreshes the affected volume borders. No derived light is saved.

The block shader reads the existing cover atlas at sampler 5, now RGBA8.
Red holds cover density, green diffuse exposure, blue direct exposure and
alpha readiness. A pending sample uses the voxel estimate. Rebuilds keep
the last complete volume until replacement. The shared surface shader
uses local daylight to fade the added fill to zero at night. The artificial
light volume, water attenuation and minimum light are independent. Moving
the sun does not invalidate samples.

Partial-face sampling is refined in stage 4 and distant consistency in
stage 5. See stage 6 for timing and atlas costs.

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

Distant terrain, foliage and item paths use the shared ramp with the coarse
stage 5 estimate below; they receive the daylight ramp softening but no
partial-face volumes.

## Stage 5 distance consistency

`SkyHeightMap::updateOcclusion` now builds a `SkyDiffuseMap` beside the direct
occlusion map in the same pool job. Its 512×512 texels cover the same
camera-centred 4096-tile window (8 tiles per texel). Each texel stores ground
diffuse exposure, exposure at a reference height above the local ground, the
ground height and the reference height. The worker traces 8 azimuths × 4
elevation rings and the zenith over the 4-tile terrain grid and coarse
structure cells, including one short bounce from a brighter floor. Rays at
the horizon consult the endpoint's overhead top, so a wide roof does not leak
through the 48-tile reach.

Structure sources expose `coarseSkyCells(region, emit)`: massive trees sample
their skeleton into 4-tile solid cells, preserving the open gap below a
suspended limb, while loose snow and structure overrides forward their own
cells. Several sources without coarse cells keep conservative solid columns
up to their recorded top. Unloaded gaps in sources that do not implement the
method remain over-dark, and the map still covers only 2 km around the
camera; distant use remains conservative there.

Terrain LOD, joins and structure slabs sample the diffuse map in `block.frag`
and `terrain_lod.frag` beside the occluder map; the water attenuation, direct
sun gate and artificial light remain separate. `block.frag` requests the
cavity-safe variant, which returns no fill for points more than two tiles
below the local ground height: the coarse map has no cave cavities, so a
loaded cave chunk would otherwise borrow the surface's daylight until its
detailed diffuse volume arrived. `SkyDiffuseMap::exposure` applies the same
below-ground rule for foliage and item probes; `terrain_lod.frag` keeps the
exterior behavior for cliff walls. `foliage_light::sampleSky`
combines direct sky with the coarse diffuse map for plants, tree crowns and
world items. Foliage instances carry diffuse exposure in a fifth instance
vector; item probes pack it into two extra probe slots. `SkyHeightMap`
publishes an `occlusionVersion` so foliage caches, tree descriptors and item
probes refresh when the coarse map changes. Missing or out-of-window diffuse
data returns no fill instead of flashing daylight.

Headless checks: `sky_diffuse_map_geometry` compares open ground, a suspended
branch and a solid pillar at the same top height, plus a wide low roof;
`tree_wood_lod_coarse_cells` verifies tree coarse cells leave gaps below high
limbs; `sky_queries_and_far_shade_without_chunks` verifies the diffuse map is
published and dark under an unloaded roof. Stage 6 exercises an elder approach.
The harness does not check individual crown or item transitions.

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
   Future characters should use the same local illumination. See the elder
   approach measurements below.
6. **Query preparation and profiling.** Compare loaded and unloaded samples
   with the camera elsewhere. Verify a shaded position can have zero direct
   exposure and positive perceived daylight. Measure worker time, cache
   memory, upload cost and frame times during elder approaches and repeated
   edits before settling sampling resolution and GPU storage.

## Stage 6 queries and profiling

On the main thread, call `SkyHeightMap::requestExposure(p)` for an air tile,
let the normal sky and sunlight updates run, then poll `exposureAt(p)`.
Missing or rebuilding inputs yield `std::nullopt`. The result contains
overhead light on the existing 0–15 scale and diffuse exposure including
bounce on a 0–1 scale. Use local daylight for perception. Neither the
camera texture nor the clock is an input. This is a synchronous point
trace once the data is available. Budget it for occasional probes.
The 52-tile neighbourhood fits the 64-column unloaded cache for one point.
Widely separated requests can evict one another.

The probe and volume worker prefer loaded opacity. Otherwise sky tiles
record a clear interval from above the bed and water up to a generated
cliff underside, the first possible wood slab or a known edited roof.
An override clears the affected interval. Mixed structures, unknown
cavities and the lower part of a partially occupied wood slab can remain
too dark. This is unsuitable for deciding visibility through a distant cave.
`sky_queries_and_far_shade_without_chunks` checks the same point under a
roof outside the camera map before and after loading. Direct exposure
is zero, midday fill is positive and midnight fill is zero.
`diffuse_volume_publication` checks agreement with the uploaded byte to
within half a quantization step.

The distant raster keeps the lower floor and occupied roof cells separately.
The four elevation rings now use staggered directions and stop 48 tiles
along the ray, with the crossed intervals precomputed. Bounce reads the
original samples so it cannot cascade in scan order. Water uses the same
air-side fill as other surfaces. At a partially ready volume border, the
filtered green byte already includes the ready fraction. Only the missing
fraction receives coarse fill. Submerged probes start with the attenuated
voxel sunlight and zero diffuse fill, including in the one-cell border.
This keeps open-air light off the bed while the detailed sky job runs.
Obsolete workers stop between cells.

When a cliff spans more than the loaded height, a one-tile proxy can
hand over only the ready slabs. The last two channels of the detail
texture store the first slab and the exclusive upper limit. A zero upper
limit means the whole column. Terrain and shadow passes use the same
range. Along edges facing a proxy, exposed surfaces blend their diffuse
fill over eight tiles. The blend leaves direct light, artificial light
and fully enclosed samples alone. The smoke harness now updates the
camera-relative sky map origin for the cliff and forest runs too.

### Reproduce the measurements

Release build, Vulkan, 1280 × 720, four world workers. Run from the root.

```sh
cmake --build build --target lod_render_smoke --parallel 6
export SMOKE_FREEZE_ANIM=1
SMOKE_RADIUS=4 build/tests/lod_render_smoke build/sky-edits 4000 diffuse
SMOKE_RADIUS=4 build/tests/lod_render_smoke build/sky-cliff 3500 cliff
SMOKE_TERRAIN=2 SMOKE_FOREST=elder SMOKE_ELDER_SPACING=3000 SMOKE_RADIUS=6 \
  SMOKE_APPROACH="600 1 40" build/tests/lod_render_smoke build/sky-elder 4000 handover
```

The cliff captures show the same grassy lip from 144, 65 and 8 tiles east.
The edit run cycles the enclosures above, with the coarse map disabled to
isolate the volumes. Grass luma was 67%, 46% and 33% of open ground for the
branch, cliff and low roof. The lamp-off and lamp-on room means were 7.64
and 54.09 respectively at each time.

| Run | CPU frame p50 / p95 (ms) | Detailed worker total / longest (ms) | Peak cached cells (MiB) | Surface atlas submission (MiB / ms) | Pages |
| --- | ---: | ---: | ---: | ---: | ---: |
| Repeated edits | 4.53 / 9.52 | 3869 / 150 | 3.33 | 70.1 / 5.69 | 2 |
| Cliff | 5.28 / 11.18 | 608 / 131 | 5.16 | 30.4 / 4.09 | 2 |
| Elder | 18.25 / 28.43 | 9523 / 123 | 11.97 | 286.1 / 28.49 | 3 |

`diffuse_profile` reports CPU frame time through flush, including any screenshot
readback during that frame and excluding the harness sleep. Elder frame percentiles exclude initial settling. Worker
and submission totals include warm-up. Worker time sums elapsed build
times of collected jobs, including discarded results. Upload time covers
CPU copies and bgfx submission, excluding GPU execution. Cached cells
count published payloads only, excluding container overhead and snapshots.

Keep the 8-tile coarse grid with 4-tile geometry and the RGBA16F map.
Each map uses 4 MiB of CPU floats, 2 MiB of packed data and 2 MiB on the
GPU. The temporary solid bit grid costs 32 MiB per build. The elder run
published 53 maps, with 16.0 s of tracing and packing (302 ms per map,
down from 521 ms in the first run) and 42.4 ms of CPU upload time.
Keep the RGBA8 cover atlas at one sample per voxel for shaped faces.
Each 144 × 144 × 72 page uses 5.70 MiB, including the cover channel.

The initial elder run found zero black ground frames, zero structure gaps within
128 tiles and zero sunlight mismatches across 16,510,976 cells. Farther
out, 81 frames had up to two missing slabs within 512 tiles. Streaming
invalidated 1,767 of 3,134 collected volume jobs.

### Streaming and elder bark follow-up

The follow-up tracks the columns actually sampled and stages uncovered
branches before publishing a finer plan. Two 652-frame approaches after
the scheduling change recorded zero gap frames at both radii, zero
black frames and zero sunlight mismatches. The runs discarded 52 of
1,664 and 73 of 1,649 builds. The first used 7.53 s of worker time.
The second shared the machine with tests, so compare counts rather than
frame times. The first run submitted 364 MiB to the atlas, more than the
initial run. Reducing unnecessary tracing does not reduce all uploads.

For the bark comparison, keep the camera fixed and change the radius
to put the same trunk in the proxy or the loaded volume. The elder in
this fixture is at X 4283, Z 8097. Look for the dark band on the left
and shadows near individual steps. The proxy uses a few outward samples,
so small differences from the full local sky field remain.

```sh
for r in 2 6; do
  SMOKE_TERRAIN=2 SMOKE_FOREST=elder SMOKE_ELDER_SPACING=3000 \
    SMOKE_CAMERA="4210 8097 1.5708 0.12 0 35" SMOKE_FREEZE_ANIM=1 \
    SMOKE_RADIUS=$r build/tests/lod_render_smoke build/elder-$r 4500 handover
done
```

With the bark changes, the 648-frame approach recorded zero structure
gaps at both distances, zero black frames and zero mismatches across
16,613,376 sunlight cells. It discarded 51 of 1,660 builds and used
7.62 s of detailed worker time. CPU frame p50 / p95 was 17.86 / 28.13 ms.
The atlas received 359 MiB. The fixed-camera comparison at 1280 × 720
gave mean grey levels of 37.8 and 39.1 out of 255 for the same shaded
120 × 180 crop at (360, 220), for radii two and six respectively.
This measures one part of the trunk. Individual step shadows still differ.
