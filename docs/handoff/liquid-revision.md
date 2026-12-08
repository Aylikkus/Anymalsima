# Liquid gameplay revision

**Status.** Proposed implementation plan for new worlds. Start with a player cutting a bank, watching both sides, then plugging it again. The cut height determines how much can drain. The opening limits delivery. Closing it stops new delivery and leaves the transferred liquid where it went. Use that interaction to judge every milestone.

The [water handoff](water.md) records the existing implementation and historical captures. The [game vision](../../IDEA.md) calls for dangerous flooding, gradual freezing, vertical construction and travel between settlements. This revision prioritizes those experiences. Detailed pipe pressure, aquifer simulation and spreading forest fires can be designed separately.

## What a player can count on

| Feature | Rule the player can discover |
| --- | --- |
| Sea or ocean | Holds a fixed level. A narrow cut fills a connected cellar gradually up to sea level. Plugging the cut leaves a finite flooded cellar. Geographic identity determines which bodies are seas. |
| Inland lake | Has finite storage regardless of size. A shallow notch drains only the layer above its sill. A deeper cut releases more. A river, spring, rain or melt can replace water through an identifiable input. Remove the automatic groundwater top-up from isolated lakes. |
| Marsh or dug pond | Each hollow keeps what it receives. An adjoining hollow receives overflow once the first reaches the connecting saddle. A player can divert a stream into a pond, plug the inlet and keep the pond. |
| River | Upstream sources supply a rate. Branches divide that rate according to their open capacity. A complete dam stops new delivery below it. Existing water drains downhill, leaving pools in hollows. Tributaries keep supplying their own downstream sections. |
| Ice | Seasonal ice caps mobile water. A hole in the lid exposes water beneath it. A cut in ice frozen to the bed exposes solid ice and admits no water until it connects to mobile liquid. |
| Volcano | A crater holds finite lava. A high breach releases a short flow, a low breach releases more. Thin abandoned flows cool to rock before deep pools. Cooled rock occupies space and can redirect the next flow. The underworld floor remains a separate permanent feature. |

## Implementation order

### 1. Establish the baseline and the save boundary

Record a seed, coordinates, camera route, simulation speed, build configuration and repeatable edit sequence for a marsh breach, a large depression and an Ice Grave crossing. Include the same route before excavation and a comparable dry route. Capture frame-time p50, p95, p99 and worst frame, main-thread time in topology, flow, ice and reconciliation, dirty meshes, light updates, and pending work. Record worker and upload costs as well. The earlier marsh capture attributed a slowdown to repeated intake discovery. The cause of the current ice slowdown still needs measurement.

Set the support boundary in world metadata and the save catalogue before changing liquid ownership. Mark incompatible slots as requiring a new world before loading chunks or attaching a liquid ledger. Leave their files intact. Use fresh worlds for comparisons across the format break. Replace tests for retired migration and seep rules with tests for the new contract. Keep geometry, world wrapping, save round trips for the new format, and weather input accounting covered.

World format 4 establishes the boundary. The [baseline handoff](liquid-baseline.md) records capture settings, routes, and the historical marsh timings.

### 2. Ship one complete vertical slice: sea, lake, trench, pond

Start in [Reservoirs](../../src/game/world/hydrology/reservoirs.hpp), [cell geometry](../../src/game/world/hydrology/fluid_cell.cpp) and [ChunkManager](../../src/game/world/chunk/chunk_manager.cpp). Reuse the existing storage curves and partial-block face openings. Give each amount of liquid one owner: a finite body, a river section holding water in transit, or a local cell. Sea level is a boundary condition. A rendered sheet or generated wet tile is a projection and contributes no additional volume.

Make a terrain edit identify the affected opening and submit its final geometry. Use the lower of available supply and accepted downstream capacity, subject to opening size and the difference in water levels. Debit and credit the same accepted amount together. Stop at equal levels, a dry inlet or a plugged opening. Process competing outlets against the same available supply. Keep residual fractions across steps. A short submerged culvert must fill a lower cellar and stop at the source level, including across a chunk boundary.

Move shore discovery out of the streaming path as a cause of flow. Residency may resume a previously recorded transfer once the adjacent geometry becomes known. Querying an untouched bank, returning to camp or building a mesh cannot create a breach. Give rendering, swimming, collision with ice, the tile inspector and distant terrain the same authoritative answer for the wet surface and solid cover.

