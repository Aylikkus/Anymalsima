# Liquid revision v2

Implementation handoff for **both Sphere and Torus**. Every step applies to both world
shapes, including delta generation, simulated rivers and waterfalls, and lava rendering.
Use the existing [liquid revision](liquid-revision.md) and [water handoff](water.md) for
the standing-water, dam, ice and storage contracts. The [game vision](../../IDEA.md)
calls for connected volumes, vertical flow, dangerous flooding and gradual freezing.

## What the references show

The reference pack was supplied at `/tmp/water`. Use the written checks below if the
files are unavailable in a later session.

| Reference | What to reproduce or aim for |
| --- | --- |
| `water4.png` | The two-edit shoreline case. Remove the wet partial block, then open the adjacent block. Water should enter the new opening when the shared face is both open and submerged. |
| `lake-border-no-snow.png` | A bare strip around cold water in distant terrain. Snow should reach the dry side of the shore wherever the same surface carries snow in detailed chunks. |
| `depression.png` | A straight, region-shaped material boundary between exposed rock and soil. Keep the exposed basin interior and blend its shoulders into nearby soil. |
| `delta.png` and `delta-desired.png` | Start with a broad trunk. Divide it into several narrow, visibly separate channels across the mouth, with exposed strips between them. Let each channel enter the same receiving body. |
| `water1.png` and `water3.png` | A continuous rock retaining wall and a river raised above its valley. Give the channel a terrain-supported bed and banks that merge into their surroundings. |
| `water2.png` and `water6.png` | A dry strip between river and receiving water. Check connectivity through the final voxels and their open faces. |
| `water5.png` and `water7.png` | Repeated full-block steps on slopes. Grade the channel with downhill ramps and connect each drop to downstream water. |

## How the current paths fit together

- **Shore edits and volume.**
  [WorldEditor](../../src/game/world/editing/world_editor.cpp) sends solid and piece
  changes to [ChunkManager](../../src/game/world/chunk/chunk_manager.cpp). The manager
  maintains recorded cut candidates, checks generated wet neighbors, surveys edited
  connections and measures openings using
  [fluid profiles](../../src/game/world/hydrology/fluid_cell.cpp). The `Reservoirs`
  ledger owns finite lake storage and local cell volume. Sea is a fixed boundary. A
  local wake only wakes existing local volume. One nearby code path excludes edited sea
  cells from `waterSourceAt`, and another skips standing-water projection into edited
  partial cells. Candidate discovery also starts from the generated footprint. These are
  concrete leads for the two-edit failure. Identify the first failing stage in a
  regression before changing any guard.
- **Terrain and routing.**
  [GeneratedHydrology](../../src/game/world/hydrology/generated_hydrology.cpp) resolves
  standing footprints and uses the coarse drainage paths to build fine
  [reaches](../../src/game/world/hydrology/generated_rivers.cpp). Some routes can
  publish a `Plateau` or `ClosedBasin` endpoint with no receiver. A route with a
  receiver can still have a gap in its final sampled bed, stage or footprint. The grade
  solver, bed-depth floor and dry-bank closure can raise low ground to contain a
  prescribed stage. Soil gives some river columns sediment, but that classification
  alone cannot hide a raised wall. The wide Torus delta planner carves a raised plain
  and multiple spans under one reach with a representative outlet. The delta publishing
  path is currently Torus-only.
- **Snow and depression materials.**
  [SurfaceSampler](../../src/game/world/generation/surface_sampler.cpp) derives distant
  seasonal pack eligibility from generated water, terrain shape and slope, then
  [terrain LOD](../../src/game/world/lod/terrain_lod.cpp) samples heights and materials
  at different footprints. Detailed snow uses `snow::polar::Baselines` and environment
  geometry. Compare dry-edge classification, pack support, mesh sampling and
  invalidation before assigning the snow bug to a single layer.
  [TerrainSampler::soilColumn](../../src/game/world/generation/terrain_sampler.cpp)
  returns early for depression regions, producing bare substrate or salt crust before
  the normal neighboring-soil blend.
