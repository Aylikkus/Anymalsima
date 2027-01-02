# Game Guidelines

See the [repository guidelines](../../AGENTS.md) for shared conventions.

## Responsibilities & Structure

`game.hpp/.cpp` owns the active state and defers state changes through the frame lifecycle. `states/` implements menus, world creation, and gameplay. `world/` contains procedural generation, chunks, streaming, meshing, sunlight, and raycasting. World code is grouped by concern: `chunk/`, `generation/`, `hydrology/`, `flora/`, `trees/`, `lighting/`, `sky/`, `climate/`, `weather/`, `lod/`, `structures/`, `placeables/`, `editing/`, `voxels/`, `topology/` and `save/`; only shared world types (`world.hpp`, `consts.hpp`, `enums.hpp`, `tile.hpp`, `tile_pos.hpp`, `world_wrap.hpp`) stay at its root. `components/` defines entity data; `items/` defines blocks, rocks, materials, and the native item/capability/action registry; `actions/` owns action targets, queries, interaction sessions and the shared mine/chop/cook executor; `scripting/` owns the sandboxed built-in Lua item-script loader; `utils/` maps enums to localized labels.

## Making Changes

Implement screen behavior through `IGameState` and the existing `Game::changeState` mechanism. Keep reusable widgets in `../ui/`. Coordinate item or material schema changes with JSON data in `../../assets/data/` and resource loading.

World generation and chunk processing run asynchronously. Review cancellation, synchronization, captured object lifetimes, and result ownership before changing worker tasks. Keep GPU submission and resource disposal coordinated with the renderer. For voxel changes, check coordinate conversions, chunk dimensions in `world/consts.hpp`, neighbor boundaries, mesh visibility, and sunlight propagation together.

Built-in item content lives in `scripting/item_script_loader.*` and `assets/data/items/`. Regenerate `assets/definitions.json` with `generate_assets.py` so the sorted `item_definitions` and `item_scripts` lists stay in sync. Three authoring forms share one native schema: standalone Lua (`*.lua`), standalone JSON (`*.item.json`, one object or an array), and JSON with a linked behavior-only Lua script (`"script"` relative to `assets/data/items/`). The generator keeps `*.item.json` out of the legacy `data` scan and omits linked behavior scripts from `item_scripts`. The loader owns one Luau state, a fresh sandboxed environment per script, bounded source/bytecode and safepoint/time/memory/output/state limits, and plain-data conversion. Static JSON starts no script; a linked script declares only `api_version`, callbacks and optional `ui`, and duplicate declarative fields are errors rather than a merge. A missing or failed definition leaves saved-key placeholders with no capabilities.

`items/item_definition.hpp` is the native schema compiled from those sources: item identity, required model and placeable definition, optional explicit PNG icon, required positive `mass_kg` and `carry_mode`, equipment compatibility, optional constructibility data, local bounds, collision (manual boxes or model nodes with optional floor/wall roles), sparse full cells, floor/wall/ceiling support, interaction points, capabilities, recipes, food tags, light and heat. `placeable.bounds` is an optional override; an omitted value resolves from the model's `COLLIDER_BOUNDS` marker after import. `items/item_registry.cpp` validates the graph (stable keys, references, 16-tile bounds, finite transforms) and exposes the read-only action queries. Call `ItemRegistry::resolveModels` with a shared `render::ModelCache` after loading when world geometry is needed: it imports each required model through `engine/render/model_import.*`, applies `COLLIDER_BOUNDS`, converts `COLLIDER_*` helpers into oriented boxes/hulls and support regions, validates containment, and leaves import/geometry failures inert. `actions/action_target.hpp` turns block definitions and living tree wood into the same query target; block `target_tags` live in `assets/data/blocks/*.json`. Invalid or removed definitions stay inert records so a save can preserve their stable keys.

The shipped content set is the authoring reference: tools, campfire and recipe, table, book with JSON-linked behavior, berries, wall and ceiling lamps, material items, the constructed workbench and the campfire-kit composite. Author-facing documentation lives in [items](../../docs/modding/items.md) and [animation](../../docs/modding/animation.md); keep those guides in sync with schema, asset layout and workflow changes. Separate-folder mod hosting is future work; built-in V1 content stays under `assets/data/items/` with model and icon paths constrained to `assets/`.

`actions/interaction.*` owns native interaction sessions and declarative local UI. A session binds one actor and completed placed record to the observed revision, an interaction point, a unique action claim and a panel revision. `open`, `update` and `handle` revalidate actor liveness, target/item/revision, range, permission and voxel line of sight and close on any failure. Script `on_interact`/`on_ui` callbacks run through `ItemScriptRegistry::call` with the loader's budgets and receive only opaque IDs; they return plain labels, buttons, progress values and item slots, never widgets or native handles. Static `ui` definitions parse the same controls, and native station/storage capabilities append recipe and inventory panels. Requests must name an action/recipe already declared by the session item; an actor, placed, definition or inventory target cannot be forged, and every accepted request carries the session's placed ID, revision and claim for later revalidation. `GameplayState` opens a session with **E**, builds the panel through `UIManager` widgets on each panel revision and destroys it on close, **Escape**, invalidation or removal.

`actions/action_service.*` is the shared mine/chop/cook executor. It stores stable action IDs, work progress, next deadlines, tool/input/target claims and status in `actions.dat` (`ACTN` v1). `reserve`, `start`, `advance`, `interrupt`, `resume`, `commit` and `cancel` revalidate the live target revision, tool reservation and input claims every time. Breaking is progressive: total work is `1 + block hardness`, and the rate is the tool `work_rate` and tier multiplied by skill, strength, health, stamina and injury factors; cooking uses the recipe work and skill/condition factors. `actions/world_action.*` adapts `ChunkManager`, block data and `WorldEditor`: it resolves living wood to its species and commits removals through the editor so tree cut rules run. Recipe commits snapshot `ItemStore`, consume claimed inputs, create declared outputs into the source weight inventory and restore the snapshot on any failure. `ActionWorkSummary` is the AI/distant-executor contract (effects, remaining work, progress per second, next deadline). `world/save/actions_codec.*` and `save_catalog::readActions`/`writeActions` persist it; `GameplayState` saves and restores it beside `items.dat`.

`items/item_store.*` owns stable unique item identity and all native containers: stacks merge only when definition, unique properties and owner are equivalent; inventories are weight-limited rather than slot-limited; each holder has one cargo slot and its own anatomy equipment slots; owner, physical holder and action reservation stay separate. Transfers validate before mutating, preserve IDs where possible, release claims on transfer/removal/death, and preserve unknown content keys. `components/inventory.hpp` and `components/ownership.hpp` now hold only durable `InventoryId`/`OwnerId` references, never transient EnTT handles.

`items/carry.*` owns the actor-side carrying rules from step 12. An `AnatomyProfile` declares species, body layout, sockets, reach, grip, body mass and base strength; `ActorCondition` adds stamina, health, named injuries and concentration; `CarryOverride` supplies future strength/telekinesis capacity, hand occupancy, reach, movement and stamina terms. `carryLimits` derives absolute mass/extent/reach limits, `actorLoad` sums weight inventory, worn equipment and cargo, and `pickUp`/`drop`/`equip` validate ownership, reservations, clearance, free hands, load, mass, grip, reach and stamina before any store mutation. Two-handed cargo occupies the single cargo slot and both hands; `handItems` returns no tools while that holds, and `loadEffects` provides the speed and per-second stamina/energy penalties. Equipment matching respects species, body layout, conflict groups and the first free hand/back/waist/holster alternative.

`world/placeables/construction.*` owns on-site construction. `admitInitialPlacement` rejects direct initial creation for any item that provides construction data, while allowing a completed instance to be placed again; model size never opts an item in. `createBlueprint` commits an item-less blueprint through normal placement validation, so footprint, support and wrapped index entries are reserved without collision or capabilities. `deliverMaterials` consumes partial tag or exact-key deliveries into saved `ConstructionSite::delivered`; `advanceConstruction` requires full delivery and the current stage's skill/tool gate, applies bounded work, creates the unique item and activates the completed revision. `deconstruct` validates the worker, emits exactly the declared salvage (data-only tag lookup through `ItemRegistry::findFirstWithTags`) and retires the placed record and original item, leaving salvage in the world when the destination inventory is full.

`world/placeables/composites.*` owns independently removable composite parts. An optional `composite` definition names a stable group key, a part list (`id`, `item`, local `offset`, `yaw`, `anchor`, `required`) and group `capabilities` whose `requires` entries name parts. Exactly one part is the anchor and names the defining item at zero offset. `previewCompositePlacement` resolves snapped parts on a half-tile lattice or free parts through the anchor quaternion, then validates every part independently and rejects sibling AABB overlap. `commitCompositePlacement` creates one ordinary placed record per part, links siblings to the anchor with `composite`/`composite_part`, and rolls the whole group back if any part fails. Each part keeps its own index, residency, support link, revision, full cells and save record. `CompositeGroupState` derives presence and completeness from the live store; a group capability is active only while its named parts are present (an empty list means every required part). Removing a part through `SupportLoss` removes only that record and its dependents, so remaining parts and their support/actions survive while dependent capabilities deactivate. `PLAC` v2 round-trips the links and snapshot validation rejects dangling links, missing part names and parts used as anchors.