**Exit scene.** Cut a shallow notch in an isolated lake and fill a dug pond. Both waterlines move, the notch goes dry at its lip, and the pond persists after closure and reload. Repeat against the coast. The pond fills and the sea stays level. Repeat beside an untouched marsh and verify there are zero new intakes from travel alone.

**Progress.** The vertical slice is in place. A certified mouth records its
measured face opening; `Channels` deliver the lower of supply, destination
head and capacity, scaled by that opening and the head above the sill, with a
sub-unit remainder kept across steps. The sea is a boundary source for
breach drainage, so a coastal pond fills while the ocean stays at its
generated level; a finite lake or pond is debited and credited together and
stops at equal levels. Loading a slab no longer scans its shoreline for
intakes: only recorded player edits re-arm a cut. `RSVR` v14 saves the mouth
opening and channel remainder. `hydrology_sea_boundary_feeds_pond_and_stays_level`,
`hydrology_opening_and_head_limit_channel_delivery`,
`hydrology_competing_outlets_share_one_supply`,
`hydrology_shallow_notch_drains_only_its_layer`, the existing editor cases
and the untouched-marsh case cover the slice headlessly. A graphics capture of
the exit scene still needs the reference machine.

### 3. Bound a flood from excavation through rendering

Use local cells where individual blocks decide the outcome: the moving front, drops, forks, ramps, obstructions and cavities. Put settled cells to sleep. Wake affected neighbors on transfer, edits or a real phase change. Once a receiving hollow has a verified footprint and spill height, fold its local volume into one stored level and retire those cells from the active queue. On a split, distribute the existing volume by occupied capacity on each side at the old level. On a join, transfer through the opening at its permitted rate.

Survey large depressions incrementally from the inlet. Admit connected low ground in sections, retaining progress between updates. Expand across a saddle only when the upstream surface reaches it. A coarse terrain sample cannot establish a route through a wall or into a sealed room. An unresolved frontier accepts no transfer. Keep finite undelivered water upstream, and draw from the sea only when a destination accepts delivery. Revalidate the affected route when the player plugs or recuts it. Discard survey results for superseded terrain revisions.

Bound **total frame work** across all active sites, including survey samples, cells visited, ice changes, reconciliation, dirty chunks, lighting and uploads. Prioritize the occupied breach and reserve progress for other active sites. Coalesce repeated edits and dirty each affected chunk once per publication. Use measured frame-time headroom from step 1 to set numeric limits on the reference machine. Report those limits with the captures. Work limits control how much gets resolved this frame. A gameplay flow rate is expressed per game second and stays reproducible at different render rates.

**Exit scene.** Dig a one-tile ditch from the sea into a broad valley containing a walled yard and a second hollow behind a saddle. The ditch wets first, the yard stays dry and the second hollow fills only after overtopping. Plug the ditch during survey. Its stale work cannot deliver another drop. Verify bounded visits and dirty publications per frame, eventual progress at two simultaneous breaches and an idle flow queue after an isolated pond settles.

**Progress.** `Reservoirs::BasinSurvey` resumes the climb, the admitted
columns and the sample cache across updates. A column behind a saddle keeps
its sill and gains storage only above it; a wall above the inlet admits
nothing behind it; an unresolved frontier stays uncertified. Settled local
cells sleep, wake on a neighbor transfer or edit, and thin films park until
their evaporation deadline. `ChunkManager::WaterWorkLimits` bounds survey
sites and fresh samples, trace cells, local flow visits and drain moves per
update, prioritizes the occupied breach and reserves a share for other
sites. A plug or recut bumps the terrain revision and drops affected frontier
work; a published slab drops surveys whose footprint it overlaps. A finite
inland cut now fills its receiving hollow through local cells instead of
discarding the water as surface runoff. `hydrology_basin_survey_admits_in_sections_and_stops_at_walls`,
`hydrology_incremental_survey_discards_on_plug` and
`hydrology_two_breaches_progress_and_pond_idles` cover the bounded survey,
the plug during survey, a walled/saddled basin and two simultaneous sites.
The wider exit scene and its frame-time captures still need the reference
machine.

