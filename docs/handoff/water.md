# Rivers, lakes, and fluid simulation

For the planned gameplay revision, start with [Liquid gameplay revision](liquid-revision.md). This document records the earlier design, implementation history, and profiling evidence.

Ship rivers and lakes from voxel detail to the far terrain LOD before turning
on fluid simulation. Use a regional water-body graph for standing water,
directed reaches for rivers, and a bounded cell simulation for active water.
All three need to answer the same questions about where water is and how high
it reaches. A change in level must be visible from a distance and must be
queryable in territory that has never been loaded.

Steps 1–3 establish generation and the visual handoff. The first interactive
river release also includes the scoped work in steps 4–5 so players can dam
a river, watch the reach below it recede, remove the dam and see it recover,
or expose a spring and create a new river.

## What the game already does

| Area | Current behavior and consequence |
| --- | --- |
| World map | A regional priority flood records candidate basins, catchments and outlet elevations. The preview uses refined lake coverage. River polylines start at eligible headwaters and supply candidate routes and sampled bed elevations. |
| Chunk generation | `TerrainSampler` supplies ground, soils and a generated water surface to `LocationGenerator`. The sea surface is Y=385. Inland lakes have their own spill-capped levels and face-connected footprints. Earlier generator versions retain the original sea fill. |
| Detailed rendering | Water tops follow voxel fill when the tile above is known and empty. The higher neighbor draws the exposed strip between unequal levels. River drops can extend over the rock below the lip. |
| Distant rendering | Stepped and smooth patches use the same water query, including terrain edit summaries. Smooth patches clip water to sampled wet coverage and the patch triangles. Water bounds and slab readiness drive the proxy handoff. Camera submersion uses a loaded tile when available and the shared surface otherwise. |
| Save and edits | `RIVR` stores the candidate polylines. The saved generator version selects the terrain-edit baseline. `water.dat` stores runtime volumes, river holds and local credits. Chunk v5 reprojects water owned by that ledger when a slab loads. |

New worlds range from 128 to 6128 regions per side, with a maximum 2:1
aspect ratio. Each region contains 128 × 128 horizontal tiles, for up to
784,384 tiles per side. Voxel chunks are 16³ and stream around the character.
Regional generation batches independent rows across workers. The map preview
stores regional water coverage and builds geometry for the visible area at the
current zoom. Water coordinates follow `WorldWrap` on both horizontal axes.
Saves from before generator 31 retain a bounded Z axis.
The width aligns with the 16-region distant terrain roots, so water and
terrain can wrap together within the LOD view-distance constraint.

## How water behaves in play

A generated lake or sea rests about one eighth of a block below its
upper tile edge. Deep water and shore tiles share the same elevation.
The cut receiving water at that elevation uses the same fractional
head. Water vertices carry depth in their color alpha so shallow banks
can read differently from the channel center. Detailed river tops average
neighboring heights within the same reach on gentle grades. A sharp drop
keeps its lip. A traveling surface ripple moves river vertices by less
than a tenth of a block. Adjacent local surface cells share corner heights,
including shallow films with different fill levels. The tile inspector reports the instantaneous surface fill. River intakes
sample the ripple at each fixed step, while storage tracks the mean stage. Water flowing over a dug ledge can draw a sheet down to
the first ledge or tailwater visible to the chunk mesher.

Lakes with river inlets receive their river delivery. From world format 4,
an isolated lake keeps its drawdown until an explicit input supplies water.
Pools created by players keep their collected volume when the supply is cut.

Opening a surface bank beside standing water can connect it to a valley.
The survey follows connected ground downhill, records the route, and
measures how much the destination can hold at each elevation. A full open
mouth with a full block of head over its sill delivers up to one block per
game second. A partial-block opening, or a source surface close to the
sill, scales that rate down, and the sub-unit remainder is kept between
steps so fast-forward and one-second ticks agree. The same accepted amount
is debited from the source and credited to the receiver in one operation.
Separate cuts that reach the same pool take from the same finite store in
turn. Closing the gate or blocking the saved route stops its transfer. The
water already delivered stays in the pool.

The sea is a boundary condition: a cut fed by the sea keeps the sea at its
generated level and records the delivered volume as an explicit input. A
finite lake debits its own store, and a receiving pond stops when the two
water levels meet. Water along a certified feeding route is a visual
projection of this delivery and owns no additional volume. Existing local
water inside a newly surveyed pool joins its store. If the pond reaches a
surveyed lip above a river, surplus flows over that lip into the reach.
Plugging the spill path stops transfer once the pond is full. The sea no
longer pays for disposal into unverified surface runoff.

Basin surveys are resumable. The walker keeps the inlet, the fall route,
the admitted columns and the sample cache between updates, so a large
depression is admitted in bounded sections instead of one frame's flood
fill. Each update resolves at most 2,048 fresh floor samples across at most
four mouths, with a 32,768-sample cap per basin. A column whose path rises
over a saddle is admitted with that sill; it takes storage only once the
level reaches it. A wall above the head admits no column behind it. An
unknown frontier, another water body or an exhausted budget leaves the
basin uncertified and accepts no transfer. The source keeps its finite water
upstream. A player plug or recut clears the affected frontier and bumps the
terrain revision, so cached samples taken before the edit are discarded.
A newly published slab also drops surveys whose sampled footprint it
overlaps. The initial gravity trace is capped at 8,192 loaded cells per
update. The converted survey retains the old synchronous 8,192-sample
entry point for dam certification.

Local flow visits at most 512 active cells every fourth simulation step and
at most 65,536 cells per update. A drain moves at most 8,192 cells per update,
so a fast-forward cannot spend an unbounded amount of the frame in one cut.
The budget graph is
fast-forwarded to the current clock once per frame when only local water is
active; one bounded sweep then moves the local cells. A thin film that found
nowhere to go is parked until its evaporation deadline instead of being
revisited by every one-second catch-up step. Settled water wakes on a
neighboring transfer, terrain edit, or newly resident slab. An open tile
above an unfed film below 20 units lets it dry after 300 game seconds. An
arriving transfer restarts the timer. An old save gets a fresh grace period
when it loads. Underground air can dry a film too. The evaporation debit is
recorded in the ledger.
Mesh workers share unchanged rows of local water between snapshots, so
a transfer copies only rows it touches. A loaded save can hold thousands of
thin local cells on one sheet; restoring them activates the solver, and a
large clock jump used to call the 512-cell sweep for every catch-up second.
The graph now fast-forwards once, then one local sweep runs per update, and
unfed films park until their evaporation deadline. The capture
`01122026.tracy` measured water flow at 69.6 ms mean and 1.78 s peak over a
2,805-cell spill; the saved ledger reproduced a mean 512-cell sweep of about
3.3 ms, so the old per-step catch-up multiplied that cost by the remaining
seconds. New sub-zones `Chunks/Water topology`, `Water channel survey`,
`Water budget`, `Water reconcile` and `Water local flow` separate those
phases in later captures. A second capture, `01122026-v2.tracy`, showed the
same marsh save at 2 fps: 1,695 local cells were being fed from three
generated marsh pockets. `findShoreIntakes` treated an untouched natural
bank as an excavated passage, so every streamed shoreline slab restarted
the drain. Intakes now require the target cell to carry a player edit, and
generator 35 adds a closed rim around swamp and marsh pockets. Shore
discovery was then moved out of the streaming path entirely: a slab becoming
ready no longer scans its shoreline. Only the recorded player edits re-arm a
cut when their surface loads, so travel, camp returns and meshing an
untouched bank cannot start a transfer. Old landform saves keep their banks
but stop growing the leak.