`world/placeables/placed_item_store.*` is the authoritative world-scope placed-object store, not an EnTT entity per item. It owns canonical snapped/free poses, construction blueprint/building phases, transformed world AABBs, a three-dimensional wrapped chunk-bucket index with exact overlap queries, unique presentation/collision residency, sparse full-cell snapshots and monotonic revisions. A record crossing a chunk, region, X or Z seam is indexed under every covered canonical bucket, so one placed ID is found once per identity query. The store holds a `SurfaceTopology`: Torus keeps the old `WorldWrap` behavior, while a sphere canonicalizes snapped and free anchors with the joint rule and exposes `PlacedItemImage`/`images`/`nearestImage` for drawing, picking, collision and support. At a side midpoint the same saved ID legitimately yields two required signed images; `imageResidencyFor` reports distinct `(placed ID, signed image anchor, turn)` entries while `recordMap()` and the save still hold one object. Authored full cells are canonicalized with the integer rule, so they never duplicate across images. `Pose::free.position` may retain the closed upper alias `N`; it is never modulo-wrapped to zero. Partial construction sites reserve their footprint but contribute no collision residency or full cells. Unknown saved definitions stay preserved but unindexed. `setLinks` and snapshot validation reject support cycles. Save and restore through `world/save/placeables_codec.*`; no EnTT/Jolt/bgfx/Luau handle may enter a record.

`world/placeables/placement.*` validates placement and commits the support graph. `PlacementTerrain` is the read-only solid-cell seam; `chunk_placement_terrain.hpp` adapts `ChunkManager::solidCellAt`, and a cell may be unknown rather than air. Both pose modes use one `PlacementResult`: canonical pose, transformed bounds, failure enum/text and the chosen support. Preview and commit run the same validation against captured store and terrain revisions, so the same world revision yields the same reason; commit rechecks revisions and writes the supporter ID/collider part atomically. Snapped yaw rotates collision and support geometry. Free placement aligns to a picked terrain or placed-collider surface through `alignToSurface`; `castWorldRay` builds that surface for both. Floor support accepts terrain or a placed collider's upward support region (including hull/cylinder disks), wall support accepts a terrain wall or a placed vertical support region, and ceiling support accepts a solid terrain cell or an active placed full cell. Support resolution uses the nearest wrapped supporter image, and a saved attachment link remains valid when the supporter's chunk is unloaded.

`world/placeables/support_loss.*` resolves losing support. It snapshots the support graph before any record is retired, revalidates affected records in deterministic order with `checkRecordSupport` (terrain and placed floor/wall/ceiling support, ignoring the record itself), and applies each definition's `drop` or `break` behavior. `removePlaced` retires objects an external transfer already removed without dropping them, `loseSupport` applies behavior to explicit roots, and `terrainChanged` revalidates terrain-attached records after a solid cell changes. One operation ID covers a cascade; a retried operation, or an item that already owns a drop, reuses the existing drop so a reload cannot duplicate goods. Unloaded terrain leaves the attachment untouched. `world/placeables/loose_drops.*` is the authoritative free drop store: stable drop/item IDs, Falling/Settled state, motion and revisions. It carries the same topology/image model as placed items: `LooseDropImage` resolves the required signed images, `SupportLoss::settleDrop` canonicalizes the drop cell through the joint rule, and `world/placeables/loose_drop_physics.*` builds one Jolt body per `(drop ID, signed image)` and canonicalizes a settled pose back through `canonicalPose`. Written as the `DROP` v1 section by `world/save/loose_drops_codec.*` and published atomically with `ITEM`/`PLAC`.

`world/placeables/item_collider.*` converts manual boxes and imported oriented boxes/convex hulls into one local point set, clips a local ray against its supporting hull planes, and reports the floor/wall support region under the hit. `world/placeables/picking.*` is the unified world ray: `castWorldRay` returns the nearest `TileRaycastHit` or a placed record's ID, revision, collider part, signed image turn, world/local surface point and normal, and support role, building a `PlacementSurface` for the caller. It keeps the tile on an exact distance tie and still behaves exactly like `castTileRay` with a null store. Picking and support evaluate every required signed image (`images`) and keep the nearest hit's `(ID, image)` pair until the result is chosen; storage and mutation then use the ID once. `world/placeables/placed_item_collision.*` owns one static Jolt compound body per completed placed record and required signed image in the caller's active physics world; blueprint/building sites have none, and bodies rebuild only when the placed revision or signed image changes, never from mesh/LOD state. `GroundedProbe::setPlacedItems` feeds those bodies into the probe's world next to terrain collision on Torus and Sphere, and `GroundedProbe::rebase` refreshes them for the target chart.

`world/placeables/full_cell_overlay.*` is the immutable, revisioned whole-cell obstruction projection of the placed store. Only completed, grid-aligned records with authored `full_cells` contribute; partial-cell furniture never does. `ChunkManager::setFullCells` publishes an overlay, wakes reservoir cells around changed buckets, invalidates water/light/mesh state and emits `fullCellsChanged`, but never writes chunk storage or marks a chunk persist-dirty. `SkyHeightMap` includes overlay cells in source builds and loaded scans; `SunLightPropagator` and `BlockLightPropagator` include them in per-chunk opacity snapshots and rescan changed inputs; `ChunkManager::fluidProfileAt` returns a closed profile and `waterAccess` a blocked cell; `RoomAir` treats them as walls/ceilings. Placement rejects a completed full-cell item over existing liquid (`LiquidDisplacement`) until an accounted displacement operation exists. Never infer whole-cell opacity from a render mesh or collider; only authored full cells enter this path.