### 4. Put rivers, dams and lake outlets on the same delivery rules

Keep generated channel geometry and reach connectivity in [generated rivers](../../src/game/world/hydrology/generated_rivers.cpp). Use mean stage and bed geometry for intake decisions. Surface ripples belong to rendering. Resolve a partial obstruction against the remaining connected openings across the channel. A complete obstruction stores arriving water upstream. Track downstream water in transit so drying progresses along the bed and leaves trapped pools.

Fill upstream to the lowest verified escape. An open bypass takes its capacity first. Excess inflow raises the impoundment until it overtops. Removing the dam releases the stored head through the breach, then discharge returns to normal supply. River inflow enters lake storage at the current shoreline. A lake outlet takes only available water above its sill. After an upstream dam closes, the lake can continue feeding the outlet until it reaches that sill.

**Exit scene.** Build a partial and then a complete dam upstream of a tributary. Observe the gap flowing, the old bed draining and the tributary remaining live. Try a narrow bypass, overtopping, then a wider diversion and dam removal. At a river-fed lake, close the inlet and time the outlet recession. Repeat across a wrapped seam and after unloading the dam. Check cumulative delivery at each junction against upstream supply plus released storage.

**Implementation.** Dam surveys follow the connected wet faces at the mean
river stage. A submerged gap passes a share of normal discharge before
water accumulates upstream. Closing the last gap stops that delivery until
the pool reaches a verified escape. The upstream store survives unloading
and releases into the river when the obstruction is removed. Water already
below the wall travels to the receiver through a saved transit store.
Below-wall tributaries join without feeding the upstream pool. The closure
survey converts water below verified downstream escape heights in its local
window to ordinary local cells. Lake outlets draw from finite lake storage
above the generated shore sill, so a blocked inlet can leave a live outlet
and a lower lake. `RSVR` v15 saves submerged opening capacity, its fractional
delivery remainder and the transit store.

The travel time uses wrapped distance along the reach endpoints. Storage
below the sill is resolved in the surveyed area around the wall. The exit
scene still needs an in-game capture on the reference machine.


### 5. Make frozen terrain quiet and seasonal ice local

Start with [surface ice](../../src/game/world/hydrology/surface_ice.cpp), the gameplay state's ice updates and the [Ice Grave handoff](ice-grave.md). Represent permanently bed-fast columns through generated solid cover plus sparse edits. Traversing an intact frozen core should schedule zero local flow visits and zero seasonal phase updates for those columns. Measure snow, mesh and lighting separately during the crossing.

Keep seasonal lid thickness and mobile liquid distinct. Freezing reserves the corresponding water mass once. Thaw returns it once. Breaking a lid opens the contacted patch. Draining beneath a lid can leave unsupported thin ice at the retreating edge. Resolve that edge locally. Advance seasonal changes in bounded batches and publish changed surfaces together.

**Exit scene.** Break thin ice over a winter pond, drain beneath it, thaw it and check the water balance. Dig the same trench into bed-fast ice. It remains dry, including after reload. Cross the polar seam in both directions and compare collision, visible cover, queue activity and frame times with the baseline.

**Implementation.** Bed-fast generated columns keep their solid ice and
saved cuts out of standing-water projection and source discovery. A local
transfer can still wet a trench if it reaches a mobile source. Ice Grave
columns without mobile water or a seasonal lid skip phase work. Near collision
and distant terrain use the saved cuts at both sides of the polar seam.

Nearby seasonal ice advances in slices of up to 128 footprints within 24 m
of the camera. The same ledger records reserve the mass, project the lid,
and preserve sub-stage progress or a stranded edge across a reload. A lid
at a receding shoreline stays at its original height until it breaks or
thaws. Breaking or thawing returns the corresponding credit once. Ice from
a standing body or local pool debits that store, while sea and flowing-reach
conversions use their existing accounted boundary inputs. Each slice
reconciles its water changes together and projects its changed ice columns
before the flow update.