Partial solids share their cell with liquid in new worlds. A local cell's
fill is absolute volume (255 units per cubic metre); the shared geometry
supplies the free volume below a head, the bottom run's sealed ceiling and
the opening on each face. Flow compares water levels, checks the shared
opening and refuses a fully closed face. Generated natural ramps on wet
ground use the same cell from generator 34: the detailed fill derives the
liquid head from the shared waterline and clips it to the ramp's free
volume, while reservoir reconciliation and distant queries preserve that
surface cell instead of treating it as air. Generator 37 also admits the
shoreline ring whose free volume sits in the same cell as a ramp: lake and
sea masks no longer stop one cell short of the waterline, while a whole cube
at that level still owns no water, so cover, trees and ice stay dry. Older
worlds keep the previous whole-cell wet barrier and do not cut ramps into wet
ground. Old ledgers keep
the whole-cell barrier rule through the `RSVR` v10 migration flag, and a
player-placed
partial solid remains a barrier until it carries a local credit. The near
water mesh clips its top and sides to the open space. The distant surface
query converts local credits in saved edited partial cells to head using
their saved shape or pieces. V1 still models the bottom-connected run of
each cell. Water entering a sealed upper pocket from the side is deferred.

## Shared data and ownership

- Define one CPU sampling interface over immutable hydrology snapshots.
  A surface query returns final ground, wet footprint at the requested
  coordinate, surface height, liquid kind, body or reach identity, and flow
  direction where applicable. Distinguish the top solid tile Y from the
  geometric ground surface at Y+1. Start with water surfaces at integer
  boundary heights and fill tiles strictly below them and above solid ground.
  Leave room for fractional surfaces when finite-volume cells arrive.
- Keep generated hydrology and runtime changes distinct. Generated data
  includes region membership, candidate flood extents, channel geometry and
  baseline terrain. Runtime state owns standing body storage, confirmed
  connectivity edits, and sparse local fluid overrides. On-demand queries
  apply saved terrain and hydrology overrides and work without voxel
  streaming. Loaded chunks project that same state into voxel cells. Use
  loaded voxels for exact water contact and underground cavities when present.
- Give standing bodies stable saved IDs and elevation-to-storage curves.
  Generated oasis and wetland pockets use IDs from `0x40000000`, below
  runtime edited pools and disjoint from sea, lake, reach and seed-derived
  lake IDs. Their analytic footprint, bed and spill level are owned by the
  same landform field used by terrain sampling, so the reservoir ledger can
  lower and reconnect them without a separate survey cache. Generator-38
  swamp and marsh pools are the exception: they are plain tile water with no
  body, shared level or rain input. Breaking a bank adopts the connected
  puddle into local finite-volume cells, where it spills and its thin films
  evaporate; freezing adopts the puddle quietly so surface ice can debit and
  thaw it back without losing the tile water. The loader drops old wetland body
  stores and the channels that referenced them.
  A region mask is a search index. Admission beneath a surface requires a
  connected wet footprint at that elevation. Dry depressions behind ridges
  and air under overhangs need separate connectivity evidence. Directed
  river reaches have their own bed, downstream surface profile and outlet.
  River direction and rendered speed can come from the reach before a
  cellular solver exists.
- Include spring outlets, confluences, spill points, and receiving basins
  in the graph. Springs are sources. Reaches carry water from those sources
  to sinks such as lakes and seas. A reach can receive water from upstream
  and supply downstream reaches. Keep that routing usable while the
  intervening terrain is unloaded.
- Build workers from captured inputs. Track the hydrology revisions each
  result sampled alongside terrain edits and chunk identity. Reject outdated
  publication and use the existing owner thread for chunk state and GPU
  uploads. Index affected resident chunks, LOD patches and query records by
  footprint or body. A global change should cost work proportional to the
  affected resident data and changed summaries.

## 1. Make the existing sea agree across all LODs

Route today's sea through the shared sampler first. Keep its current height
and appearance for this step. Feed the sample to `TerrainSampler` column
inputs, `LocationGenerator::isAirChunk`, `SurfaceSampler`, and detailed
meshing. Provide a matching halo sample where meshing already permits a
missing-neighbor fallback, including the slab above a water top. Use actual
water bounds in culling and surface-band readiness. Look at light-volume
readiness as part of the handover.

Replace smooth LOD's unconditional sea-plane clip with water geometry
clipped to the sampled wet footprint and actual patch terrain triangles.
For the sea this can still be a flat plane. For later stages, treat geometry
as a distinct CPU output so water-only updates can replace it independently.
Water now blends over opaque ground in a separate pass and writes depth
for subsequent weather and glare. Lava shares the pass with full opacity.
The top face stores depth in alpha, ocean membership in blue (zero for
sea) and waterfall churn in red. Both terrain meshes derive the depth of
generated water from the bed even when the surface and bed occupy
different chunks. A flooded ramp shares the water above it without an
internal horizontal face. Only a dry opening needs a closing underside.
River flow follows the velocity stored at each corner.

The sky and world shaders compare the height of each ray at the near
plane to the local surface. The camera passes two plus the immersion
depth divided by the near distance, with zero as the minimum. Two
places a level camera at the waterline. Values above four retain the
depth needed to see through the surface from below. Upward rays leave
the water at the local surface height. The sky and distant landscape
fade into the same haze near the horizon. At a river the camera samples
the four animated corner heights along the same diagonal as the mesh.
Wave vertices around the near clip plane follow this local level and
blend back to independent displacement over the next two tiles. Fog uses
the displaced vertex position.