- **Runtime rivers.** [Reservoirs](../../src/game/world/hydrology/reservoirs.cpp) routes
  spring discharge, lake outlets, dam holds and downstream transit on a coarse budget
  clock. Chunk reconciliation projects mean river stages back into voxels. The
  [chunk mesher](../../src/game/world/chunk/chunk_mesher.cpp) uses generated direction
  and can draw a waterfall sheet along a rock face. Local spill flow already uses
  capacity, shared openings and gravity, but its sweeps are also bounded per update and
  can move a parcel down a loaded air column in one sweep. The ordinary river channel
  uses stage projection for its visible fill.
- **Rates and lava.** [GameplayState](../../src/game/states/gameplay_state.cpp) passes
  integer game seconds to water and lava. At normal speed one real second is 20 game
  seconds. Water has a per-visit lateral limit and frame work limits, including a
  65,536-cell default local visit budget. Vertical local transfers can offer the full
  source fill. [LavaFlow](../../src/game/world/hydrology/lava_flow.cpp) already
  schedules deadlines, uses a local deposit cap of 8 of 16 volume units per game second
  across its outgoing faces, and advances at most 32 events per update in
  [ChunkManager](../../src/game/world/chunk/chunk_lava.cpp). Multiple mouths can draw
  from the same crater. The detail and terrain meshes both draw
  molten surfaces from the crater and deposit data using the shared liquid shaders.
  See [step 9](#9-give-lava-the-same-visual-capabilities-item-10) for the material
  contract and distant representation.

## 0. Pin the fixtures and save boundary

- Capture one reproducible example per reference category, recording seed, topology,
  world dimensions, generator version, coordinates, time, camera, terrain detail and
  edit order. Add small deterministic CPU fixtures where exact reference locations are
  unknown. Include an ordinary chunk edge, a vertical slab edge, a Torus wrap and a
  rotated Sphere seam.
- Record baseline progress and costs on a still river, active river, waterfall, coast
  cut, lava breach and dry control. Use [liquid-baseline.md](liquid-baseline.md) for the
  profiling setup. Separate generation, active work, reconciled cells and columns,
  mesh/light dirties, uploads and frame time.
- Establish the save policy before removing definitions or changing reach identities.
  Reserve the retired floodplain and mangrove feature bits. Mangrove tree assets and
  serialized IDs remain valid. Check reach and body identities before changing
  hydrology, and keep the saved liquid volume authoritative.
- Version new generation for both shapes through the actual creation and load paths.
  Audit `WorldMeta`, Torus and Sphere generator entry points, world-map replay,
  `river_profiles.dat`, chunk baselines, terrain edit comparisons and the references in
  `water.dat`. Version changed save payloads explicitly. Treat generated profiles as a
  rebuildable cache and ledger volume as authoritative.

## 1. Fix the two-edit shoreline connection (item 1)

1. Exercise both natural partial shapes and the piece-removal path through
   `WorldEditor`. After each edit, record the composed geometry, tile ownership,
   projected source head, wet face, capacity, edit tracking and delivered volume. Start
   from the same source shape and Y-level as the screenshot fixture. Test both orders of
   excavation.
2. Revalidate the edited cell and its face neighbors against committed geometry. Where a
   previously recorded or newly edited cut becomes connected, re-arm it. Resolve the
   source from real body or local ownership and an open, wetted part of the shared face.
   Use `SurfaceTopology` for endpoint identity and opening orientation. A lake debit and
   accepted destination credit must agree. A sea supplies only accepted volume and keeps
   its level.
3. Retain a bounded pending contact when a recorded edit touches unknown geometry.
   Resume it when that geometry loads. Revalidate before delivery if the opening was
   plugged, re-cut or rotated. Keep ordinary untouched shores idle.

**Exit check.** At lake, sea and ocean shore fixtures, the second break starts a
physical flow, including across a seam and after save/reload between edits. An
above-water notch, a closed face and a full plug leave the destination dry. A soaked
isolated pocket can empty only the water it owns.

**Implementation.** A generated wet ramp can hold reservoir water at the same Y as
the bed. Cut discovery includes that tile and delivery checks the current waterline
against the shared opening. The reservoir projection and slab index keep that source
available after the solid is removed. The two-edit regression exercises block removal
on Torus and piece removal on Sphere, then encodes and reloads the shore slab before
removing the bank. It checks that the second break adds sea input and the source
waterline stays level. The fixture coordinates and the original failure are recorded
in [the baseline](liquid-baseline.md).

## 2. Remove the floodplain and mangrove region features (item 9)

- Remove both feature selectors, runtime flag consumers, generation branches, preview
  and inspector labels, localization entries and feature-specific tests on Sphere and
  Torus. Trace Torus selection in `world_generator.cpp`, Sphere masks in
  `sphere_generation.cpp`, and shared uses in `landforms`, hydrology, flora, trees and
  preview. Remove the dedicated floodplain footprint, widening, bank and sediment
  inputs, overlap rules and legacy switches. Keep ordinary wide rivers, wetlands, flood
  physics and their valid data. The river profile payload stores the underlying reach
  and does not serialize floodplain width.
- Keep the mangrove tree form, habitat, skeleton, wood, and materials. Let the tree's
  existing habitat rules determine where it grows. Remove only the mangrove region
  flag and its map and inspector labels. Keep content IDs and verify the copied assets.
- Drop the retired flags when reading older maps. Preserve the save format and the
  stored voxels and liquid ledgers. Increment the generator version for new worlds.
- The [Sphere landmarks plan](sphere-world-landmarks.md) now tracks deltas through this
  handoff.

**Exit check.** Generate both world shapes and check that neither region feature
appears. Verify mangroves still grow in eligible habitat, ordinary wide rivers and
wetlands still generate, and old maps load with the retired flags stripped.

**Implementation.** Torus generator 66 and Sphere generator 67 omit the feature bits.
The map decoder discards both bits from existing saves, with no change to the format,
river-profile layout, or mangrove asset IDs. The Torus seed 90 tree regression finds
natural mangroves using the existing habitat rules without a region flag. The shared
habitat and skeleton test still checks shallow-water placement and stilt roots.
The app built successfully, and the affected headless selection passed 308 of 309
cases. The remaining failure is the Sphere wetland seam case recorded in step 0.

## 3. Fix snowy shores and blend depression shoulders (items 2 and 4)

1. Reuse the detailed snow baseline rule for distant support, including the effective
   ground shape and wet/dry decision. Compare cold dry cubes and ramps, partly submerged
   ramps, open water and ice-covered shore. If pack sampling already agrees, fix
   shoreline/material sampling or invalidation at the affected LOD levels. Use
   sufficiently fine dry-edge samples so a coarse material texel across the shoreline
   cannot erase a valid pack. Preserve separate ice support and the Ice Grave regime
   where applicable.
2. Keep the depression geometry and salt-pan mask. Replace the hard soil cutoff with a
   deterministic blend from the exposed interior to the neighboring eligible soil. Use
   the existing soil transition, topology and terrain slope inputs where they fit.
   Change actual thin soil/rock layers so terrain generation, LOD, surface queries and
   vegetation agree. Keep rock on steep faces and intentional salt crust in the pan.
   Test contiguous depression regions as one interior rather than drawing a ring at each
   region boundary.

**Exit check.** A cold lake and sea shore retain snow on eligible dry ground as detail
streams in and out. Open liquid remains exposed and icy ground agrees across LODs.
Depression shoulders no longer trace region edges. Check Torus wraps, folded Sphere
neighbors, warm shores, salt pans and a snow update after thaw or excavation.

**Implementation.** Distant seasonal snow uses the detailed terrain wet/dry rule.
Provisional LOD water still uses the certified footprint and checks shallow shore
cells against the detailed rule before suppressing snow. Torus generator 68 and
Sphere generator 69 also blend bare depression rock with the neighboring soil
weights. The blend preserves exposed interiors and the salt crust layer. The
previous soil profile remains available when older terrain is regenerated.

The headless checks compare cold shore packs in detailed, exact LOD and provisional
LOD sampling on both world shapes. The depression fixture checks mixed soil and rock
across the shoulder and agreement between signed and canonical seam images.

## 4. Grade the channel against terrain and certify every outlet (items 5 and 6)

1. Resolve each generated route downstream-first against an actual receiving sea/ocean,
   lake or already certified reach. Pick contacts in the refined standing-water
   footprint and use receiving stage and bed as constraints. Re-route within a bounded
   corridor if a saddle or drop fails grading. A genuine terminal basin can receive a
   river once it has a resolved wet footprint and storage. When no valid route or basin
   can be found, omit that candidate and repair dependent routes and coarse preview
   strokes. A bare plateau or dry closed-basin endpoint cannot terminate a published
   channel.
2. Solve the longitudinal bed and water grade together with the cross-section. Allow
   level pools, natural grade breaks and a designated waterfall lip and landing. Prefer
   realistic incision or rerouting over lifting the bed and adjacent land into a
   retaining wall. Set a bounded allowance for shallow irregularities and intentional
   fill. Test the support and visibility of the whole wetted width, including rivers up
   to a region wide. Drive gradual shoulder slopes and sediment thickness from the
   channel profile and local soil, with exposed bedrock at actual cuts and steep falls.
3. Certify on the final sampled representation, after water priority, bed/floor shaping,
   rasterization and partial geometry. Require a continuous face-connected wet route or
   a connected falling path between lip and landing. At a confluence verify the target
   reach owns the downstream receiving cells. At standing mouths verify shared wet
   cross-section at the final receiver level and no dry lip. Validate the combined
   reach/body graph for cycles, missing bodies and orphaned outlets. Preserve a lake's
   own spill rule and finite storage.
4. Publish the certified channel and receiver identities to the chunk, distant, preview
   and reservoir paths. Keep search bounded, deterministic across worker counts,
   seam-safe and cancellable. Record reason counts for candidate reroutes and omissions
   so an empty or unusually sparse network cannot pass by construction.

**Exit check.** Inspect cross-sections on flats, valley flanks, at a waterfall and at a
lake inlet and ocean mouth. Compare near terrain, LOD and map view on both shapes. Sweep
fixed world seeds and verify every published reach has a wet route to its actual
receiver. Add fixtures with an awkward saddle, a diagonal raster gap, lake
inflow/outflow, a true terminal basin and a receiver across a seam.

**Implementation.** Torus generator 70 and Sphere generator 71 grade inland
channels from open water back toward the spring. Sphere paths follow their
oriented drainage edges through atlas folds and extend into the ocean. The
channel grade selects cardinal links and can bypass a blocked station on an
adjacent row or column. It cuts the bed and blends the shoulders down into the
channel. A dry saddle can shorten the upstream end of a viable reach.

After terrain and water ownership resolve, a bounded corridor survey follows
face-connected water and downhill falls from each source to its receiver.
Failed routes and their dependent confluences are filtered before chunk, LOD,
preview or reservoir consumers see the reaches. A lake with a certified inlet
keeps its own spill and storage rules. The water budget and the rendered
waterfall use the generated profile.

The generated-world tests check receiver ownership and shared wet faces on both
shapes, including lake inlets and confluences on Torus. The receiver checks
sample the liquid bed before the Ice Grave freezes it.

**Step 4 revision.** Torus generator 76 and Sphere generator 77 anchor springs
at the first point where the downstream grade can meet the terrain. Water
starts one cell deep against the spring bed and the channel widens downstream.
The source check runs on the same sampled terrain as the outlet check.
The survey includes the ravine selectors used by chunk terrain. Springs,
channels and distributaries avoid ravines, cliff relief and volcano summits.
Grade and width follow the surrounding banks. Projection leaves a deep
landmark cut dry when its floor can't support the planned river bed.

## 5. Build real deltas from certified receivers (item 3)

1. Use `delta-desired.png` as the silhouette target. Taper the main reach into several
   narrow, gently divergent channels across the width of the approach. Preserve
   connected bars or inter-channel land where the reference shows separation. Use a
   shallow, irregular alluvial bed and gradually merge it with the coast. Keep a plain
   certified single mouth where the coast cannot support separated distributaries.
2. Resolve each branch against its own contact in the receiver footprint and the actual
   local shoreline. Certify every branch with step 4's wet connection checks. Store
   branch identity and outlet separately and split incoming discharge by verified
   capacity. Tie branch totals to parent supply. A blocked branch should accumulate
   water or divert it through available openings.
3. Replace Torus-only world deltas with a shared topology-aware path. Use a local
   oriented chart through a Sphere fold and canonicalize identities at publication.
   Derive delta labels, preview strokes and LOD from the same certified distributaries.
   Relabel only the occupied fan and mouth regions.

**Exit check.** Compare the same mouth top-down in preview, at distant LOD and in a low
flyover. See the broad approach, distinct channels and exposed land between them, with
every branch entering the standing body. Verify source totals, labels, cache replay and
branch order at a wrapped Torus mouth and a folded Sphere mouth.

**Implementation.** Torus generator 72 and Sphere generator 73 test candidate
fans on top of the certified single-mouth profile. A fan follows the local
coast in the mouth's oriented chart. Each distributary has a shallow grade,
an individual sea contact and a capacity based on its width and depth. A fan
needs at least three distributaries and exposed ground between neighboring
channels. It keeps the original mouth when the final terrain can't support
those conditions.

Torus generator 74 and Sphere generator 75 carry the full trunk width into
the approach, then taper into nearly parallel channels across the mouth.
Shallow bars divide the flow without leaving broad wedges between branches.
Their crests follow the local waterline and can extend onto a shallow shelf.

The cache records branch order, sea contacts and capacities. A capacity-weighted
split assigns the full parent supply to the branches. The authored channels
also supply the detailed terrain, LOD and map geometry. The river budget uses
the certified branch contacts.

## 6. Rate-limit liquid transport and bound the work (item 8)

- Use one declared transport time basis tied to gameplay time. A source cell becomes
  eligible at a fixed period. Sideways water transfers share the outbound allowance.
  Clamp by available volume, shared opening, head and destination capacity. Treat crater
  mouths and standing-body outlets as rate-limited delivery sites sharing their owner's
  available budget. Cooling and phase changes have their own deadlines. An edit may wake
  a site without resetting its spent allowance.
- Keep tuning separate from work limits. Express rates in volume per game second and
  provide their real-time equivalents at 1× when reporting results. Start by measuring
  current one-tile water delivery and using lava's existing 8/16 per game second as the
  cap to compare against. Pick and document explicit water and lava periods and caps
  from the trench, drop and lava breach scenes. Water should visibly progress at normal
  speed, lava should read as slower, and a newly opened narrow face should deliver less
  than a broad one. Keep fractional credits if needed for small openings.
- Schedule due cells and allow settled cells to sleep. Limit unique visits, geometry
  samples, vertical traversal, transfers and publications per update. Route repeated
  wakes through one due record. Retain overdue work fairly across sites. Constrain
  catch-up so it cannot spend future allowance or move a visible front through many
  cells in one render update. Coarse batch arithmetic is appropriate only when the
  receiving route and storage are certified and skipped intermediate steps cannot change
  the outcome.
- Keep the water and lava ledgers separate while sharing scheduling or rate arithmetic
  that has the same contract. Reuse lava's existing due-event and cooling behavior.
  Audit its mouth path, contacts and checkpoint pause. Separate due-time progress from
  graphics FPS. Preserve the allowable cumulative transfer through save/reload, chunk
  eviction, clock pause and accelerated time.

**Exit check.** Assert the sideways allowance for a source with several exits and the available
fill for a downward transfer. Check several mouths competing for one owner. Compare equal
elapsed gameplay time across frame schedules once the work is caught up. With a
saturated budget, check bounded work, backlog fairness, eventual progress, no wake-based
allowance reset and conservation. Run a lava quench/basalt and autosave regression.

**Implementation.** Transport uses one-game-second periods. A full block is
255 units, and normal speed advances 20 game seconds per real second.

| Delivery site | Maximum units per game second | Maximum m³ per real second at 1× |
| --- | ---: | ---: |
| Local water cell, shared across sideways faces | 64 | 5.02 |
| Standing-water side cut or certified outlet | 96 | 7.53 |
| Lava deposit, shared across faces | 8 | 0.63 |
| Crater, shared across mouths | 16 | 1.25 |

The opening, head and receiving capacity can reduce those rates. A local
water drop can transfer up to 255 units to the cell directly below it.
A gameplay update runs at most four local
water sweeps within its cell budget and carries unfinished work forward.
Settled water sleeps until a change wakes it. The water save records the local
flow schedule, and the lava save records crater allowances and cooling deadlines.

## 7. Generate stable river channels and downhill water ramps (item 7)

**Complete.** Generated reaches use reservoir stage projection. Terrain edits
can feed finite local water through verified openings.

1. Check all four horizontal faces of every generated river-water cell against the
   final terrain and wet footprint. A wetted side must be sealed by solid geometry
   or meet neighboring water across the opening. Air may touch an exposed wetted
   face only on a certified downstream link, and the cell directly below that air
   cell must contain water connected to the downstream channel. Check the wetted
   part of each face, including partial blocks and faces above a shallower neighbor.
   Apply the rule at both banks, around bends, across the full wetted width and at
   branch mouths. Resolve downstream orientation and neighbors through
   `SurfaceTopology` at wraps and folds.
2. Solve bed, banks and water surface together within the grading limits from
   step 4. Prefer cutting the channel deeper, then adjust its grade, width or route
   where needed to satisfy the face rule without raising retaining walls. Recheck
   source and outlet connectivity on the final voxels after any change. Omit a reach
   or distributary that still fails certification using step 4's publication rules.
   Validate the placement with step 6's ordinary transport rules. If every cell in
   an intact reach becomes eligible on the same tick, water must stay in the channel
   or enter a certified receiver. Continue the check over subsequent ticks under the
   generated supply. Bank containment must come from the geometry and water levels
   and hold regardless of wake order. A terrain edit or backed-up dam can create a
   real overflow through the resulting openings.
3. Keep level stretches flat and give each graded descent a sloped water surface.
   Use a high edge against upstream water and a low edge that meets the downstream
   waterline. Coordinate adjacent ramps across the channel, including turns and
   seams, so the surface joins without cracks or repeated full-block risers. Include
   the ramp fill and wetted faces in placement, capacity and connectivity checks.
   Where a genuine waterfall is needed, certify a wetted entry immediately below
   the lip's exposed downstream face and a connected fall to the landing. Regrade
   drops that cannot satisfy that entry rule. Use the same channel grade for chunk
   geometry and distant water so the waterline follows the bed at both scales.
**Exit check.** On Sphere and Torus, inspect a level reach, a steep hillside, a
wide bend, a waterfall and a confluence or delta. Reject any exposed wet bank face
or downstream air face without water immediately below it. Wake the full intact
reach on one tick and verify zero transfer onto dry banks or neighboring ground
through subsequent ticks, including under normal upstream supply. With shader
motion disabled, the hillside should show joined downhill ramps, the flat reach
should stay level and the waterfall should reach its landing. Repeat across a chunk
or slab edge, a Torus wrap and a rotated Sphere seam. Breach a bank and close and
reopen the feed to verify that water still responds to real changes. Check waterline
continuity at distance and volume conservation through unload and reload.

**Implementation.** Torus generator 78 and Sphere generator 79 fit the grade
across the rasterized channel width. The final terrain and water survey checks
the banks as well as the path to the receiver. Where a shallow rim needs fill,
the bank can rise up to two blocks. Larger differences constrain the channel's
grade. A route that still fails containment or connectivity is discarded.
The river profile cache carries the adjusted column levels. Nearby chunk water
and distant terrain share corner heights for the downhill surface.

Torus generator 80 and Sphere generator 81 lower the channel to fit the
original ground across its width and at dry banks. The river no longer
builds up low banks to hold its provisional water level. Soil-bearing
banks extend local soil down the exposed face by up to four blocks.
The spring outlet stays rock.

Torus generator 82 and Sphere generator 83 fit flat stretches across the
channel. The lower bank limits the entire width. The survey also looks
up to three tiles out from the channel so that a narrow ridge cannot hold
the water high above a nearby slope. This extra check can lower a section
by up to three blocks. The generator carries the lower level downstream,
then fits ramps where neighboring levels differ by more than one block.
On a sharp bend the ramp can start earlier on the inside bank. This keeps
the river from cutting a deep trench upstream of the turn.

Chunk and distant meshes keep level stretches flat. Only corners shared
by different water levels form ramps. The mesh does not change the stored
water volume. Existing worlds retain their saved terrain and river grades.

The simultaneous activation regression runs the finite-volume solver on an
entire generated reach on each world shape, with spring input and a ledger
reload. Both fixtures kept the water inside the wet footprint.

## 8. Render directional ramps and transfer the available water fill downward

A downward transfer can move the source cell’s full water volume in one
eligible step. The receiving cell must be open and have room. Any excess
stays at the source. Ordinary local water advances one cell at a time at
gameplay cadence. Sideways flow keeps its existing limits.

An excavated drop fed by a river uses the water available in that reach’s
budget. A drop fed by a standing body uses the available volume in that
body. Both respect the source cell’s fill and the destination capacity.
Certified outlets still use their stored routes. Moving water and lava
use their recent lateral transfers to slope the surface within the available
space. A wet face feeding an open drop drives the falling surface. This
includes water dropping directly through an excavated bed and water spilling
sideways over a ledge. The receiving pool fills from the bottom through
ordinary local flow. At partial blocks, the water side follows the open
part of the shared face and meets the actual height of the landing pool.

**Exit check.** Check a full and fractional source, a receiver with limited
space, and a closed or unloaded face. Verify conserved volume and a
one-cell drop at the gameplay cadence. Check a river cut and a cut beneath
a river-fed pool, then check sideways transfer rates.

## 9. Give lava the same visual capabilities (item 10)

1. Use the existing liquid surface output and shared shader code where they serve both
   materials. Make the material explicit at the mesh/shader boundary. Share surface and
   side lighting, directional flow, falling sheets driven by transfer, fog, coverage and
   near-to-far handling. Give lava its own molten palette, emissive response, opacity
   and slower motion. Preserve the link between visible height and molten volume.
2. Extend distant terrain where it currently has only water or a preview lava flag. Use
   the existing crater and deposit data for molten top, edge and fill, with a coarse
   representation for far volcano pools and visible spills. Keep lava out of lake-only
   height correction, water attenuation and any gameplay systems that interpret water
   coverage as a reservoir. Check mixed water/lava scenes and transitions to cooled
   basalt. Use the same chart orientation for flow and shading through Torus wraps and
   Sphere folds.
3. Compile affected shaders with the repository's `shaderc`, check freshly generated
   binaries and rebuild copied assets. Check slopes, waterfalls, still pools, low fill,
   daylight, darkness, fog, seams and LOD overlap. Keep material-driven motion and
   emissive appearance consistent when the camera rebases.

**Implementation.** New worlds use generator 84 on Torus and 85 on Sphere.
The molten footprint follows the carved bowl up to its walls. Existing saves
retain their original generator and crater capacity. World format 5 and the
liquid codecs are unchanged. The recent feed direction is transient and the
simulation keeps its existing transfer rates and cooling deadlines.

Both draw paths use [LiquidLayer](../../src/game/world/hydrology/water_surface.hpp)
and [world_surface.sh](../../shaders/world_surface.sh). Layers −2, −3 and −4
identify still water, displaced river water and local currents. Layers −5 and
−6 identify molten pools and moving lava. Both materials write opaque depth.
Lava retains an emissive component before fog. The shaders scroll periodic
patterns in the canonical chart and blend directions at bends. River corners
share heights and velocity, with displacement pinned at pool joins.

For water sides, tangent X and Y carry distances below the lip and above
the landing in tiles. The vertex programs pass those distances through green
and blue. Red marks the impact edge on the receiving surface. Excavated and
local spills capture both ends of the complete drop across slab boundaries.
The ripples turn over the lip and fade into shorter downward streaks. Lava
uses slower convection and falling bands on active spills.

Distant patches sample generated vents, remaining crater fill and a snapshot
of the highest contiguous deposit in each column. The snapshot represents
the exposed surface only. Detailed chunks resolve internal cavities and
clipped faces. Cooling invalidates old spill columns. Molten coverage
participates in terrain handoff and excludes the mesh from lake height
correction. It adds no water to the reservoir or underwater tests.

**Exit check.** Compare a still pool, shallow advancing front, vertical drop and cooling
edge at detail and distance in both shapes. Lava has the same readable liquid geometry
and flow capability, with a distinct color and lighting response. The water render paths
and basalt conversion pass their existing regressions.

## Completion and handoff

- Run focused cases as each step lands. Extend production-logic fixtures in
  `tests/unit/game/world/` and register them with CTest. Update assertions that encode
  retired bank raising, evenly spaced decorative mouths or removed features to assert
  the new behavior. Use generated-world and save fixtures for end-to-end ownership and
  routing. Build with bounded parallelism and run the gameplay and save suites before
  completion.
- Run the visual route matrix above in both shapes and retain comparison views with
  seed, coordinates, time and LOD. Record transfer/visit limits, CPU and upload costs,
  queues and p95/p99 frame time for still, flowing and edit scenes. Compare against the
  same build settings and hardware from step 0. Check that untouched shores stay idle
  and that high-flow work drains without starving distant active sites.
- Record the final generator and codec versions, save policy, tuned rates and known
  limits in the active handoffs. The authoring baseline used source inspection, the
  supplied references and eight focused tests from the configured build. Those tests
  passed. The pictured issues still need reproducible gameplay fixtures and in-game
  validation during implementation.