The headless exit checks cover a saved trench across the wrapped seam and a
winter pond through freezing, breaking, drainage and thaw. The visual
crossing and before-and-after frame-time captures still need the reference
machine. See the [baseline route and counters](liquid-baseline.md#reporting).

### 6. Add a finite volcanic release

Connect generated crater fill to finite storage. Reuse openings, bounded fronts, pond storage and destination acceptance for lava. Give lava its own lower delivery rate and cooling behavior. Project the actual lava fill in the chunk mesh, including the receding crater shoreline. Tie damage to a newly inundated tile or an actor entering or remaining in hot lava. Resolve vegetation destruction once per affected plant or tree. Schedule cooling for unfed deposits and cancel or revise it if fresh lava arrives. Solidification consumes the corresponding lava and produces collision geometry, with bounded mesh and light updates. For first-release water contact, a proposed simple rule is to solidify the contacting lava at the interface and recheck the opening; assign an explicit amount of rock per amount consumed before implementation.

**Exit scene.** Breach a crater through a forested slope. A high cut stops earlier than a low one, creatures in the path take damage, impacted trees die once and the thin tail cools first. Reopen a channel through cooled rock and verify that only remaining mobile lava can feed it. Save mid-eruption and compare the restored crater level, downstream deposits, cooling and damaged vegetation.

**Implementation.** A terrain edit beside the generated vent registers a mouth
against that volcano's finite store. The storage curve counts the generated wet
cells at each elevation, including cells outside the loaded slabs. Delivery
checks the live face opening, the crater head and the space available at the
mouth. An open face passes up to 8 volume units per game second (255 units per
cubic metre), with less delivery through a smaller opening or at lower head. Unknown geometry pauses delivery. Slab
publication resumes recorded mouths and deposits. A downstream hollow holds
the molten lava in local cells until it drains or cools.

Fast-forward and day jumps batch up to 128 game seconds of delivery per
event through verified openings. Delivery still uses the per-second rate
and stops at the head, sill, accepted capacity or cooling deadline. New
frontier cells each need a geometry check. A lava update visits at most
32 due events and publishes up to 12 liquid slabs,
with coalesced solid edits for basalt. The access layer caches each solid
cell's geometry, capacity and face openings for the update and reads the
sill/area directly with `fluid::faceOpening`; building the 65-bucket water
profile for every neighbour dominated the main thread. New lava extends a
deposit's cooling deadline to at least 30 game seconds
plus 4 seconds per stored unit from its arrival. A verified contact
with water cools the lava in the sending cell immediately and leaves the water
in place. Cooling converts one unit of lava into one unit of basalt, using a
collision layer for partial cells. Local lava currently occupies open cells or
space above flat, full-width floors. The ledger records liquid displaced by
solid placement as buried volume.

The chunk mesh projects the live crater level and downstream fill. First
inundation removes affected plants and ordinary trees at their bases. The
grounded player takes 10 damage on contact and every half second of continued
contact. Region-scale animal groups currently have no tile-level actor to test
for contact. The `LAVA` v1 section of `water.dat` saves source identity,
remaining storage, mouths, deposits and deadlines alongside `RSVR`. Basalt and
removed vegetation use the terrain and vegetation save paths.

Headless tests exercise a generated vent cut through the editor, a slot and
slab round trip, plugging and reopening, exact-volume basalt, high and low
cuts, water contact, and partial-height mesh geometry. The visual exit scene
and performance captures still need the reference machine. Dynamic lava
projection is limited to chunk meshes.


## Completion checks

- Persist source identity, finite stores, changed openings, in-transit volume, local deposits and outstanding phase or cooling state together at a consistent simulation step. Rebuild derived meshes and resumable survey work from that state. Across fast-forward, advance known transfers to the next change in conditions, such as reaching a sill. Keep unresolved work bounded when returning to a distant settlement.
- Extend the [hydrology cases](../../tests/unit/game/world/hydrology_tests.cpp) and [ice cases](../../tests/unit/game/world/surface_ice_tests.cpp) through production edit and time-advance paths. At each transfer, account for source, destination, ice or rock conversion and explicit external inputs or losses. Repeat with mouths sharing a supply, a plug mid-transfer, accelerated time and unload/reload.
- Build the affected targets with bounded parallelism, run the registered hydrology and surface-ice CTest cases, then build the app and play the exit scenes. Compare the same before/after routes on the reference machine, including opening the map and switching between near and distant terrain. Record captures, percentile frame times, maximum backlog and time to settle. Reject a faster run that loses water, stalls a distant flood indefinitely or leaves stale water visible after a plug.