Molten liquid contributes warm voxel light within 4.5 tiles. Each loaded
two-by-two-by-two group contributes at most one source, selected from
its highest lava cells. A liquid update refreshes the lighting snapshot
so the glow follows a spill and clears as it cools. A falling sheet
connects successive vertical deposits. At ledges the mesh traces the
open column down to a lava landing up to 16 tiles below. Solid obstacles,
other liquids and unknown cells interrupt the trace. The cap and sides
join the upper current to the falling sheet. The shader scrolls bands
downhill across the tread and vertically down the exposed front.
The deposits keep the connection visible between transfers.
Connected trickles have a minimum visible depth of a tenth of a tile.
Small parcels passing over the edge or midway down a drop share the
spill geometry. These adjustments leave the stored liquid unchanged.

Share sampling at patch edges, use the same shifted X image as
the terrain, and drive any water edge joins by the actual water silhouette.
Build ground joins with ground heights. Check shadow submission with water
separated so terrain and structure shadow casters stay correct.

Reuse `DetailCoverage` hysteresis and the current/drawable distinction, with
water ownership tracked independently where necessary. Suppress the proxy
only over the footprint covered by drawable detail. Water above a terrain
surface band or visible from a high camera
still needs a proxy until its detailed slab is drawable. On unload restore
the current proxy before dropping its detailed replacement. Keep the last
complete presentation while new meshes upload. For changing levels, publish
both sides of affected handoff edges from the same revision before
switching the visible edge. Bound this coordination to visible neighbors.
Install level changes in simulation immediately and accept a controlled
visual delay while replacements build.

Replace the global sea-height assumption in `u_world_water` depth lighting
with per-surface or spatial water information through the relevant shader
paths. Keep eye submersion distinct from water lighting, sampling actual
fluid height in a loaded cell and querying the same surface used by the
proxy otherwise. Feed the shared surface to sky opacity, generated sky
estimates and edit comparisons. Ground cover and flora placement should
query whether the land is submerged once lakes and rivers can sit above sea
level.

**Acceptance.** Extend the existing `lod_surface_matches_chunks`,
`lod_water_and_bounds`, `lod_loaded_water_mesh` and handoff cases in
`tests/unit/game/world/lod_tests.cpp`. Use a stepped shore spanning chunks,
a water surface exactly on a slab boundary, camera movement across the
X seam and delayed uploads. Check top heights, shoreline coverage, bounds,
and a single visible owner during upload, remesh and eviction. Compare
submersion just above and below the same surface with and without a chunk.

## 2. Generate standing basins and static lakes

Build region-scale connected components and a watershed or priority-flood
pass from generated heights. Record basin catchments, candidate shore
regions, outlets and sill heights. Refine ambiguous boundaries and sills
against actual sampled and carved terrain where needed, with a bounded
cache and conservative connectivity when a connection is uncertain. Match
face-connected gameplay water at narrow passages. A diagonal region contact
and the existing lake size heuristic are insufficient evidence for an
open passage. Give inland lakes a generated storage or level capped by the
spill elevation. Keep the map lake tag as a presentation hint and update
the preview with generated hydrology as the plan matures.

Generate river basins and their baseline beds once at world creation.
Lazy sampling can reconstruct that baseline as chunks and LOD patches are
built. Runtime edits can redirect flow and change which areas are wet.
The simulation does not erode beds or regenerate basins.

Start with a section version for the generated hydrology or a versioned,
deterministic derivation from saved world inputs. Bump
`WorldMeta::GeneratorVersion` when generated chunks change and key the
terrain edit baseline to the saved generator version. Older maps can derive
candidate basins from saved regions and river paths. Keep old worlds on
legacy terrain and standing-water rules until a migration can preserve
saved terrain and water edits. Avoid silently carving a channel through
a player build or producing two terrain baselines at the frontier of
explored territory.

**Acceptance.** Use a synthetic map with two depressions at different
elevations, a low sill, a diagonal-only touch, a dry bowl below sea level,
and a coast across X wrap. Assert stable IDs, expected spill heights and
dry cells, and matching lake surface in an unloaded sampler and a newly
generated chunk. Include a lake whose top is above the old air-chunk cutoff.

Generator version 14 derives the standing-water baseline from the saved
region heights, terrain features, seeds, and river paths in `world_map.dat`.
New saves also write `river_profiles.dat` with the derived reaches, channel
spans, and inlet tiles. Load checks its map fingerprint, generator version,
and records before rebuilding the spatial index. Saves with an absent or
invalid cache derive those profiles from their world map. Earlier saves continue to use the original sea fill for new chunks and edit
comparisons. Lake IDs come from the canonical seed region. The map preview
colors regions at least half covered by refined lake tiles; one-eighth
coverage is enough for the LAKE label. This gives a regional outline
rather than a tile-by-tile shoreline. The tile sampler gates
water on face-connected paths over the generated ground. From generator 43 a
candidate basin whose seed region is hot and dry is dropped unless a rare
deterministic roll admits it, and a lake flood that reaches a refused hot,
dry region treats it as a spill boundary. Most deserts therefore carry no
lake at all; an admitted desert lake remains an ordinary surveyed basin.
Older worlds keep their generated lakes.

The sea pass certifies region-center paths to open Z edges and checks mixed
shorelines within a three-by-three region window. Lake refinement searches
reachable tiles up to the regional spill height. A verified lower exit
lowers that cap. A search that reaches its 24-region budget keeps the lower
levels it fully checked. Shared shore regions are partitioned by proximity to
the candidate basins, and wet masks are held in a bounded shared cache.
Independent lake surveys run in parallel, with results reused by river
derivation and the preview. Ocean connectivity can traverse a region with
fully submerged ground through its perimeter, including below-sea terrain
that was classified as inland on the regional map.

Footprint surveys are shared through a byte-budgeted cache keyed by body or
by region and sea level; ocean surveys are a few KiB per region and lake
surveys can approach a MiB, so the budget is by bytes with a large entry cap
rather than a single count. Each miss looks its key up under the cache lock,
publishes a shared future, and runs the survey outside every lock, so
concurrent chunk, terrain LOD and gameplay queries join one result instead of
repeating it. The ocean connectivity memo behind those surveys is sharded by
region and carries its own sea level per shard: a survey copies the shard's
known wet and dry tiles once, samples terrain for thousands of tiles without
holding any lock, and merges back once per region. A proven wet path wins
over a dry verdict, so concurrent surveys agree without being ordered. Before
that sharding one global mutex covered the whole tile-level flood fill, and
six concurrent terrain-LOD jobs took as long as one.