`world/placeables/world_items.*` owns the runtime item stores, restores and
saves them with the world, publishes full-cell snapshots, and registers
placed and held emitters through `LightSourceRegistry`. It dirties far-light
shadow faces using the old and new visual bounds. `item_presentation.*`
draws completed, blueprint, loose and held models with shared GPU geometry,
projected-error LODs and wrapped CPU light probes. The Items tab uses unified
world picking and previews the same geometry checks used on a placement
click. See the [item handoff](../../docs/handoff/items.md#testing-item-placement-in-gameplay)
for the developer controls and probe authoring.

### World shape and sphere topology

`world/topology/` is the shape-independent seam kernel. `WorldShape` lives in
`world/enums.hpp`; Torus is the default and keeps the `WorldWrap` behavior
above, and `SphereOctahedral` is the normalized square-domain octahedral atlas
described in `docs/handoff/sphere-world.md`. `sphere_octahedral.*` owns
the CPU-only atlas/direction projection and nominal radius. `surface_topology.*`
owns integer and continuous canonicalization, signed unwrapped image frames,
chunk/region image transforms, neighbor steps, nearby-image enumeration,
nearest-image tie ordering, chart versus spherical distance and yaw/quarter-turn
frame conversion. Sphere canonicalization always uses the joint block parity
`(blockX + blockZ)`; never wrap X and Z independently, and never collapse a
closed upper-bound alias `N` to zero. Cell ownership uses the integer rule of
the original unwrapped cell, not `floor(canonicalPoint)`.

`World::shape`, `World::projectionVersion` and `World::topology()` are the
runtime authority. Torus delegates to `WorldWrap`, including legacy bounded Z;
`wrap()` remains a compatibility shim. `WorldGenSettings` carries the same
shape/projection pair and `applyShape()` forces a square atlas and the shape's
projection version. Format 6 records `shape` and `projectionVersion` in
both `world.json` and the generation snapshot. The map codec installs them
from the snapshot. `save_catalog::readWorldMap` verifies agreement with
metadata before any hydrology or terrain query. `WorldGenerator` also stores
the shape before its first pass.

`ChunkManager::topology()` is the streaming authority; it is recomputed from
the live `World` so fixtures and loaders may install dimensions after the
manager is constructed. Tile/chunk/region lookups, mesh neighbour capture and
edit remeshing use `canonicalTile`/`canonicalChunk`, never independent X/Z
modulo. `CameraWorkQueue` measures to the nearest signed topology image and
orders seam ties deterministically. `LocationManager` enumerates signed region
rings and loads each canonical region once. Mesh jobs remain keyed by canonical
chunk identity; the 27-chunk halo is assembled as oriented images, with a
Rotate180 image rotating neighbour `TileShape`s, compound pieces, environmental
geometry, shape opacity and fluid openings. `ChunkMesher::Neighbour` carries the
image turn. `castTileRay` traverses in the caller's unwrapped chart, selects
canonical cell ownership with the integer rule, intersects a rotated cell in
canonical coordinates and reports canonical tile/placement plus the unwrapped
hit position/normal. `SunLightPropagator`, `BlockLightPropagator` and
`LightVolumeManager` map their halo slots with `SurfaceTurn`, so sunlight and
near artificial light cross a side midpoint through the required oriented
faces. Snow/ice environment slabs stay associated with their canonical chunk
and are rotated when viewed through an image; runtime hydrology, weather
advection and item/tree anchoring remain later steps.

Sphere movement is one signed unwrapped chart. `GroundedProbe::feetD()` returns
the raw character feet for a sphere; `GroundedProbe::rebase` is the only
deliberate frame change and applies the topology block transform to the feet,
camera yaw and collision residency together. `VoxelCollision` keys one slab per
signed chunk image, builds a `Rotate180` image with a half-turn body pose (its
pose origin is the signed chunk origin plus one chunk on X/Z), and inverts the
turn for `cellAt`; `readyAt` uses the signed image key. A Torus keeps the
original independent X/Z modulo path. `GameplayState` keeps the player camera
unwrapped, rebases when it leaves the canonical atlas block or changes canonical
region, and canonicalizes only for region, chunk, snow and ice lookups. Placed
item bodies use the same signed-image keys, so a sphere probe collides with the
required image next to it and rebuilds that residency on rebase.

`world/topology/surface_field.*` is the single continuous-field entry point.
Torus delegates to the original periodic `SoilGenerator::field`/`unit` paths
unchanged. Sphere evaluates continuous values from the shared unit direction
through the seeded 3D value noise in `engine/generation/noise_3d.hpp`, so
fields are C0 across every outer edge and both poles; the non-conformal
projection can still leave derivative creases at the inner equator and octant
lines. Sphere region generation (`generation/sphere_generation.cpp`) uses
latitude from `direction.y`, topology-aware water-distance BFS and a
priority-flood drainage graph, and emits oriented river polylines with a
per-point image frame (`RIVR` v2; v1 still reads). Ice Grave uses polar caps on
Sphere and bands on Torus. Chunk terrain sampling branches to the continuous sphere field; the
Torus coastline, landform, ramp and Ice Grave paths stay unchanged.

The creation overview is topology-aware. `world/preview/preview_sphere.*`
builds one sphere mesh from the eight projected octants with duplicated
boundary samples and picks against that mesh in 3D, converting the hit
direction back through `sphere_octahedral::atlasFromDirection`. It reuses the
canonical atlas raster but draws through `shaders/atlas_sphere/` with clamped,
non-periodic sampler and mip edges; `preview_planet` remains the Torus path.
`WorldPreview` branches on `World::isSphere()` for the mesh, orbit bodies and
picking. The creation screen offers one shape dropdown beside the seed and a
single size slider: Torus is the default, both shapes use a square world whose
width and height follow that one slider 1:1, and choosing Sphere labels the
normalized octahedral projection. The selected shape is written to
`WorldGenSettings` for the next generation; the currently displayed world is
unaffected until Generate runs.

A sphere world map now carries the same `GeneratedHydrology` graph as a torus.
`readWorldMap` builds it for generator 59 and later, and chunk terrain samples
carved channels, lake bodies and dry depressions through it. Oriented coarse
`RIVR` paths stay in a signed unwrapped chart while `GeneratedHydrology`
derives reaches and lake footprints; its published spans, springs, outlets,
lake inlets, ceilings and river indexes are canonical atlas tiles, so a reach
crossing an octant seam appears on both sides. `world/generation/landmark_topology.*`
is the seam kernel for the staged landmark parity plan in
[`docs/handoff/sphere-world-landmarks.md`](../../docs/handoff/sphere-world-landmarks.md):
nearest owner images and chart deltas, local owner-image coverage, signed and
canonical region enumeration, topology-aware region steps, canonical cell
ownership and sphere-safe field/unit sampling. Generator 60 runs the shared
clustered-dry-province selection (badlands and salt flats) first, then the
shared relief selector for plateau/crater, then volcano sites from a stable
canonical province roll. All of those families shape their columns before the
hydrology carve. The same shared path includes the small-world crater fallback,
and the relief, volcano and cluster ceiling, water and region queries
canonicalize signed images through the topology. Volcano distance, summit,
vent-centre and dry probes resolve the required owner image, so a cone crossing
an atlas seam shapes both sides. Bounded ravines run after those families and
before cliffs: canonical six-region cells are clipped at the atlas edge, every
member region stores the same selector, and the sampler resolves the strip's
nearest signed image (including a rotated direction) so the dent and its curve
agree from both sides of a seam. The cliff pass runs after the ravines: one
canonical 3x3-region cell owns a ridge, the final partial cell is clipped, and
a cell may be empty. Cliff cells must be dry and free of rivers, wetlands,
ravines and other surface landmarks; the post-hydrology check drops a cell
whose generated lake, ocean or channel would cut the ridge. A sphere cliff
column selects its canonical cell, resolves the nearest signed owner centre,
rotates the ridge direction and the cell-edge fade with that image, and is
applied after the hydrology carve as a projected roof. `SurfaceSampler` uses
the same cell gate for detailed columns, structure/sky queries and LOD.
Badlands and salt flats use canonical clipped cells too: the province distance,
noisy margin and badlands cell-edge fade resolve the nearest signed image, the
salt-pan level is read from the lowest actual base height and stored on every
member region, and the post-hydrology guard keeps standing water out of a
sphere pan. Generator 93 enforces one global rule in
`world/generation/landform_conflicts.*`: terrain landform instances (badlands,
salt flats, plateau, crater, volcano, oasis, swamp, marsh, ravine, cliff,
glacier) are admitted in that fixed family order and any later instance whose
seam-aware surface footprint intersects an earlier one is removed whole, along
with conflicting region flags. Region-local relief is admitted between
volcanoes and wetlands and cleared where it intersects an earlier landform.
Lake basins, deltas, polar caps and frozen covers stay outside that footprint
list. Wetlands use the same topology rules, and
deltas are tracked in the
[liquid revision v2 handoff](../../docs/handoff/liquid-revision-v2.md).
Saved maps drop the retired floodplain and mangrove feature bits on read.
Mangrove trees still use their habitat rules. The small-atlas, relief and cliff
fingerprints were rebased as their slices landed. The ravine and dry-cluster
slices have their own fixtures.

Cavern planning (`world/generation/caves/cave_plan.*`) derives a continuous
world-seed cave density field, lazy per-region chamber/junction/entrance
candidates and single-owner cross-region connections before any voxel is
carved. All coordinates stay canonical, queries use the topology's nearest
images and owner enumeration, and slab queries return nothing outside a
candidate's depth bounds. The planner stores no world-sized or saved state;
its terrain callback is pure and thread-safe, and `worldCaveTerrain` is the
macro region adapter. Entrances use one per-region roll, with a lower chance
on ordinary dry ground and a higher chance on hills, mountains, peaks and
steep slopes.
`world/generation/caves/cave_sampler.*` builds the solid cells to remove as
per-column disjoint air intervals: roughened overlapping chambers with rock
pillars/shelves, winding 2-4 tile passages, bounded-grade entrance routes and
dead-end spurs, protected floors/headroom, a rock roof, wet-bed/bank and
protected/lava/vent buffers, and topology-aware chunk/column fields. The
sampler keeps only a bounded owner-shape cache and per-chunk 16x16 tables.
`TerrainSampler::columns`, `LocationGenerator`, `ChunkManager` queries and
`TerrainEditTracker` consume the same intervals, so streamed chunks, unloaded
queries and saved edits agree on carved air. `World::ensureCaverns()` attaches
`caves::Fields` for generator 96+ on create/load and in `GameplayState`;
`WorldEntry` uses the carved mouth floor for spawn height.
`world/lod/cave_mesh.*` and `StructureLod` render visible underground slabs:
4-tile occupancy cells are flood-reachable from the camera, mouths and mined
edits, inward rock faces are meshed at spacing 2/4 with T-junction overlap, and
cave proxies share the structure upload budget with deferred retries and
handoff to detailed chunks. `appendWalls` classifies open-mouth cavern air as
a cavity before the exterior surface so entrance shafts keep their inward
walls and sky exposure. `world/lod/cave_lod.*` adds the far simplified cave
shell on the terrain-style 128–2048-tile patch lattice out to the preset view
distance (including the High preset's multi-kilometre range). It builds
conservative ellipsoid/capsule occupancy from planner region nodes and owned
connections, emits inward rock faces with the same cave vertex encoding, and
shares the structure residency and upload budgets; its per-region plan and
shape caches keep selection independent of voxel chunk fields.
`appendWalls` and `cave_lod` cache roof-aware sky and voxel block light in the
proxy vertex colours consumed by `block.frag`; cave light sources refresh when
`LightSourceRegistry` changes. `SkyDiffuseMap::exposure` and the block
shader's cavity-aware `surfaceDiffuseSky` return no diffuse sky well below
the exterior ground height, keeping newly loaded cave chunks dark until
their detailed diffuse volumes publish. `SurfaceSampler` refines surface
patches only around entrance openings. The F3 `DEV_BUILD` panel's
`Night vision` toggle feeds `u_viewer_vision` through `LightRenderer` and
lifts dark surfaces before fog without changing light voxels or saves.

The runtime `Reservoirs` ledger is created for a sphere and now has the full
generated
reach/basin budget alongside its
topology-aware local cells, rain, meltwater and phase state. Placed items,
loose drops and falling payloads use the oriented topology images described
above.

Sphere runtime fields use the same seam kernel. `world_weather::at` samples
cloud, precipitation, temperature offset and wind from the shared unit
direction with seeded 3D noise, drifts storms by rotating that direction and
returns chart wind through the projection Jacobian; `Sample::daylight` carries
`daylightFactor` from the local surface direction. `weather_history` cell keys
use `canonicalTile`. Cloud presentation follows the same rule:
`terrain_sky.frag` evaluates the cloud shape noise on the shared unit sphere
direction (`SkyState::cloudSphere`) instead of a two-dimensional atlas lattice,
because a rebase across a seam would otherwise switch to the `Rotate180` copy
of the noise and visibly move the clouds. Sky sun presentation follows the same
seam rule: `SkySunPresentation` keeps the sky-pass sun in the camera chart
frame, turns it with the 180-degree camera yaw rebase, and eases it toward the
local `sunInAtlasFrame` direction; `terrain_sky.frag` reads
`SkyState::localSun` so the sun and moon do not jump to the other side.
`Reservoirs` takes `SurfaceTopology`,
canonicalizes local cells and steps six-neighbour flow with the target
`SurfaceTurn`, rotating a partial-cell `fluid::Profile` for a turned image.
`ChunkManager` installs the live topology and canonicalizes its water
access/profile/source/sink helpers.
`SnowSettlement`, `precipitation`, `surface_ice::Simulation` and the snow/ice
chunk adapters canonicalize settlement and weather columns jointly (Torus
keeps its X-wrap/closed-Z settlement contract). `thermal::Query`, `RoomAir`,
`ThermalSourceTracker` and `SkyHeightMap::watch` use the topology; thermal
queries enumerate point images, room flood fill steps canonical cells and
accumulates geometry in one local image. The camera-centred `SkyOcclusionMap`
terrain raster samples its signed texels through `SurfaceSampler`'s joint
canonicalization instead of independent X/Z wrapping, so a camera beside a
sphere seam cannot read the opposite atlas corner as a false occluder.
`LightRenderer::bindOcclusionOrigin` also keeps the map's absolute signed
origin on a sphere: period-shifting it with `WorldWrap::relativeWindow`
selects the `Rotate180` copy of every column, so a map left over from before a
camera rebase would darken distant LOD until it rebuilt. `foliage_light::sky`
uses the same nearest-image rule. Camera-centred sky-occlusion structure/snow
image placement remains follow-up work.


Falling wood (`world/physics/falling_payload.*`) runs in the caller's chart.
Shock cells and settlement deposits canonicalize through `SurfaceTopology`;
saved checkpoints store a canonical pose, rotation and horizontal velocity;
`Simulation::rebase` applies a deliberate chart transform to live bodies when
the player camera rebases. Canonical chunk generation keeps trees in their
owning chunk: a sphere chunk image rotates the whole canonical chunk (trees
included), so `makeTreeColumn` adds no cross-atlas duplicate for a sphere.

The near chunk pass and the distant LOD placement are topology-aware.
`imageRelativeTransform` (`render/renderer_api.hpp`) places a mesh stored in
`[0,size)` at a signed chart origin and rotates it 180 degrees about its
vertical centre for a `Rotate180` image; the signed square has the same
axis-aligned bounds, so callers must not rotate only a corner. `GameplayState`
enumerates signed chunk images around the eye with
`SurfaceTopology::chunkImages`, deduplicates by signed image (never canonical
ID), and draws every required image from the shared canonical mesh and light
volume. A `Rotate180` image adds no mesh, light or region work: light-volume
binding stays canonical chunk-local. Distant terrain uses
`SurfaceTopology::patchImages` for every required signed patch image and
rotation; `TerrainLod::sphereViewLimit` clamps the sphere view/far plane so the
root ring fits inside one atlas period. `StructureLod` and the near shadow
caster pass use the same image enumeration.

Sphere LOD selection runs in the signed unwrapped chart on both axes
(`TerrainLod::select(..., sphere=true)`) and canonicalizes each result through
the joint `(blockX + blockZ)` parity rule; canonicalizing only X loses the
reflected Z partner and leaves seam-adjacent patches missing or wrong. The
2:1 balance grid must use floor-division cells for the signed axes:
truncation toward zero merges `-1..31` into one cell and can leave a >2:1
neighbour across a seam (visible T-junction cracks). The manager measures
distance and draws chunks through the nearest signed patch or
chunk image, and `DetailCoverage` admits columns with the same signed delta.
The detail coverage texture marks every required signed chunk image in its
window, so a near mesh suppresses distant LOD on both sides of a seam.
`terrain_lod` samples that texture with `v_position` and the signed
`u_detail_origin` window (the same frame `uploadCoverage` writes); the shadow
caster uses its light-relative copy of the same window. Material sampling uses
`surfaceMaterialPosition`, but coverage must not: `u_world_eye` is only the eye
phase modulo 128 tiles, so a canonical-coverage lookup shifts the discard mask
as the camera moves and leaves the LOD over detailed chunks. Detail
joins follow the same rule: the manager passes signed patch images and signed
detail columns, and `joinDetails` maps each tile through `canonicalTile` and
samples the detailed and LOD sides through their own signed image frames. That
keeps a seam-edge point inside the LOD patch (as the matching upper alias)
instead of resampling it at the identity alias. The `patchEdge` skirt discard
compares against the normal turned back into the drawn frame
(`surfaceTurnNormal(v_normal)`); comparing the canonical normal with the
eye-relative position culls the wrong side of a `Rotate180` image and leaves a
dotted crack along the seam.

`SurfaceSampler::canonicalColumn` is the two-coordinate sampling seam: a
sphere canonicalizes the pair through the joint parity rule (a torus keeps
independent X/Z wrapping). Every sampler entry point that takes both axes uses
it, so a LOD or join vertex on the closed upper alias `N` samples the
reflected canonical column instead of the opposite atlas edge. Sampling at
`x == N` or `z == N` with an independent modulo produced the large false walls
along the atlas and pole seams.

`ImageFrameUniforms` (`u_image_frame`) keeps triplanar weights, texture/noise
phases, cover, water/lava and normal maps in the canonical atlas for a rotated
image (`canonical = K - unwrapped` in XZ) and `surfaceTurnNormal` rotates the
normal-mapped result back. `SurfaceSunUniforms` (`u_surface_sun`) supplies the
spherical sun in the local atlas tangent frame through
`sphere_octahedral::sunInAtlasFrame`; shaders use it for normal-map sun facing
and direct sunlight, falling back to `u_sky_sun` when unbound. It is
canonical-frame for every image: geometric normals stay canonical (`a_normal`
is not model-transformed) and a `Rotate180` image must not turn the sun again,
or slopes facing the seam shade differently on the two sides. Distant
`terrain_lod` does not use the per-draw direction: `u_lod_sun_frame` carries
the canonical patch origin and atlas size, and the vertex pass evaluates
`sphereSunInAtlasFrame` (`shaders/sphere_sun.sh`) at every vertex, so a
2048-tile root patch cannot put one seam edge in daylight and the other in
night. Detail joins bind the same `u_surface_sun` at the join-window centre
instead of falling back to the global chart sun.
`FloraRenderer`, `TreeRenderer`, `ItemPresentation` and `visibleFarLights` draw
(or enumerate) their signed images through `chunkImages`/`pointImages`/
`patchImages`/`regionImages` and add the image turn to instanced yaw or the
free pose rotation. The player camera is a signed unwrapped pose that rebases
through the block transform, so the detail-join band and camera-centred
sky/glow/weather/occlusion windows still use `WorldWrap` around the rebased
canonical block. Their explicit double-buffered turn rebuild and the near/detail
join band remain follow-up work from step 6.

### X and Z wrapping

The world map is generated tileable on both horizontal axes: tile `(x, z)` and
`(x + W, z + D)` are the same column, where `W = world.width * 128` and
`D = world.height * 128`. Use `WorldWrap` (`world/world_wrap.hpp`, from
`World::wrap()` or `ChunkManager::wrap()`). Never clamp or skip X or Z at the
map edges.

- Stored coordinates (`ChunkCoord`, regions, edit keys, saved camera) are canonical, in `[0, W)` / `[0, D)`. Wrap the axis before any lookup or neighbor step (`wrapTile`/`wrapChunk`/`wrapRegion` and their `*Z` forms). Map-less fixtures (`width == 0`) disable both axes. Worlds saved before generator 31 (`WorldWrap::ZWrapGeneratorVersion`) keep a bounded Z; their `wrap().wrapsZ()` is false.
- Draws and culling use the copy nearest the render eye (`imageX`/`imageZ`).
  Mesh transforms and bounds are eye-relative. Voxel light and LOD patch
  maps use mesh-local coordinates. Cached texture windows keep their
  original anchors and rebase them with `WorldWrap::relativeWindow` for
  each consumer, including the light-relative shadow views.
- Terrain noise must repeat every `W` and `D` tiles: pass `TerrainNeighborhood::periodX()`/`periodZ()` to `SoilGenerator::field`/`sample` and to `gradientField`. A lattice that cannot be periodic (the rotated soil-choice field) blends across each seam. Weather plane waves and storm cells repeat on both axes; the opposite seasonal phases meet across the Z seam through `world_climate::seasonalOffsetWrappedC`.
- Distant terrain wraps on X only when `TerrainLod::wrapsExactly(W, viewDistance)` holds (width a multiple of 16 regions and the view plus two roots within half of `W`). Z does not need that alignment: the final root is clipped to the real depth (`Patch::zExtent`) and selected across the seam. Its children refine on the same lattice as the rest of the world. Other widths keep distant terrain bounded on X; their voxels still wrap.

### Ice Grave

The saved `polar_cap` profile selects Ice Grave before vegetation. Keep
selection and effect parameters in `assets/data/features/regional/ice_grave.json`.
The shared `features/ice_profile.*` sampler serves both world and worker
queries. See [feature authoring](../../docs/modding/features.md) for bounds.
The base
asset selects Torus candidate rows `H/100` at each pole whose generated
annual mean is below −15 °C. Generator 90 adds sphere worlds: candidate regions form a square cap
around the atlas centre (north pole) and the four atlas corners (south pole),
with a width of `PolarCap::sphereWidth(side)` (39 at a 512-region world,
matching the Torus polar-band area share, scaling with world size, rounded to
an even region count because both poles sit on region-grid vertices). Only
regions below the threshold are flagged.
The ordinary biome and features stay untouched. The flag raises a continuous
`features::polarWeight` column weight (full inside the flagged footprint,
tapering over one region outside it, using the shape's topology at seams). The
weight cools the final outdoor temperature toward `world.min_temp_c` on both
shapes, fades vegetation, flora and ground cover, freezes every occupied water
cell down to the bed (`ColumnGenerationInput::iceDepth`, widened past the old
127 m cap) and gives the snow ledger the full 16 m stock. `snow::polar::Baselines`
and `SurfaceSampler` share that calculation; generated chunks do not also write
the single feature-snow cap for those columns. Worlds with no qualifying
region have zero weight everywhere and generate ordinarily.

### Terrain detail

`TerrainLod::Quality::chunkRadius` is 4, 6 or 8 on Low, Medium or High.
Gameplay applies the preset on world load. The same radius drives chunk
requests, draw bounds and structure handoff. `DetailCoverage` admits columns
two chunks inside the draw radius and keeps uploaded columns through the
next ring. The outer ring supplies mesh neighbors.

Generator 25 (`WorldMeta::NaturalShapeVersion`) selects one-metre natural
ramps and their junctions through `world/generation/natural_shape.*`: a high cell is cut
only when its low neighbour and opposite landing agree. Generator 26
(`NaturalShapeRidgeVersion`) compares both shared edges in world space, so
ramps may meet each other at a ridge or meet a higher wall. Generator 27
(`NaturalShapeDiagonalVersion`) adds profile 24, a single-plane diagonal
corner ramp for cells that step down in both horizontal axes; a 26 world keeps
its block corners and a 25 world the narrower cube-landing rule. Generator 62
(`SphereNaturalShapeVersion`) enables the same rules on spheres. The sampler
uses canonical voxel heights for seam neighbours and rotates the profile
when queried through a turned image. Older sphere saves keep their cube
baseline so their chunks regenerate consistently.
`TerrainSampler::columns` stores the result in
`ColumnGenerationInput::groundShape`; `SurfaceSampler`, chunk generation, the
edit baseline, flora and trees all read the same field. `TerrainSampler`
memoizes the column heights used by the pure shape rule, and `SurfaceSampler`
keeps one sampler per region so a patch does not rebuild the shape caches per
column. Stepped `terrain_lod` patches draw the actual profile, corner diagonal
and rim height; they also draw the exposed part of a same-level cube
neighbour's face above a shaped top, which the cube path leaves to the shaped
cell. Coarse patches may simplify the interior, so keep their joins and skirts
consistent with the shaped near mesh. Structure proxies pass the ground profile
to the mesher when a wall rests on a partially occupied substrate cell.

### Lighting

Tiles carry two 4-bit light levels: `sun_exposure` (`SunLightPropagator`) and `artificial_light` (`BlockLightPropagator`). `LightVolumeManager` encodes both into RGBA8 volumes (R sun, G block light, BA block-light chroma) sampled by `shaders/block/block.frag`. Light changes go through `ChunkManager::markLightChanged` and never remesh.

- Emission is data: an optional `"light"` object on a block (`items/light_emission.hpp`: `enabled`, `radius` up to 8192, `falloff` exponent of `1 - d/radius`, `intensity`, `color`, `cone`). Items and entities must reuse `LightEmission`; a placed or carried emitter is a `LightSource` (`world/lighting/light_sources.hpp`) with a world position and a free direction.
- Near field: within `LightEmission::NearRange` (15) blocks, `BlockLightPropagator` flood-fills each emitter on workers from immutable per-chunk opacity snapshots. The effective distance is the straight line plus the path's detour and translucency excess, so open space is round and walls cast soft shadows. Contributions add up (capped at 15), like the per-pixel far term, so the two hand over without a seam. Spotlights leave their tile only through front-hemisphere faces. A chunk depends only on emitters in its 3x3x3 neighborhood. Colored light stores chroma in a side buffer only for chunks a colored light reaches.
- `LightSourceRegistry` indexes every emissive tile (and, later, entity lights) in 128-tile buckets, with `openFaces`: a light whose usable faces are all opaque is `sealed()` and emits nothing beyond its tile (no far term, glow, glare or shadow slot).
- Far field: `LightRenderer` sends far lights (radius above 15, within the view distance) with ready shadow maps to `u_lights` for `block`, `terrain_lod` and `foliage`, evaluated per pixel. `LightShadows` gives the most important ones cube shadow maps (budget by terrain detail: 4/8/16 lights, 3/6/12 faces rendered per frame) in one R32F atlas (`world/lighting/light_shadow_math.hpp` and `shaders/shadow_sampling.sh` share the face and tile conventions). Faces re-render when a light is assigned or moves, when `ChunkManager::meshUploaded`/`removed` reports geometry in its radius, and (at most once per second) when `TerrainLodManager::drawnVersion()` changes. Casters are the detailed chunks drawn this frame plus `TerrainLodManager::submitShadowCasters`. Pending and over-budget lights keep their voxel near field. The shader checks the emitter’s open faces before sampling its shadow map, so a ray cannot leave the lamp through an opaque neighbor. The caster pass skips the light's own tile, sized to include `ChunkMesher::SeamOverlap` (change both together); `shadow_sampling.sh` switches to a conservative 4x4 test where a caster hugs the light, closing the one-texel cracks that walls built right around a lamp leave at 45 degrees.
- Sky light under structures beyond the voxel range: `SkyOcclusionMap` (`world/sky/sky_occlusion_map.hpp`, published by `SkyHeightMap` from terrain, structure sky tops, edits and overrides) approximates voxel sunlight (`15 - distance to open sky`, by height) for `terrain_lod` and block-program draws without a light volume; `LightRenderer::setSkyOcclusion` uploads it. See `docs/handoff/structures.md`, step 2. Every program including `world_surface.sh` declares `u_sky_occlusion` (block stage 6, terrain_lod stage 7).
- Small lights beyond the voxel range: `LodLightMap` splats them into a 1024² (4 tiles per texel) glow texture around the camera, read by `terrain_lod` and by block-program joins and structures. A rebuild keeps only the nearest `MaxIncludedLights`, so a lava field or dense town cannot turn the 0.5 s refresh into a main-thread hitch, and only texels that hold a light are converted to half floats. Glare sprites for every unsealed light are one instanced draw in `DrawLayer::GAME_GLOW` (`RenderViews::Glow`); a shadowed light's glare hides when its cube shows an occluder right next to it.
- Every program that includes `shaders/world_surface.sh` must bind `LightRenderer::appendUniforms(list, Program)`, which picks the program's sampler stages; `TerrainLodManager::setExtraUniforms` takes the terrain_lod and block lists. Shadow passes use views from `RenderViews::ShadowBase`; `Renderer::beginFrame` orders `RenderViews::MaxShadowViews` of them before every other view each frame. Never let a view that samples the shadow atlas run before the passes that render it in the same frame: on RADV that crashes in `vkCmdBeginRenderPass`.
- Instanced foliage (plants, tree crowns) cannot bind per-chunk light volumes: the CPU samples direct sky and coarse diffuse through `SkyHeightMap` and lamp level and chroma from nearby tiles (`world/flora/foliage_light.hpp`, chroma from `BlockLightPropagator::chroma`), packing block light into `i_data3.y` and diffuse sky into `i_data4.x` for `foliage.vert`. Renderers get the propagator through `setBlockLight`; without it near-field light is white.
- Foliage and placed-item programs evaluate their local sun per vertex from the signed chart position and its image parity (`sphereSunForSignedPoint` in `shaders/sphere_sun.sh`, atlas size in `u_sphere_sun`). Their `u_world_eye` bindings must carry the **signed** eye XZ, not `surfaceEye`'s 128-tile repeat phase: the phase turned the reconstructed point into the atlas corner, so crowns and items stayed in that corner's polar day through a local night. Their normals already include the image turn, so they turn the canonical-frame sun the same way; using the camera-centred `u_sky_local_sun` made crowns and items shade differently after a seam rebase. `surfaceFog` takes the same local sun so distant hills do not retint from the presented sky sun. Foliage wind also uses the canonical atlas point: the signed gust lattice would otherwise jump to a different sway phase for every crown at the rebase.
- `skyAtTime(WorldClock::days(), seed, world.shape)` supplies the reference sun direction and sky-light strength to the sky pass and world shaders through `u_sky_sun` and the local presentation uniform. A sphere uses `world/climate/solar.hpp`: a spin-axis path around +Y with calendar declination, so time zones, seasons and polar day/night come from `dot(sun, surfaceNormal)`. A torus uses the original tilted great-circle path shifted by the major-angle time zone (X only, independent of Z); `u_surface_sun`, `u_lod_sun_frame` and `u_sphere_sun` carry the same per-draw, per-vertex and per-instance local sun. `skyAtTime` without a position is the X=0 reference; local torus sky is sampled at `world_time::localDays`. The cycle scales existing sky exposure on the GPU and leaves the voxel sunlight sweep and artificial lights independent of the clock.
- Diffuse skylight (`docs/handoff/diffuse-skylight.md`) samples a worker-local `sky::DiffuseSkylight` field and uploads it beside cover density in the existing cover-volume page (R cover, G diffuse, B direct, A ready). `DiffuseVolumes` refreshes chunks after column changes and runs on the world pool; shaped and compound cells trace from a free point in their own air, and flat/sloped/vertical faces sample the adjacent air cell rather than a solid cap. Rim softening and the daylight colour-ramp scaling live in `shaders/block/block.frag` and `shaders/world_surface.sh`. `SkyDiffuseMap` is the camera-centred coarse estimate for terrain LOD, joins, structure slabs, foliage and items: `SkyHeightMap::updateOcclusion` builds it with the direct occlusion map, `LightRenderer::setSkyDiffuse` uploads it to `u_diffuse_map` (block stage 7, terrain_lod stage 9), and `foliage_light::sampleSky`/item probes read the CPU map. `Source::coarseSkyCells` supplies 4-tile structure occupancy; sources without it fall back to conservative columns.
- Sky light is moving to the sky heightmap (`SkyHeightMap`, `world/sky/sky_height_map.hpp`: terrain, trees and other structures through `structure_voxels::Source::skyTops`, `TerrainEdits`, and saved overrides) as its source of truth, so the ground no longer waits for the slabs above it: see `docs/handoff/sky-light.md`. Sky light is overhead only; sun direction is for rendering (shadows, normal maps). `SunLightPropagator` seeds direct light from it (a slab starts from the heightmap unless the slab above is loaded), so it never requests sky slabs, and spreads without waiting for neighbours being generated (a missing neighbour's halo comes from the heightmap; halos are assembled on workers from shared per-chunk opacity snapshots). Without a map (headless fixtures) it keeps the old full-column sweep and waiting. Every opacity change to a Ready chunk must reach `SunLightPropagator::markColumnDirty` (`WorldEditor` does), or the snapshots go stale. Gameplay "direct sunlight" is `SkyHeightMap::directSky` (0-15, attenuated by translucent tiles), never `Tile::lightLevel`. A new structure kind must answer `skyTops` exactly and cheaply.
- Gameplay light queries (how much and what colour of light reaches a position, loaded or not) are planned after the day/night cycle. Their sky input is `SkyHeightMap::skyAt`: see `docs/handoff/light-query.md`. Tiles hold only the voxel near field; do not build gameplay on `artificial_light` alone.
- Scaling to many far lights (e.g. ~100 lighthouses across a large map): current limits and planned fixes are in `docs/handoff/far-light-scaling.md`.

### Flora

Ground cover (grass) and plants follow `docs/handoff/flora.md` (its Progress section lists what exists). Neither is a block: a solid tile above the generated surface counts as a player edit and a distant structure voxel. Ground cover is per-tile data (`Tile::cover`, `coverState`) on the soil tile it grows on; plants will be per-chunk instances.

- Cover never changes `isSolid`, opacity, sunlight or `ChunkManager::isEdited`. Generation puts it on the surface topsoil tile (`GroundCoverGenerator`, `TerrainSampler::soil`); `WorldEditor` clears it on material or shape changes and under placed blocks. Edits and cover regrowth accept any soil block, including exposed base soil and base-only soils such as peat; keep generation's topsoil-only selection unchanged so generator output stays compatible.
- Covered faces carry the overlay in `BlockVertex` `u`/`v`/`tint` (see `ChunkMesher::build`); any other producer of `BlockVertex` for the block program must write `u = -1`. Density comes from the `u_cover_volume` page beside each light volume page; every block-program draw must bind a sampler at `LightVolumeManager::CoverStage`.
- Distant terrain draws cover from `TerrainLod::Mesh::covers` (`u_cover_map`, stage 6) built by `SurfaceSampler::cover`; stepped LOD wall vertices store their column top in `u`. Keep `ground_cover_climate::at` the single climate source for tints so the detail/LOD hand-over matches. The coverage map also builds a linear signed-distance canopy field (`u_canopy_map`, stage 10) that fades the LOD grass lift in over `CanopyFadeTiles` outside detailed columns; `FloraRenderer` caps its outer blade band before that hand-over and skips chunks the terrain LOD is drawing. Every smooth patch spacing carries the canopy lift in tangent Z; `TerrainLod::Quality::grassLodDistance` (768/1024/1400 m) fades it with `u_canopy_range`. The same vertex pass passes dense-grass canopy strength in `v_canopy` (derived from tangent Z); `terrain_lod.frag` blends the grass palette (`u_grass_canopy`/`u_grass_tip` from the first dense-grass recipe) and periodic world-space mottling onto raised top faces, so the grass landscape follows hills exactly and never uses detached cards.
- Ground cover ids are saved raw in tiles: keep new `ground_covers` files after existing ones.
- Plants are `FloraInstance`s in a per-chunk `FloraLayer` (`ChunkManager::flora`/`setFlora`, signal `floraChanged`), produced by the chunk job with `generateFlora` (`world/flora/flora_generator.hpp`). Generation must stay a pure function of world coordinates and the seed: neighbouring chunks decide border plants independently (large plants by the local outranking rule within `FloraSpeciesTable::reach()`), and X-periodic hashing keeps the seam invisible. Layers are immutable: replace them, never mutate a shared one. Flora ids are saved raw: keep new `flora` files after existing ones.
- `FloraRenderer` draws plants instanced (`shaders/foliage/`), meshes from `FloraMeshBuilder`; see `docs/handoff/flora.md` section 9 for limits and the smoke-test switches.
- Game time is `WorldClock` (`world/climate/world_clock.hpp`, saved as `worldDays` in `world.json`). Plant stages are analytic in the clock's day; `FloraSimulation` advances layers lazily (on load and in a slow sweep): dead plants are removed, populations continue only through seeds (dropped once per seeding cycle, germinating against local crowding toward the generated density; deterministic and deduplicated), chunks unloaded for a year or more are re-sampled at equilibrium (`regenerateFlora`, epoch-salted placement with fixed cluster patches), harvests regrow, and cover regrows on exposed soil. Natural cover regrowth uses a saved `Regrowing` leaf event from a bare start through tiny roots to full cover and blade height; remove it when the tile reaches its target density. Never tick plants per frame or per day across the world. Large plants need level ground under their footprint and nothing rising beside it, and `FloraMeshBuilder` keeps their canopy within the footprint plus 0.3 m. Rare species are data (tiny `density_per_100m2`; `persistent_sites` keeps their sites across epochs by placing them with the unsalted seed, `FloraGenerationInput::clusterSeed`).
- Modder-facing documentation of the data formats is `docs/modding/plants.md`: update it with any change to ground cover, foliage material or flora schemas.

### Climate and calendar

`world/climate/world_calendar.hpp` derives the display date from `WorldClock`'s
fractional days: day 1/month 1/year 1 at elapsed day zero, 30-day months and
a 360-day year. `world/climate/world_climate.hpp` treats the generated
`Region::temperature_c` as the annual mean at that region's surface and adds
the annual curve, the daily range and a local lapse-rate correction. Region row
0 is the northern pole; month 1 is northern midwinter. Seasonal amplitude
vanishes at the equator so wrapped X and equator sampling stay continuous.
Keep the generated temperature as the generation and tint baseline; weather,
snow and ice consume the dated sample instead of baking seasons into terrain.
`world/climate/local_time.hpp` derives local solar time from position. On a
sphere the offset is `-longitude/(2*pi)` converted to hours, with +Z as the
reference meridian; it is continuous per tile so walking never steps at a
region edge. On a torus the offset is `-X/W` turns converted to hours, with
X=0/W as the reference meridian and the preview's major-angle phase; the whole
tube at one X shares a zone, so it is independent of Z and continuous across
the X seam. The antimeridian is at X=W/2. `world_climate` peaks its daily
curve at local afternoon. `world_weather::Sample::daylight` uses the local
torus sky too; `skyAtTime` torus values are the reference-meridian sky and
callers at a position sample local days. `world_solar::torusLocalDirection`
and `shaders/torus_sun.sh` shift the reference sun by the same major angle.
The time panel shows local date/time first and global time second, while
`WorldClock` stays the only saved time authority. Plant, weather and snow
cadence stays on the global 24-hour clock; no separate local-night event path
is needed. `WorldClock` is the single live
clock. In-world time acceleration is capped at
`WorldClock::MaxGameplaySpeed` (x1000); one real second then covers 5h33m of
game time and one game day takes 4.32 real seconds. `advanceGameplay` also
limits a single update to that one-second advancement, so a long hitch cannot
dump hours into the liquid ledgers. Offline simulation such as planned NPC
world history uses `setOfflineSpeed`/`advance` and is deliberately uncapped.

`items/thermal_emission.hpp` defines signed block and item heat (`delta_c`,
`radius`, `falloff`) and the optional thermostat (`mode: target`, `target_c`,
`deadband_c`, `gain`, `min_delta_c`, `max_delta_c`). `world/climate/thermal_sources.hpp`
indexes placed block sources (kept in step by `thermal_source_tracker.hpp`) and
movable item sources; `world/climate/local_temperature.hpp` combines the dated outdoor
sample with nearby sources using distance falloff and loaded voxel barriers.
`world/climate/room_air.hpp` adds connected indoor air: sheltered non-solid cells are
flood-filled in a bounded window, faces to outdoor/water/unloaded cells are
leaks, and solid faces exchange heat with a finite wall store. Air and wall
temperatures advance at the room cadence, not every frame. A thermostat's
command is `clamp(gain * (target - room), min, max)`, with a zero-command
deadband and clamp anti-windup; it uses the connected room air, not a single
point sample. Room air replaces the outdoor-plus-source sum in the local query,
and the same local °C feeds snowmelt. Item sources and significant room heat
stores persist in `thermal_sources.dat`. Dated `RegionalHeat` entries are for
large sources that cannot be sampled in detail; a producer shares its `key`
with the local source and the detailed registration wins, so a source
contributes once at the handover. `docs/modding/temperature.md` is the data
reference.

`world/weather/world_weather.hpp` adds the regional weather sample. Cloud cover,
physical precipitation (mm/h rain equivalent), a separate visual particle
density, a temperature offset and surface wind are a seeded, model-versioned
field over world position and world days. Spatially coherent plane waves wrap
exactly in X; region-centre values use the same bilinear wrap/clamp blend as
climate. A 1 °C freezing band derives `Clear`, `Cloudy`, `Rain` and `Snow`;
`Snow` begins at and below the halfway point. Use `world_weather::at` for
resulting outdoor °C, not the climate baseline alone. The sky draws a
cel-shaded cloud volume centred on Y 1536 using `CloudWindow` and
`SkyState::cloudDrift`. The cloud pass tests terrain depth without writing it.
Above the rain base it draws after precipitation. `WeatherRenderer` adds near rain/snow as world-space instanced
billboards in `RenderViews::Weather`. Wind translates clouds along the ground
plane; cloud and particle drift integrate wind on the CPU rather than
multiplying the current wind by elapsed time, and presentation uses a visual
clock capped at 5× game speed so debug time acceleration does not spin the sky.
Cloudiness and precipitation presentation stop when the clock is paused.
Near flakes and the distant curtain tint by the weather sample's local
`daylight`, not `sky.sun.w` (the reference meridian's daylight, which stays 1
through a sphere's local night and left precipitation as a bright white haze).
`precipitation.hpp` traces down through solid geometry using the sky height
as an overhead bound. Near particles and active snow share that query. Snow
uses the physical rate and world clock, feeds `SnowSettlement` and stores its
bulk volume and unrouted meltwater in `snow.dat`. The geometry projected by
`SnowCover` belongs to the environment, so it does not overwrite ground
cover, plant instances or player edits.
`ANYM_WEATHER_FIXTURE=1` adds session-only time jumps, a presentation force and
site teleports. `ANYM_WEATHER_DEPOSITION_FIXTURE=1` lets the force drive the
physical sample as well. The force resets on reload and its deposits persist.
`polar_snow.hpp` samples the generator 28 starting packs. The snow owner
reproduces untouched vertical intervals, saves changed runs and completely
removed footprints in `snow.dat` v6 together with local, explicitly tracked
weather footprints, and publishes only resident exact geometry. `WorldEditor::removePiece` checks the
projected cell revision and routes pack excavation back to the snow owner.
Terrain LOD reads
immutable pack cap summaries. Loose snow on the ground and roofs uses
structure proxies with clipped horizontal intervals. Exact geometry stays
with SnowCover and the ledger stays with SnowSettlement. SkyHeightMap keeps
the raw terrain top used by snowfall separate from the derived snow opacity
used by lighting. See steps 13–14 in the
[weather handoff](../../docs/handoff/weather.md).

### Water and partial solids

`world/hydrology/fluid_cell.hpp` turns the shared `CellGeometry` into a water profile:
cumulative free volume per height, the sealed ceiling of the bottom free run,
and each face's open area and lowest opening. Local water units are absolute
volume (255 per cubic metre), so a half-free cell holds at most 128 units.
`ChunkManager::fluidProfileAt` supplies profiles to `Reservoirs`; local flow,
reservoir cut-fill and river-intake fill compare water levels and check the
shared face opening. A full cube remains a complete barrier. Partial solids
join the water space only in new ledgers: `RSVR` v10 stores the flag, and v9
or older keeps the old whole-cell barrier rule. A player-placed partial solid
inside projected water also stays a barrier until it carries a local credit.
Chunk projection uses the geometry level, the mesher clips exposed water side
quads against both cells' openings, and camera submersion tests the solid
geometry. Sealed upper pockets are reported but not filled in V1.

`Reservoirs::BasinSurvey` admits a dug receiving hollow in bounded sections:
it keeps its climb route, admitted columns and sample cache between updates,
adds a column behind a saddle only with that sill, and refuses a wall above
the head or an unknown frontier. `ChunkManager` owns the pending surveys and
`WaterWorkLimits` (survey sites/fresh samples, trace cells, local flow visits
and drain moves per update). The occupied breach is served first and other
sites share the remainder. A player edit bumps the terrain revision and drops
affected surveys; a published slab drops surveys it overlaps, so stale work
cannot deliver after a plug. Channel mouths keep measured openings and
per-second rates for their selected receiver. A finite inland cut fills its
receiving hollow through local cells rather than being treated as runoff.

`Reservoirs` owns the phase ledger beside the liquid: a `PhaseKey` is a
standing body or one local cell, and `PhaseState` stores frozen water
equivalent (same 255-per-cubic-metre units), signed residual progress and the
last applied day. `freeze`/`thaw` and their local variants commit the liquid
debit and frozen credit in one snapshot; thaw overflow becomes accounted
disposal, and `clearLocal` books excavation separately. `adoptLocal` gives
legacy independent water one ledger owner before a phase change. `RSVR` v11
persists phases, the removed-ice total, the exact cm³ conversion remainder and
dated input cursors; older ledgers restore with no ice.

Generators 88/89 use `GLACIER` for curved ice ridges and mounds on land and
at sea. The central region owns the footprint. `TerrainSampler` raises the
ground and supplies solid ice down to the original bed. Broad terraces
hold up to one metre of seasonal snow and pointed crests shed it. Use the
underlying ground for slope checks beside ice and stepped LOD faces for
the walls.

Feature `ICE_SHEET` and `SEA_ICE` columns are written by
`LocationGenerator` as ordinary ice blocks with a snow cap. Generator 30
uses the same curved margin as terrain LOD and extends thin sea ice across
ocean water inside adjacent land regions. Stored chunks reconcile the
previous shelf as they load and preserve explicit voxel edits.
`world/hydrology/surface_ice.hpp` adds the
remaining seasonal/target surface ice. `SurfaceIceState` names
its liquid owner (body, reach or local cell), the top water cell, frozen water
equivalent, signed sub-stage progress, the captured mean waterline, visible
thickness, the 5/10/25/50/75/100 cm stage and freeze-through/stranded flags.
`freezeSurface`/`thawSurface` debit or credit the owner and publish ice in one
snapshot; reach ice is supplied by flow as an accounted input. `RSVR` v12
appends these records, and v11 or older loads with none. `IceCover` projects
the ledger through `CellGeometry` into the environment map; chunk meshes skip
covered water tops and suppress the animated river surface. Distant terrain
reads the same ledger through `SurfaceSnapshot::ice`, uses the ice block
material and hides water under the lid. The permanent feature ledger is
populated for spheres too: `Regional::update` evaluates the same
`iceFeatureDepth` rule over the region flags, resolving signed neighbours
through the atlas topology so sheets and coastal shelves continue across
octant seams; `regionalFeatureDepth` blends that snapshot at a tile for the
LOD. Surface ice is never written into ordinary chunk saves or solid edits.
Gameplay advances at most 128 nearby footprints in each thermal slice and
publishes the changed lid geometry together. An unloaded lid keeps its saved
mass and distant surface. Generated bed-fast water columns provide ordinary
solid terrain and no mobile baseline. Their excavations stay in the terrain
edit path, and a new wet surface can form if an actual mobile source reaches
the excavation.

`Reservoirs::applyInput` is the dated weather boundary: a `WaterInput` names a
local cell, body or reach and is ignored when its key repeats for that
receiver. `pendingInflow`, reach delivery holds and `Disposal` account for a
full or unresolved destination. `addMeltwater` converts bulk snow cm³ and
`addRain` converts liquid cm³ with `InputRemainderDenominator = 5,000,000`, so
sub-unit events accumulate. `precipitation::reconcile` calls an optional rain
callback only for rays hitting existing liquid; `GameplayState` sends those
and `SnowSettlement::meltwater` through the boundary, keeping unloaded
receivers pending and treating top-of-world melt as outflow. See step 18 in
the [weather handoff](../../docs/handoff/weather.md).

### Trees

Trees follow `docs/handoff/trees.md` (its Progress section lists what exists); modder docs are `docs/modding/trees.md` (update with any `Tree` schema change).

- `Tree` (`items/tree.hpp`, `assets/data/trees/`) shares the flora placement parser (`flora_json::placement`) and foliage materials. Tree ids are saved raw: keep new `trees` files after existing ones.
- Trunks and limbs at least `TreeVoxelRadius` thick are living wood: blocks with `natural_growth` (`naturalGrowthBlocks` gives the id set). Core and bark share ownership and support rules. Edit detection treats crown wood as air and root wood as its displaced substrate. Player-placeable logs and planks use other block ids.
- Ordinary trees reach at most `TreeMaxReach` from their anchor (generation reads terrain only within one region of a chunk); massive trees are landmarks placed from a world-wide list (`placeTreeLandmarks`).
- Each tree is placed and built (`generateRegionTrees`, skeleton included) from the inputs of the region holding its anchor. Chunks wait for those region sets through `ChunkManager::prepareTrees`/`treeColumn`, so neighbours agree on skeletons. `tree_wood_lod::columnVoxels` adapts ordinary and landmark wood to the shared structure voxel column.
- Landmark wood is drawn at distance as structure voxels: `TreeRenderer::landmarkVoxels` turns each landmark into a `structure_voxels::Source` (`tree_wood_lod::voxels`) for `TerrainLodManager::setStructures` (`StructureLod`), and those landmarks' crowns skip bark prisms (`Detail::DistantCrown`). Any generated structure is drawn this way: implement `Source::rasterize(level, slab)` (see `docs/handoff/structures.md`); `StructureLod` plans full tiles or 2x/4x cells per slab by distance, rebuilds only the slabs whose level or revision changes, draws coarse slabs merged per group of 4³, and supplies distant sky shade through the source's `skyTops` projection. Report `occupancy()` and `changedSince()` too: both bound the work.
- Far forests and large flora are billboards: one low-priority region job captures the terrain once, then `regionBillboards` (placement only, same positions as full generation) and `regionFloraBillboards` (large footprint species, deterministic matching chunk generation) fill `ChunkManager::RegionBillboards`. `TreeRenderer` requests the sets and draws tree billboards; `FloraRenderer` draws large-plant crossed-card billboards out to 600 m, both with a fade-in (`i_data3.w`) that complements their detailed fade-out. Small flora species do not get far billboards.
- Crowns (foliage, branches thinner than a block) are drawn by `TreeRenderer` with the foliage program in tree mode (`u_foliage.z = 1`). Ordinary trees share skeletons per species variant and quarter turn (`TreeSpeciesTable::variant`), so their crown meshes are shared and instanced; keep `TreeSkeletonInput::rotation` and the foliage shader's yaw convention identical. A crown already drawn as a Near/Far mesh with its wood keeps that detail while its wood chunk is remeshing; a distant whole-tree mesh stays (bark prisms included) until every chunk of that wood is drawn, and the near crown builds while it is still shown. Otherwise a cut, a stream-in or a seam rebase visibly changed crown shape and shading, or showed a near crown with its trunk missing.
- During play `TreeSimulation` grows wood in loaded chunks (through `WorldEditor`), turns wood removals that sever a branch or trunk into cuts, and plants trees (debug tool). A severance smaller than the fall threshold (vertical rise under 6 m, limb mesh under 4 m) is only a notch: no cut record, no falling body, and the tree regrows the removed block. Larger cuts follow `cut.fell`: they fall as a physics payload (`falling::Simulation`) or settle onto the stump (massive trees: a copy of the pruned part one tile lower, `TreeSegment::appear` at the cut). Wood a cut changes is rasterized per chunk on the pool and applied over the following updates. Cuts and planted trees live in `TreeOverrideMap` (`ChunkManager::treeOverrides`, saved in `structures.dat`); change them only with `setTreeOverrides` plus `updateTree`, so tree sets, columns and in-flight jobs follow. Skeletons with cuts must come from `applyTreeCuts` in record order.
- Massive trees span hundreds of thousands of chunks: never rasterize or allocate a whole tree's wood box at once. Work per chunk or slab (`TreeSimulation` clearing queue, `structure_voxels`), keep crown meshes on the pool (`TreeRenderer`), and check costs with `tree_benchmark` (`docs/handoff/trees.md`, "Massive tree performance").
- Massive species are immortal. Shallow subsurface roots use a separate skeleton and bounds so their shape never renumbers saved crown cuts. Root replacement only occurs in natural soil or rock. Chunk metadata tracks displaced substrate, ownership and player terrain edits.
- Chunk jobs stamp level-zero structure voxels only into air and share their exact `Source::skyTops` projections with the sky heightmap. Register other generated kinds through `ChunkManager::setGeneratedStructureKinds` with their horizontal reach. `placeTreeWood` uses the same stamp for initial tree placement. The chunk's `TreeStamp` (day and `TreeVersion`) is saved in the FLOR blob header. Bump `TreeVersion` for changes to existing crown skeletons, rasterization or placement.

## Persistence

Each world is a folder `saves/<seed>_<YYYY-MM-DD_HH-MM-SS>/` (see `world/save/save_catalog.hpp`):

- `world.json`: `WorldMeta` (format/generator versions, master seed,
  dimensions, world shape/projection, timestamps, camera). Require the current format (6)
  and generator (92), explicit shape and projection. Sphere requires square
  dimensions and projection 1. Torus requires projection 0. Reject other
  versions before loading the map or ledger and before publishing metadata.
  Camera positions and chart-relative yaw are saved in the canonical
  frame.
- `world_map.dat`: `world_map_codec` sections `GENS`, `RGNS` v4, `RIVR`, and required
  `FGEN`, `FSET`, `FINS` v1. FGEN requires operation suite 4 (water, climate
  and regional composition profiles). Recompile the saved generation rules against
  verified dependencies and check the shape, seed and dimensions before
  replaying hydrology. See [Gate C](../../docs/handoff/feature-sets.md). `RIVR`
  v2 appends one per-point image-frame byte for oriented sphere river paths;
  v1 stores unframed paths. Both topologies rebuild hydrology on load.
  Preview meshes are not stored.
- `items.dat`: `items_codec` sections `ITEM` v1, `PLAC` v2 and `DROP` v1. `ITEM` stores the next item/inventory/action ID counters, unique item records (definition key, count, optional durability/quality/charges, owner, physical holder, location and action claim), inventory records with ordered stack IDs and weight capacity, one cargo slot per holder and anatomy equipment slots. `PLAC` stores the next placed ID and revision counter, canonical snapped/free placed records (including half-tile offsets for centered placement), construction site progress, support references, and composite group links; every composite part is its own record. `DROP` stores next drop/operation IDs and revision, free loose-drop poses, Falling/Settled state, motion and the support operation/source. Missing files are empty; malformed data throws. It never stores ECS/Jolt/bgfx/Luau handles. `save_catalog::readItems`/`writeItems` own the file; the overloads with placed records and loose drops write `ITEM`, `PLAC` and `DROP` atomically.
- `actions.dat`: `actions_codec` section `ACTN` v1, the shared action service's next ID/revision and persistent action records (actor, stable action/tool/target/station/recipe keys, total and completed work, work rate, next deadline, tool tier, skill, resolved input claims and outputs). Missing files are empty; malformed data throws. Item reservations referenced by these records remain in `items.dat`; a restored active action with missing reservations becomes interrupted. No ECS/Jolt/bgfx/Luau handles.
- `regions/r.<x>.<z>.dat`: `region_file` sections `CHNK` (one `chunk_codec` blob per chunk, local index `slabY*64 + cz*8 + cx`; v7 stores sparse pieces and generated-piece removals, while v6 omits that table when empty; both store palette water eligibility, sparse tile shapes, root substrate and edit metadata), `TOPS` (column ceilings) and `FLOR` (one v3 `flora_codec` blob of plants and the chunk's `TreeStamp` per saved chunk, same index; missing plant lists or stamps regenerate once).
- `terrain_edits.dat`: `terrain_edits_codec` section `EDIT` v4, the world-wide index of edited chunk columns that distant terrain shows (`world/editing/terrain_edits.hpp`). It includes ground and above-ground structure shapes, generated structure suppression masks and caps for edited reservoir columns. Region files hold the authoritative tiles.
- `water.dat`: authoritative `RSVR` v16 section with standing volume, local cell credits (absolute volume units, 255 per cubic metre), river holds, the budget clock, certified surface breaches and dams (including their upstream masks, closure and reopening times and submerged openings), spring closure and reopening times, detached lake compartments, dug channel paths, their measured mouth openings and residual delivery, and arrivals, the partial-cell water flag, freeze/thaw phase state, removed ice, the exact cm³ conversion remainder, dated input cursors and per-column surface-ice records (owner, waterline, thickness, stage, progress and flags). Load it before requesting chunks. The chunk codec omits projected water and projected ice. See [water](../../docs/handoff/water.md#5-add-local-finite-volume-flow-and-edited-connections) and step 18 of the [weather handoff](../../docs/handoff/weather.md).
- The `LAVA` v2 section of `water.dat` stores volcanic crater volume and
  storage bands, recorded mouths, local deposits, cooling deadlines and
  cumulative converted or buried volume. Chunk tiles project molten fill
  after load. Cooled basalt is ordinary piece geometry. See
  [liquid revision, step 6](../../docs/handoff/liquid-revision.md#6-add-a-finite-volcanic-release). `RSVR` and `LAVA` reject other section versions.
- `light_sources.dat`: `light_sources_codec` section `LITE` (v2: position, block id, open faces), the world-wide index of emissive tiles (see Lighting). Also derived.
- `thermal_sources.dat`: `thermal_sources_codec` sections `HEAT` v1 (movable item heat/cold sources: position, item definition name, handover key, carried flag) and `ROOM` v1 (significant connected-room air and wall heat stores: representative cell, °C, last-applied day). Block sources are derived from tiles. Emission values and thermostat mode/target come from the definitions on load; rooms that returned to the ground baseline are omitted.
- `snow.dat`: `snow::SnowSettlement` `SNOW` v6 stores bulk volume, unrouted meltwater, weather cursors and local weather footprints. Reject other versions.
- `sky.dat`: `sky_codec` section `SKYO` v3, sky heightmap overrides (`SkyHeightMap`, `docs/handoff/sky-light.md`): tile columns whose loaded tiles differ from terrain, trees and `terrain_edits.dat` (holes dug into tree wood). The rest of the heightmap is rebuilt on load. `GameplayState` writes it with `terrain_edits.dat`.
- `structures.dat`: authoritative `TREE` v4 and `VOXL` v3 sections (tree overrides and per-kind voxel and piece overrides). Region `STRB` records the structure baseline for each saved slab so chunk loading can reconcile a new revision with the saved tiles.

Every sub-seed derives from `WorldGenSettings::seed` through `WorldGenSettings::fromSeed`. Bump `WorldMeta::GeneratorVersion` when chunk generation output changes.

`LocationManager` owns region residency. With a `RegionStore` it opens a region asynchronously and registers its chunks with their saved blobs; `ChunkManager` decodes those chunks instead of generating them. Unloading snapshots chunks whose `persistDirty` flag is set and queues a write. In play, regions unload gradually (`onPlayerRegionChanged` -> `update()`, whole chunk columns within `LocationManager::UnloadBudget` per frame, each snapshotted as it goes); a region loaded again meanwhile, and `saveAll`, finish it first. A new region ring is not registered while `LocationManager::MaxUnloading` regions are still unloading; the latest requested ring loads once the backlog drains, which bounds the registered chunk-handle map during fast travel. Per-chunk `removed` listeners must stay cheap: defer per-column work to the next update (as `SunLightPropagator` does). `RegionStore` runs at most one job per region at a time and keeps recently released regions warm in RAM. Callers of `ChunkManager::request` never see where data came from.

- Distant terrain shows edits through `TerrainEdits`. Each edited column stores its ground and water, additions and replacements above the generated surface, and suppressed generated structure voxels. `TerrainEditTracker` recomputes columns from `WorldEditor::blockChanged` and from saved chunks that differ from generation (`ChunkManager::isEdited`). Edits that bypass `WorldEditor` appear in the index after their chunk reloads. `GameplayState` writes `terrain_edits.dat` during autosave and on exit.
- Lighting is derived and never saved. `SunLightPropagator` and `BlockLightPropagator` writes must not set `persistDirty`. The one exception is `light_sources.dat` (`light_sources_codec`, section `LITE`): a derived world-wide index of emissive tiles (position, block id, open faces), so lighthouses and towns glow while their regions are unloaded. Emission values are re-read from block definitions on load, and chunk loads reconcile the index. `GameplayState` writes it with `terrain_edits.dat`.
- Block ids are assigned in data-file order and saved raw, so new block files must sort after existing ones (e.g. `blocks/test_light.json` after `blocks/soils.json`) or existing saves remap.
- Gameplay edits to tiles must go through `withChunkLocked` followed by `ChunkManager::markModified`, so the chunk is saved and remeshed. Prefer `WorldEditor` (`world/editing/world_editor.hpp`) for block placement and removal: it also remeshes border neighbors, raises column tops and recomputes sunlight.
- `GameplayState` autosaves one region per frame every 300 s. Its destructor saves every region, flushes the store and writes `world.json`. Keep `regionStore` declared before the chunk systems that use it.
- New persistent data (units, factions, history) goes in a new fourcc section in the owning file. Use `world_map.dat` or a new root file for world-scope data, and region files for region-scope data. Older readers keep unknown sections untouched and write them back. Add round-trip and malformed-input tests under `tests/unit/game/world/save_codec_tests.cpp` or `tests/integration/region_persistence_tests.cpp`.

## Build & Validation

From the repository root, run `cmake --build build --target app --parallel`. Create a world, enter gameplay, move across chunk boundaries, and return through the affected states. For persistence changes, also travel 3+ regions away and back, leave with Escape, continue the world from LOAD WORLD, and check `saves/` for leftover `.tmp` or `.corrupt` files. For generation changes, record seed and settings so failures can be reproduced. Check cancellation and exit during background work, and inspect lighting and mesh seams for voxel changes.