Distant roots first draw terrain and certified open sea. The manager later
refines any root still on screen in a single background slot while smaller
patches load. Smooth meshes use up to eight water subdivisions per terrain
cell, and stepped meshes keep tile-wide shorelines.
The same footprints feed new slabs, terrain-edit comparisons, sky estimates,
vegetation and terrain LOD. River beds record the sampled elevation along
the saved paths and their receiving catchments. Channel shaping and river
surfaces begin in Step 3.

CTest covers the regional and sampled sills, a dry sub-sea bowl, the
wrapped coast, a diagonal-only contact, and agreement between an unloaded
query, a newly generated water-only slab and both terrain LOD mesh paths
after save and reload.

## 3. Carve rivers and render flow at every distance

Generated rivers begin at aquifer-bearing rock exposed to the surface.
Use mapped aquifer sites so the origin is reproducible and can be found
through terrain edits later. Existing preview paths are routing candidates.
Anchor each accepted headwater to a spring site. Rock supplies water as a
game rule. Leave aquifer storage, depletion, recharge and pressure-dependent
discharge out of the model. The graph needs only a bounded amount of water
per simulation step from each open spring site for volume accounting.
Snowmelt is outside the planned river source model.

Index wrapped river segments by region including channel width in the index
bounds. Convert preview coordinates once against the terrain sampling
convention. Build connected reaches with deterministic confluences,
deduplicated paths, a descending profile, and explicit outlets into lakes
or the sea. Define how a reach ends at a closed basin or a plateau. Refine
the bed and banks from terrain samples, then apply the same carve before
soils, vegetation placement, terrain edit baselines and both terrain mesh
paths. Give each generated reach a water surface profile and a bed profile
so the sampler can report depth at a column. Depth is the water surface
height minus the geometric bed height. Vary it along and across the reach,
from one block of water in shallow channels to a proposed maximum of
32 metres (32 blocks) in deep channels. Keep this depth cap distinct from
the maximum terrain cut, which measures how far the bed is lowered from
the original terrain. Use caps on width, cut depth, and profile adjustments.
A preview route that cannot be carved within those limits needs repair or
an explicit termination.

### Waterfalls

Give generated rivers an explicit waterfall feature. Where a reach crosses
steep terrain, use the sampled slope and available elevation drop to select
candidate falls, including reaches that cross region boundaries. During
world creation, the river carve can concentrate a gradual descent into a
near-vertical drop for a more dramatic silhouette. Shape a stable upstream
lip, a steep face, and a downstream landing channel or pool. Preserve the
reach's total elevation drop and outlet connection. Keep selection
deterministic and budget the height and width of the fall and the extent of
terrain reshaping. Tune how often these falls occur and how steep a reach
must be through visual playtests. The waterfall's drop height is separate
from the depth of the water in the channel.

Store the lip, landing, width, and drop with the reach. Use that geometry
to continue the flowing water surface down the face and into the landing.
Preserve significant falls in coarse LOD even where terrain sampling would
smooth away the cliff or miss the narrow channel. Include the full drop in
mesh bounds and share endpoints across chunk and patch edges. Carry flow
animation down the face and into the downstream channel. Foam and spray
can be added near the landing after the silhouette and handoff work.

During play, water can fall over an existing ledge, a player-dug drop, or
a player-built wall. Use the same rendering path for those falls. Feed the landing
through the existing flow or reach transfer so water crosses the drop
once and keeps moving downstream. Generated cliff shaping is a
world-creation rule. A runtime waterfall follows the existing terrain.

At voxel detail draw tops and exposed drop faces. At spacing 1 derive the
same geometry from the terrain and water samplers. At coarser spacing use
a reach ribbon clipped to the shared channel footprint and tessellated at
patch boundaries. A narrow river can cross a coarse cell without touching
any of its terrain sample points. Use the segment index to retain that reach
and preserve its connections, and verify that coarse terrain does not bury
its surface. Refine the terrain locally around the channel or use a
channel-aware coarse mesh where the silhouette requires it. Lakes and
oceans can use clipped polygons or a patch-local wet mask, with resolution
driven by shoreline complexity and a bounded patch budget. Clip overlaps at
confluences and mouths. Preserve the same world-space flow direction and
animation phase across LODs and wrapping copies. Animate normals or color
along the reach to convey downstream flow. Gameplay current can use the
same direction with a separate strength curve when movement supports it.

**Acceptance.** Use a river narrower than the far grid spacing, a
confluence, a waterfall, and a mouth crossing a patch or wrap seam. Check
continuous coverage, surface levels, direction, exposed faces, and bounds
in CPU meshes. Use a steep slope spanning two regions that the generator
reshapes into a single drop. Check that chunk and patch build order leave
the same lip and landing, that coarse LOD retains the drop, and that the
landing feeds the downstream reach. Include one-block shallows and a
32-block channel. Check that the sampler, detailed cells and LOD geometry
agree on bed and surface heights at the handoff. Extend the opt-in
`lod_render_smoke` fixture for a short
shore-to-river flyover at each terrain preset. Check for disappearing water,
double surfaces, drowned banks, popping during upload, and underwater fog.
This is the visual gate before live levels and simulation.

Generator version 15 derives the river graph from the saved paths and
terrain seeds. Paths are processed longest first, with saved order breaking
ties. A route joins an established reach where its centerline meets it and
ends at the first verified lake or sea footprint it can reach. A closed
route ends in a level channel pool. A route that exceeds the carve limits or
would need to climb into its receiver terminates at the last valid column.
Version 14 saves keep their standing basins and original terrain.

Each accepted headwater maps a spring to its exposed rock tile. Reach spans
carry a water level, bed depth, and direction, with banks indexed in wrapped
region and 16-tile buckets. The profile limits river depth to 32 tiles and
rock cuts to 96 tiles. Generated waterfalls concentrate an existing descent
of 8 to 32 tiles within a 32-tile profile window. The lower water level
defines the bottom of the visible sheet, which can extend over the exposed
cliff below the lip's channel bed. The voxel and adaptive distant meshes
use the same tile footprint and flow animation. Distant terrain subdivides
around the indexed channel, including in fallback patches.

Generator version 16 rounds river turns, adds seeded bends and width
variation, and leaves shallow shelves at the channel edges. A reach keeps
at most one waterfall. The waterfall needs a natural drop of at least
18 blocks over eight sampled stations. Other declines are graded upstream.
Version 15 saves continue to use their original river beds and waterfalls.

Initial smooth patches use a sampled coastal proxy and reuse already
surveyed lake footprints. The proxy can temporarily fill a low coastal
pocket while its exact connectivity is pending. A separate low-priority
job replaces the water mesh and depth map without rebuilding the ground.
Outlet lakes keep their exact masks within a bounded memory budget. At
coarse spacing the terrain uses fewer subdivisions along channels, while
merged water quads preserve narrow streams and significant drop faces.

Generator version 17 closes exposed dry sides of generated river
columns with solid banks up to the local waterline. Downstream channels
and verified standing receivers remain open. The carve also fills deep
holes under a reach to keep the water depth within its channel limit.
These checks operate on the baseline before chunk generation or LOD
sampling, including at chunk and wrap edges. Existing worlds retain their
saved generator's terrain.

Generator version 18 uses local soil and sand on riverbeds and banks.
Soil depth follows the terrain grade before the river cut, and submerged
sediment has no vegetation or topsoil. Springs still emerge from rock.
Chunks and terrain LODs use the same sediment layers.

Generator version 19 follows saved river routes through surveyed lakes.
The inlet ends at the lake and an outgoing reach starts at the last wet
tile on the far shore. Each lake can supply one generated outlet. The
outlet starts at the lake's water level and must reach a downstream body
or channel within the existing cut and grade limits. A lake-fed reach
draws from the lake and has no spring source.

Generator version 20 checks low coastal basins for face-connected paths
to surveyed seawater. A connected basin fills to sea level across region
boundaries, and the same footprint supplies chunks and terrain LODs.
The survey uses the natural terrain before river cuts.

Generator version 21 allows a map region to contain both a coastal shelf
and an inland lake. Seawater follows submerged faces across the region
border. The lake keeps its own level up to the point where it can spill
into the surveyed sea.

Generator version 23 also corrects the coastal projection in existing
coastal saves. A coarse region mask only narrows the search: seawater
must have a face-connected path to a certified ocean source or the map
edge, with no fixed region radius. Chunks and distant terrain use the
same masks. Enclosed low ground stays separate, and persisted river and
reservoir IDs do not change.

Generator version 42 forks a sea-bound reach marked as a delta. Four to seven
shallow, widened distributary spans leave a fork inland of the last land
region, fan across a low alluvial plain and join the sea. Their levels follow
seaward distance from the fork, so branches and trunk share one falling
surface and reach sea level at the shoreline; the trunk is clamped to that
surface inside the fan and through its seaward mouth margin, so a stretch of
reach just offshore cannot stay at the old river level and show a vertical
water wall. Every channel in a fan region uses the shallow distributary depth,
and carving fills a deep inherited bed or natural pocket to that profile
instead of leaving it to fill as a standing water column. The bank between
branches is at least one block above the integer waterline. The branches are
ordinary spans of the parent reach,
so `riverAt`, detailed fill, distant queries, edits and the reservoir ledger
all see them. `landforms::relabelDeltas` moves the map label to the regions
that actually own a fan. The fan records are saved with the river-profile
cache. [Liquid revision v2](liquid-revision-v2.md) retires the dedicated
floodplain feature.

The spring record supplies a bounded per-step input for the fluid solver.
Water introduced by edits can render exposed faces. Opening new aquifer
outlets, redirecting flow, and transferring water over runtime drops
depend on the fluid solver in steps 4–5.

See [the river flyover](../../tests/README.md#device-targets-gpu-and-display)
for the graphics acceptance check and the CPU patch benchmark.

## 4. Drain and refill standing bodies with lazy reconciliation

Store the body volume in wide fixed-point units sized for large maps and
convert it to a level through an elevation-to-storage curve built from
connected area by height. A fixed surface area can serve as a constant-area
fixture. Budget approximation error in production curves, especially near
shallow beaches. Track stored quantity even when its visible level has yet
to move a whole tile. Expose a signed volume transfer operation to both
gameplay and tests. Charge an external removal once. A transfer into a
cavern or isolated pocket debits the reservoir and credits the receiving
local cells in the same operation. Treat explicit weather input, disposal,
or evaporation as recorded sources and sinks.

Credit river deliveries to their receiving bodies. A dam stops delivery
below its wall; the reach above stays at its natural generated level and
does not rise or pool. Closing an inlet lowers the receiving body's level
when its losses exceed the remaining inflow. Model a simple background loss in the basin budget
so this can happen before weather exists. Use the storage curve to make
the same missing inflow matter sooner in a lake or small inland sea than
in an open ocean. If the overflow reaches the original basin again, its
inflow recovers and the effect can be temporary.

Save the runtime body state and versioned chunk water provenance. A body
revision is enough for scheduling, while reconciliation needs to know
which cells are generated reservoir water, which are locally stored, and
which are isolated or deliberately edited. Prefer a sparse chunk side
record or reconstruction from the generated baseline plus saved overrides.
Use one reconciliation path for newly generated, restored and affected
ready chunks. Apply rising and falling levels to eligible connected
cells, preserving solids and independent liquids. Check solid edits and
structure stamping before committing changed water. Refresh affected light,
surface bands, proxy meshes, neighbors, culling and camera queries through
one water change path. Do not turn projected reservoir changes into
terrain edits or count projection as a volume transfer.

Tie chunk metadata and the authoritative reservoir ledger to a recoverable
save generation or an idempotent transaction record. Restore the ledger
before reconciling saved chunks. A crash or retry between saves must be
safe in either write order. Use existing versioned save sections and
define how legacy chunks with ambiguous liquid provenance are preserved.

**Acceptance.** Run a small synthetic ocean through the real transfer
operation in CTest using two already generated shore chunks, a saved and
evicted chunk, and a never-generated chunk. Drain enough to cross two
known height thresholds directly through the API, with multiple small
withdrawals crossing the first threshold, then refill. Check the ledger,
changed wet footprint, detailed and coarse mesh heights, and the saved
and new chunk results. Include a newer revision arriving during a job,
a deliberately dry isolated edit, and restart between saves. Assert that
no distant chunks are streamed for this test. No manual ocean-draining
playthrough is needed.

Standing bodies use 255 integer units per block. An owner-thread transfer
returns the accepted signed amount and records its source or sink. A
transfer to a confirmed isolated cell commits the reservoir debit and the
cell credit in the same ledger. The visible top is rounded in sixteenths
of a block and is shared by shallows and deep water in the same body.
Natural rivers follow the downstream grade without lowering their surface
over shallow banks. Riffles still move downstream in both detail and LOD.
Refills stop at the generated waterline, which is the surveyed spill level
for lakes.

Lake curves use the surveyed tile floors and the lowest face-connected path
to the basin seed. The ocean uses weighted region depths in the interior
and a 32-tile sampling grid in surveyed coastal regions. This keeps first-use
cost proportional to region count. The shoreline query checks a bounded
tile survey at the current level. Deep drawdowns can leave a connection
outside the survey unverified. The resulting ocean curve approximates shelf
and beach volume, especially in narrow coastal pockets.

The river budget advances in game seconds. Generated springs feed the reach
graph, confluences combine deliveries, and a full through-lake passes its
surplus to its generated outlet. Background losses match normal delivery
at terminal bodies and use half of normal delivery at lakes with an outlet.
Gameplay can report a reduced delivery rate or supply a confirmed alternate
outlet. Withheld water stays on the reach until it has an open outlet.
Step 5 supplies detection of edited channels, dam walls and the downstream
recession and recovery front.

The versioned `RSVR` section in `water.dat` is the authoritative record of
body storage, the budget step, reach holds, and local credits. The atomic
file replacement commits both sides of a diversion together. Chunk v5
records reservoir eligibility and omits projected water from the saved tile
palette. Older saves sometimes stored the first pool height as independent
water on excavated land. In chunks that support projection, the current
pool waterline replaces those stale values inside the pool's wet volume
when the chunk loads. Water outside that volume keeps its ownership.
Chunk v1–v4 liquids and deliberately dry gaps retain their saved
state as their original ownership is ambiguous. Version 3 terrain edit
summaries carry the cap where a solid or deliberately dry voxel truncates a
projected column. A chunk published after a worker finishes uses the latest
ledger, and changes invalidate intersecting LOD and lighting work.

## 5. Add local finite-volume flow and edited connections

Locally credited cells fall through loaded air to the first available
landing in one sweep, including after loading an older save. On a flat,
they look up to three tiles
for the closest reachable drop and favor its first face; without a drop
they level across faces. This bounded solver requires verified empty or
locally owned cells. Unknown cave boundaries still freeze. Placing a
block into locally owned water is rejected, preserving its volume.

Digging below or beside sea or lake water debits that body to fill the
opening. A short, verified lake compartment beside an open cut takes
ownership of the water already inside it. The survey checks wet voxel
faces to the bed and waterline instead of assuming a wall on the surface
seals the lake. The detached footprint does not refill from the old
lake's projection, even when dry or reloaded. The cut stops draining
when its source falls to the outlet sill or when it has no confirmed
room downstream. Unknown or larger enclosures are not certified. An edit
or a newly loaded slab can reconnect a compartment through an open face
at its lowest floor directly beside its parent lake. The compartment's
remaining volume returns to the lake, which can then feed the cut at the
lake's water level. An opening above the floor may still trap water below
its sill.

A loaded downhill path from a lake cut to a lower body or river can
become a persistent channel. Each mouth delivers up to one block of water
per game second, debited from the source. A finite inland lake or pond
whose cut reaches broad, lower open terrain now fills the receiving hollow
through local cells and keeps what it transfers; it is not dismissed as
surface runoff. Only the sea is a boundary source with a surveyed
downstream bowl, so a coastal cut fills a pond while the sea stays at its
generated level. A raised outlet leaves the water below its sill in place.
Plugging a cell on the certified path invalidates it, including after a
reload. Uncertified paths still use local flow. River cuts spend the
reach's delivery, which can renew from an open spring.

A river cut can still feed local cells, but a surface breach
into a verified valley enters the reach budget directly. The survey
finds a downhill landing, then bounds the connected basin at the inlet
waterline. It uses generated heights and saved terrain edits, including
grounded walls, without requesting chunks. An unknown frontier, another
water body, or an exhausted survey budget falls back to local flow.
While the new lake is filling, the breach takes about half of the reach's
incoming flow and the original channel becomes shallower downstream.
On a graded river the inlet waterline is halfway up the top tile. The
inlet terrace keeps that level while the loss of depth builds gradually
downstream. Where the river meets a lake, the lake supports the mouth up
to the river's natural grade. A full terminal valley stops taking net
flow, and plugging the breach leaves the collected water in place.

Water in a dug cell can also enter the valley through an open side face.
The same per-second flow and opening limits apply as between local cells.
Water spreads across the valley's connected area, and the transfer stops
when the surfaces meet. Pools covering up to one chunk's worth of columns
show the same height increments as individual water cells.

A second channel can return water from the valley to the same river.
Only the net diversion lowers the downstream river. The return rate
depends on the opening and the water depth above its sill, including
any water already standing in the return mouth. A lower, open return can
therefore keep the valley below the inlet level even after downstream
flow recovers. Drainage uses the stored volume within the current layer.
Rounding the visible surface for meshing does not increase the pressure.

A short dam is certified when a bounded search of the generated channel
finds wet approaches on both sides but the edited voxels block every
face-connected route between them. This includes staggered walls and leaks
beneath a wall in a deep channel. Near the headwater the open spring
itself is enough to establish the upstream approach. The saved
certificate records which nearby columns can actually be reached from
upstream, so an irregular wall does not leave water on the wrong side of
a straight cut. A survey can use saved wall blocks in unloaded slabs. The
saved certificate stays active when the wall unloads.

Closing a dam stops the river at the wall. The upstream water keeps its
natural generated level; it does not rise, fill a pool or spill over the
wall. The reach below the wall dries out from the wall downstream over
up to three quarters of a game day, using the same recession front as a
blocked spring: each downstream column retains its water until the front
arrives, then loses depth over six in-game hours. Delivery to lakes, seas
and confluences below the wall stops with it. Tributaries joining below
the wall keep supplying their downstream section. At a lake outlet, water
cut off from the parent lake becomes finite local water. A second survey
of the same wall keeps the existing drawdown clock. A gap through a
partial wall still passes its share of flow.

Removing the dam starts a recovery front at the wall. The reach gradually
reappears downstream and delivery ramps back up as if a spring reopened.
Changes to the wall, floor or nearby spring trigger another survey.

Plugging a generated spring cuts its graph input; it does not remove
the water already in the channel. The river recedes from the spring
downstream over up to three quarters of a game day. Reopening the mouth
sends a recovery front downstream; delivery to the receiver ramps up
instead of returning all at once. At a confluence, adjoining wet columns
supply the drained bed from the shared channel edge. This includes
tributaries that join the same river side by side. A branch that ends
on a plateau can still receive water from an adjoining higher channel.
Where this water fills
the drained bed, flow points into the bed and depth tapers to zero. Active tributaries also
keep the main bed wet downstream from their junctions. Replacing and
removing a block in the original river footprint restores its projection
without creating a new intake.

An outlet without upstream input has no automatic groundwater budget.

A lake-fed outlet becomes shallower as the lake drains through its top
storage band. Once the water falls below that band, the lake no longer
sustains the channel. Walls in the lake approach can close the outlet
when they block every submerged path from the lake to the reach. On refill, an active inlet projects a
thin stream along the generated downhill path across its exposed shelf.
This stream is a display of the river delivery, not extra lake or local
cell volume. The path is bounded and does not reroute around player edits.

Certified routes fast-forward from elapsed delivery and available storage.
Local cuts and active parcels advance in one-game-second steps. The frame
budget limits work per update and the ledger retains the outstanding time.
At the x1000 gameplay cap, local simulation can trail the world clock while a
basin drains. Exact profiles of partial cells are cached by solid-cell
revision, and reconciliation skips `Profile::make` entirely for dry crust
cells, so the 65-bucket curve is not rebuilt for every dry cell a water edit
touches.
A filled tunnel can feed higher parts of a cavern up to the source head.
Breaking a block inside the generated lake or river footprint restores
the projected water at its current level. Dug cells through a bank or bed
can start a local intake. A dry generated reach stays under river graph
control. Older saved drains that duplicate a lake outlet are discarded
on load.

Detailed water uses the uploaded voxel mesh, not an exact match against the
proxy's integer top. The handoff waits for lit uploads across both the
proxy and detailed water slabs, and keeps the last drawable detail during
water-only remeshes. A completed mesh can replace an older one while
another fluid step is pending; solid edits still reject outdated
geometry. Changes to a river stage or the exposed fill of a local cell schedule a
water mesh refresh. Detailed chunks and distant patches containing a single
lake track its current waterline while replacement geometry uploads. A flowing shoreline can keep changing while terrain
jobs finish and upload. River tops and exposed step faces use the same tile
waterlines. Waterfall sheets can extend below the riverbed where the flow
crosses into lower water.
The first proxy shows only certified ocean: deep connected regions or
ready shoreline masks. Low ground in a pending coastal survey stays dry
until connectivity is known.

`RSVR` v16 records a dam's connected submerged opening, upstream mask,
closure time and reopening time for the downstream recession and recovery.
Lake outlets use the shore sill and the current lake store; isolated lake
cells use the existing local cell ledger. See [step 4 of the liquid
revision](liquid-revision.md#4-put-rivers-dams-and-lake-outlets-on-the-same-delivery-rules).

`RSVR` v14 records each certified channel mouth's measured opening and its
residual sub-unit delivery, so an opening-limited flow continues exactly
across a save. v13 records fractured columns so seasonal ice stays open until
local freezing rebuilds the lid. v12 adds per-column surface ice (owner, top water
cell, frozen water equivalent, signed sub-stage progress, mean waterline,
visible thickness,
stage and freeze-through/stranded flags). v11 adds freeze/thaw phase entries
(frozen water equivalent, residual progress and last applied day), the
removed-ice total, a dated input cursor map and the exact cm³ conversion
remainder. v10 and older restore with no ice and no cursors. v10 adds the
partial-cell water flag and reinterprets local fill as absolute volume (255
units per cubic metre). v9 and older restore with partial-cell water off, so
every partial solid stays a whole-cell barrier and a saved dam cannot drain
through a newly recognised side gap. v9 adds the dam
closure time. v8 stores the surveyed upstream side of dams. v7 adds the time of spring reopening so a save preserves
the recovery front. v6 adds
surface-runoff certificates and the clock time of each spring seal. Older
seals are treated as past their recession period.
v5 adds channel paths, sill heights, receivers and pending arrivals.
Ledger versions 1 through 8 remain readable. v4 persists detached lake
compartments, their footprints and their original lake IDs. v3 stores
certified surface breaches, dam pool footprints, and sealed generated
springs. v2 stores confirmed portals, runtime aquifer outlet records and
explicit spill routes.
`Reservoirs::reconcile` runs each fixed step before `flow`: open outlets
credit their exposed face cell, and portals exchange volume between a local
cell and its body in both directions, debiting and crediting the same
ledger. `definePool` registers a runtime standing body (a breached basin or
an enclosed pocket) with a certified footprint and an empty store;
`ReservoirSnapshot::project` covers exactly the footprint's columns with the
pool's level, so chunks and LOD meshes see the pool grow without a hydrology
survey. Headless fixtures cover a bank breach forming a lake beyond loaded
chunks, conservation against the original receiving body, spring sealing and
reopening, dams and their recession/recovery across unload and reload, and
bulk versus one-second delivery. Edited
connectivity beyond confirmed portals
(bounded 3D searches, split and merge deferral, saved portal summaries) and
the full spring-to-sea fixture remain to be implemented before this step
meets its acceptance criteria.

Use an active-cell budget at a fixed simulation step. Start with downward
transfer and leveling between faces, then add limited pressure only when
required for wells, pipes, and aquifers. Reuse the saved 0–255 level for
local fill with defined rounding and an explicit full-cell convention.
Account for any conversion remainder in the transfer ledger so repeated
small transfers retain their volume.
Drive surface height and side faces from that fill. Keep ownership and
ledger updates on the world owner and apply fluid changes through a
batched path sharing the editor's mesh, lighting, and persistence
notifications. Decide what happens to displaced liquid on block placement.
Use deterministic ordering or double-buffered flux commits so the same
transfer cannot be accepted twice.

At the active boundary freeze transfer where there is no evidenced
recipient. Persist pending local work or resume from saved cell ownership
when the neighbor loads. A confirmed reservoir portal can exchange volume
through the ledger without loading all connected voxels. Keep explicit
boundary inputs for open springs and downstream outflow and account for
their sinks or receiving bodies. Add player pump and pipe mechanics after
the transfer API works in tests.

Detect exposed aquifer-bearing rock through the terrain edit path. Register
an outlet when the exposed face can feed surface flow, and close it when
the player seals the opening. Key outlets to stable rock sites and save
their state so opening another face or reloading a chunk cannot duplicate
the source. Route the new flow over the existing terrain, including any
channel the player has dug. Water can pool or spill when the ground blocks
its route. Exposing a spring leaves the bed at its existing elevation.
Promote a continuing surface route to a runtime reach so it renders beyond
the active chunks through the same LOD path as generated rivers.

For the first interactive release, support a dam across a reach in a
bounded area where the blocking wall can be verified. Stopping the reach
stops downstream delivery. The upstream water stays at its natural level;
it does not rise or spill over the wall. The reach below the wall recedes
gradually like a blocked spring and recovers gradually when the wall is
removed. Publish the changed downstream footprint through the shared
sampler.

For dams and canals, update connectivity only around modified passages.
Combine a bounded 3D search with certified connections to the coarse
graph. Running out of the loaded area or the work budget yields unknown
connectivity. Keep the current ownership and defer a split or merge until
there is enough evidence, potentially using a saved portal summary.
An enclosed pocket gets an independent finite store, including its
initial volume. A canal connects at its actual sill and exchanges water
while the heads differ. Recalculate connected storage at a split and
preserve the total volume across a split or join. Start with small
fully verifiable edits. Arbitrary world-scale 3D splits remain a later
capability and require evidence beyond the region heightmap.

**Acceptance.** In headless fixtures test downhill flow, conservation at
a chunk border, placement displacement, isolated-pocket draining,
reconnection at a sill, and an unknown outlet in an unloaded neighbor.
Schedule load, unload and reload around a transfer. Check volume, cell
ownership, and stable mesh handoff after the change.

Add a spring-to-sea CTest fixture. Expose aquifer rock and verify that the
new downstream reach follows the existing bed without changing terrain
heights. Then dam it and verify that downstream delivery stops and the bed
recedes gradually while the upstream water stays at its natural level,
without a pool or crest overflow. Remove the dam and verify that the river
gradually reappears and delivery returns without duplicating water. Check
that closing the spring or reloading cannot duplicate the source. Apply
the same interrupted inflow and ongoing losses to a small basin and an
ocean fixture. Assert the expected level change for each storage curve and
verify the updated footprints in detailed and distant meshes.

## 6. Publish flood reach for weather and unloaded inhabitants

Give weather dated, replay-safe inputs for basin recharge and loss,
runoff into reaches, and temporary coastal forcing. Coastal surge can
change effective local head and reach without adding permanent ocean storage.
Keep rainfall and runoff volume in the ledger when those processes are
implemented. Compute inundation from the water source, terrain and
known barrier or spill heights. Low ground alone is insufficient.
Track exposure by location, water depth, duration, and revision. Publish
regional flood envelopes plus a point or route query with an uncertainty
state for unresolved barriers.

The current gameplay state has no unloaded settlement evacuation system.
Give the future population simulation a sparse spatial index of settlement
sites, destinations and persistent actor or group locations. On flood
changes enqueue affected records and evaluate passability and dry refuge
against the same inundation query. Advance travel and relocation through
saved world time, with an event or revision cursor so loading an actor
cannot replay relocation. Persist the destination or an unresolved
outcome if no known route is dry. A flood that recedes before an actor
loads may still have affected it, so retain dated exposure or flood events
until their consumers have processed them. Detailed NPCs can later use
the same hazard query in their local navigation.

**Acceptance.** Raise a synthetic sea in a world with an inland bowl, a
dry levee, two settlement sites and a refuge. Keep all their chunks
unloaded. Assert that only the connected site floods, its inhabitants
relocate once via a passable route, and a reload or receding flood preserves
the outcome. Include a blocked-route case and compare rendered shoreline
extent against the flood query.

### Implemented weather input boundary

Step 18 of the [weather handoff](weather.md) installs the first V1 slice of
this step. `Reservoirs::applyInput` accepts a `WaterInput` naming a local
cell, standing body or reach, a kind and a dated once-only key. A repeated key
for the same receiver is ignored, so a remote catch-up replay and nearby
detail cannot both apply a transfer. A full body keeps the surplus in
`pendingInflow`; a reach keeps it in its delivery hold; an unresolved or local
overflow is booked as `Disposal`. `addMeltwater` and `addRain` convert bulk
snow and liquid centimetres through an exact remainder
(`InputRemainderDenominator = 5,000,000`). The cursors and remainder live in
`RSVR` v16 beside freeze/thaw phase state and per-column surface ice. Surface
ice is projected from the waterline into the shared environment map and is
not written into chunks. Rain is routed only where an exposure ray already
hits liquid. Bare ground runoff, flood envelopes and unloaded inhabitants
remain future work.

## Verification and open decisions

Put headless cases in the existing `world_logic_cpu` and
`world_logic_tests` targets and tag them `water` or `lod` as appropriate.
Run the existing LOD suite with `ctest --test-dir build -L lod
--output-on-failure`. Add focused benchmark cases for patch builds,
shoreline rebuilds and the active-cell budget. Record sampled columns,
mesh size, uploads and queue latency at each LOD preset. This lets a small
test world exercise the expensive transitions directly.

Frame profiling against a saved world (`lod_render_smoke`, `saved`
scenario, November 2026) found no measurable cost from the step-5 local
flow: `Reservoirs::flow` with a 512-cell budget, `advanceTo` (about
1.5 ms for 234 holds) and the batched reconciliation were invisible next
to two pre-existing main-thread costs. The dominant one was
`LightRenderer::setSkyOcclusion` converting the 1024x1024x4-float sky
occlusion image to half floats on the main thread every rebuild (about
500 ms per frame in Debug, one run of frames every 250 ms rebuild gate).
`SkyOcclusionMap::build` now produces the half-float image on the pool
beside the float data, and the renderer only copies it; the `lights`
scenario crashed in the glare draw before the empty-candidates guard in
`LightRenderer::drawGlare` and runs through with it. On the saved world
this moved the median frame from about 34 ms to about 7 ms and the p95
from about 535 ms to about 13 ms. The remaining recurring cost is the
chunk pipeline (`ChunkManager::request` plus `update`): up to about
15 ms per frame while the terrain queue drains, below 2 ms once settled.

Liquids currently have hardcoded IDs for water and lava in `LiquidType`.
Only water has the generated and meshed surface path described here.
Water and lava can remain built-in in the long term. Custom liquids could
later use a data registry, analogous to blocks, trees, and flora, with
stable saved IDs and material and behavior parameters. Keep ownership,
mesh generation, opacity and the codec ready for that extension without
depending on it for the first river. How custom liquids enter world
generation remains open, including the rules for placing sources, forming
basins and mixing with other liquids. Pressure, ice, and phase changes
also remain later gameplay decisions.

### River spans at wrapping seams

River spans and delta branches start at canonical tile coordinates and end
in the nearest wrapped image. The river profile cache stores that short
offset and wraps the origin of the next span on both axes. Older caches
with world-length offsets are rejected and rebuilt from the saved river
routes.
