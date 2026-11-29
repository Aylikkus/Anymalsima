# Jolt integration plan for walking and falling wood

Implement two consumers of Jolt 5.7.0. The developer walk probe must traverse the same terrain and break the same weak ice as it does today. A severed trunk or branch must leave the standing tree as a visible moving mesh, fall under gravity, damage blocks at successive impacts, and become ordinary tiles once it has come to rest. The landing must work even when the player stays at the cut and the ground below has never been loaded or saved.

Use this plan for the first implementation. The earlier physics handoff gives the longer-term rationale. Character gameplay, combat, ragdolls, explosions, buoyancy and automatic structural collapse are future work. A one-block payload is a test of the same fall path, with tree cutting as its first gameplay entry point. [Physics design](physics.md) · [Tree cutting](trees.md) · [Tree lifecycle](tree-lifecycle.md)

## 1. Build a headless physics target

- Use the existing `external/JoltPhysics-5.7.0/Build` with `add_subdirectory(... EXCLUDE_FROM_ALL)` in the root CMake file. Add the directory name to the README dependency list. Upstream builds its samples and unit tests only as a top-level project. Its rigid-body solver works with the optional DX12, VK, MTL and CPU **compute** backends disabled. Align the MSVC runtime with the application and turn off Jolt's IPO and flag overrides unless the parent build enables compatible settings. [Vendored build options](../../external/JoltPhysics-5.7.0/Build/CMakeLists.txt) · [Upstream release](https://github.com/jrouwe/JoltPhysics/releases/tag/v5.7.0)
- **Default x86 build: `USE_AVX2=ON`.** Keep the vendored cache default, enable `DOUBLE_PRECISION`, and leave AVX512 off. A packager must be able to use `-DUSE_AVX2=OFF` in a separate build directory. For an SSE4.2 compatibility binary also disable `USE_AVX`, `USE_FMADD`, `USE_F16C`, `USE_LZCNT` and `USE_TZCNT`. Inspect the actual compile commands on each target architecture. Jolt exports both instruction flags and matching `JPH_*` definitions. [Jolt target flags](../../external/JoltPhysics-5.7.0/Jolt/Jolt.cmake)
- Create a small target under `src/game/physics/` and link `Jolt` privately. Expose game-owned positions, poses, shape descriptions and contact results. Link the same implementation into `game` and the existing headless `world_logic_cpu` test target. Keep the world-to-physics adapter on the game side of that dependency, so the physics target can run a box-drop test without a renderer, assets, or a dependency cycle.
- Follow the vendored HelloWorld initialization order. Register the allocator, factory and types once per process. Each gameplay world owns its system, temporary allocator, filters, listener and bodies. Start with `JobSystemSingleThreaded` so the first release can be measured alongside the existing world workers. Use the shared pool for bounded snapshot and mesh preparation. Drain callbacks and jobs before releasing their owners. Destroy physics worlds before unregistering types and releasing the factory. [HelloWorld](../../external/JoltPhysics-5.7.0/HelloWorld/HelloWorld.cpp)
- Run an accumulator at 60 fixed steps per real second while gameplay updates. Hold walk input across all substeps of a frame. Bound catch-up work and carry the remainder across frames. Falling bodies keep stepping in orbit mode and when out of view. Each step publishes ready collision revisions, advances the controller and bodies, drains contact records on the owner thread, commits damage, then checks support for settling. Handle Jolt capacity errors explicitly. Keep voxel positions in metres, Y up, and simulation positions in double precision. Use a continuous world image during a fall and canonical `WorldWrap` coordinates for tile access and save keys. Cover wrapped X/Z and legacy bounded Z.

**First checkpoint.** Build `app` and `world_logic_tests` with the default and compatibility configurations. Inspect the cache and compile flags. A headless test must create a world, drop a box onto a floor, verify its resting height, destroy the world, and repeat in the same process.

## 2. Build voxel collision and migrate the debug walk probe

Build disposable static colliders for the probe and each active fall. Start with a compound per occupied slab, merging adjacent full cubes into boxes. Keep a lookup from shape hits to world cells and piece IDs. For a merged face, resolve the hit point just inside the target along its normal, then check the owning cell. Use the game's convex parts for shaped solids, including ramps, corner ramps, thin walls, offset layers, snow and ice lids. Tune convex radii and character padding against the thinnest tested pieces. Preserve open space below elevated lids, between pieces and inside caves. Liquids, leaves and decorative twigs supply no solid volume. Use static terrain and moving-body filters, plus the virtual character's query filters. [Cell geometry](../../src/game/world/voxels/tile_piece.hpp) · [Walk regression fixtures](../../tests/unit/game/world/tile_interaction_tests.cpp)

Feed collision builders immutable snapshots of `ChunkManager::solidCellAt` geometry or the equivalent off-camera data in step 3. Include slab identity, terrain/piece revision and environmental cover revision. Honor edits, environment replacement, rebase and unload. Publish at a step boundary, discard stale results, and wake bodies whose support changed. A missing or rebuilding required collider pauses travel through that volume until resolved. Rendering distance and mesh-upload readiness have no bearing on collision availability.

Keep `GameplayState::toggleWalk`, the dev panel, and camera-relative movement as the entry points. Replace the internals of `GroundedProbe` with `JPH::CharacterVirtual`. Match its current upright footprint (0.25 m half-width), 1.7 m clearance and 1.55 m eye offset. A flat-bottomed box is a close starting shape for the square footprint the ramp tests assume. Preserve spawn onto clear supported ground within 128 m below the target, orbit restoration, speeds of 3.5 and 7 m/s, sliding along walls, ramp ascent/descent, and falling off a ledge. Start with the probe's gravity of 20 m/s² and its 25 m/s downward cap **for the probe only**. Tune `ExtendedUpdate` floor-following, slope and step settings against the fixtures, including blocked high ledges. Keep the control accessible through the existing developer tooling. [Probe](../../src/game/world/grounded_probe.cpp) · [Gameplay wiring](../../src/game/states/gameplay_state.cpp)

After each supported walk step, apply the selected debug load to the patch under the centre of the feet. Retain `iceCover->contactAt`, `IceStrength::breaks` and `GameplayState::breakIcePatch`. An unsupported lid of thickness between zero and one metre breaks when the load in kg **exceeds** strength times thickness squared. Keep the zero/light/heavy settings, the bed-supported exception, and the existing restoration of water and snow support. Refresh collision before the next substep so the probe falls through the hole. Test standing on another surface above the lid. [Ice rule](../../src/game/items/ice_strength.hpp) · [Ice fixtures](../../tests/unit/game/world/surface_ice_tests.cpp)

**Checkpoint.** Move the existing probe, ice, compound-piece, snow and wrap cases onto the Jolt-backed entry point. Add a dev-panel smoke check for entering walk mode, breaking thin ice with the heavy setting, and returning to orbit.

## 3. Give a fall access to exact terrain outside the camera region

Build and test this with a single falling block before connecting a saw cut. Use **one fall simulation** on both sides of a streaming boundary. Give each moving piece a small physics-only working set of slabs along its next swept volume. It may read a slab into scratch memory without registering it as a camera chunk, building its render mesh or creating a region file. A terrain height alone cannot distinguish a branch, a roof, the floor of a cave, and the rock below it.

| Slab state | Collision input |
| --- | --- |
| Ready in gameplay | Snapshot its current tiles, shapes, pieces and environment, including unsaved edits. |
| Unloaded, with saved data | Obtain the latest ordered region snapshot through `RegionStore`. Include pending writes and partially unloaded columns held by `LocationManager`, or wait for their handover. Decode and reconcile it with the current tree and structure records through the normal load path. |
| Unloaded, with no saved slab | Materialize the same slab the streaming generator would produce from this world's seed, generator version, column inputs, day, tree cuts and structure overrides. Include environmental solids from their owning sources. A confirmed empty slab needs no body. A pending disk read or generation job is still unknown. |

Factor the shared CPU work out of the saved/generated branches of `ChunkManager`. Reuse it for scratch slabs and normal publication, including the generated-air fast path. Give physics reads independent interest in the region store so releasing a scratch read cannot release a camera-owned region. Prefetch conservatively for translation under gravity **and rotation of the furthest tip**. Bound pinned slabs and outstanding jobs. While inputs are pending, retain pose, velocities and fall progress at the last safe step. Resume as soon as data arrives, even if the camera never approaches. Use continuous collision detection for fast translation (`EMotionQuality::LinearCast`) and split steps for fast rotation based on tip travel. Exercise a thin intermediate ledge. [Chunk construction](../../src/game/world/chunk/chunk_manager.cpp) · [Region ownership](../../src/game/world/chunk/location_manager.hpp) · [Ordered disk access](../../src/game/world/save/region_store.hpp)

**Publish exact off-camera edits.** `WorldEditor::apply` operates on ready chunks. `TerrainEdits` stores column summaries and structure masks for distant views and cannot encode every underground excavation. Add a versioned sparse record of fall edits indexed by canonical slab and local cell, independent of whether a region file exists. Record the affected piece or block, expected prior state, resulting state, operation ID and sequence. Use the same owner-thread validation and edit rules for resident and scratch views. A successful off-camera impact updates the scratch view and collision for the next step immediately. Publish changed column summaries for sky, terrain LOD and structure proxies while the area is distant. Route environmental pieces to their snow/ice owners. [Editor contract](../../src/game/world/editing/world_editor.hpp) · [Column summaries](../../src/game/world/editing/terrain_edits.hpp)

Apply outstanding operations over the decoded **or generated** baseline before it is exposed to queries, meshing, lighting or the ready signal. Include pending additions in the generated-air shortcut. Keep each operation until the region save confirms a snapshot containing its sequence. Store the applied sequence with the slab so a retry or restart skips it and later player edits win. At resident commit, use the editor's batch notifications for remeshing neighbours, sky/light, hydrology, support and the terrain edit tracker. Replay on load must expose the equivalent final state without firing fresh saw cuts or applying impact energy again. If residency or a revision changes between sampling and commit, reacquire the current state and revalidate. Never replace a whole slab from a stale scratch copy.

**Checkpoint.** An off-camera one-block fall must break a known generated cell and land, with no destination region file and no camera interest there. Check the broken cell in the scratch view, then save, restart, load that slab for the first time and check the same cell through the ordinary world query.

## 4. Turn a cut into a moving mesh

1. Hook the successful severance in `TreeSimulation::cut`, where the old skeleton, new cut index, age and cut plane are all available. Preserve the existing through-cut test, stump, regrowth, root ownership and immortal elder rules. An elder's settling trunk still closes its sawn ring as living wood. A detached elder branch takes the fall path. Inspect the giant skeleton's segment ancestry when distinguishing the main bole from lateral limbs because order zero can also describe a giant limb. If that distinction changes cut replay, persist the cut disposition and retain the old meaning for old records. [TreeSimulation](../../src/game/world/trees/tree_simulation.cpp) · [Skeleton and cut data](../../src/game/world/trees/tree_skeleton.hpp)
2. Gather only wood owned by the severed part at the cut age. Use the pruned segments tagged with this cut, subtract surviving wood at joints, and recover bark/core from the pre-cut layers. Check actual occupancy for previous wounds, missing saw kerf, foreign replacements and overlapping structures. Traverse touched slabs of those segments through step 3, including source slabs outside the camera window. The existing `queueClears` visits only ready slabs. A giant tree's enclosing box can cover billions of empty tiles. Process sparse runs/slabs in bounded jobs. [Tree rasterizer](../../src/game/world/trees/tree_rasterizer.hpp)
3. Give this cut a stable operation ID and retain the pre-cut inputs until extraction succeeds. Stage the payload and the post-cut override together. Switch ownership at a step boundary so the original cells cannot collide with or render over the moving copy. Reconcile resident clears, saved tree stamps and distant wood/crown caches with that same cut. Replaying a saved cut rebuilds the standing tree only. Retries and repeated cuts must each produce exactly their own payload.
4. Store the payload as a local origin plus material-labelled voxel runs, a stable ID and a pose. Keep tree metadata at the producer. Drop a one-cell or multi-material payload through the same constructor in tests. Merge solid runs into compound collision boxes. Compute mass as the sum of occupied volumes times material density in kg/m³, with a documented wood default. Use that distribution for the centre of mass and inertia. Preserve the offset between local mesh origin and Jolt's centre of mass, including after rotation. Start an unsupported limb under gravity. For a balanced upright trunk, apply a small reproducible tipping impulse toward the cut side so it can fall off the stump. Keep gravity and impact speeds independent of the probe's terminal cap.
5. Build an exposed-face mesh in local coordinates once, with the source bark and inner-wood materials. Attach visual-only foliage from the detached segments where the standing tree previously showed it. Upload on the render thread, draw with the interpolated body pose in the nearest camera image, and cull by the moving bounds. Use the renderer's deferred mesh deletion. The block vertex shader currently passes local normals through unchanged, so rotate the normals for a moving draw and use suitable lighting for a body crossing chunk volumes. Switch to the final tile mesh without a persistent duplicate or a visible gap. [Block shader](../../shaders/block/block.vert) · [Tree renderer](../../src/game/world/trees/tree_renderer.cpp)
6. Measure an ordinary tree, a redwood trunk and a high elder limb. For large pieces keep the exact sparse payload and mesh in slabs. Bound the number of collider children with coarser boxes for the occupied branches, refining contacts against the actual wood before destroying terrain. Bound work per update and continue across updates. Size and distance must preserve intermediate hits, energy accounting and the support check below.

## 5. Resolve each impact, then convert only at rest

**Impact.** In Jolt's contact listener copy the fall ID, other shape identity and revision, point, normal and incoming relative point velocity. The point velocity includes angular motion, so a swinging tip can hit hard while the centre is moving slowly. Jolt's added-contact callback sees pre-solver velocities and may run with all bodies locked. Resolve cells, edit the world and replace colliders after `PhysicsSystem::Update`. Reject speculative contacts that did not reach the target. [Contact listener contract](../../external/JoltPhysics-5.7.0/Jolt/Physics/Collision/ContactListener.h)

- For the first tuning pass, use normal impact energy in joules: half the effective contact mass times the squared closing speed. Include the angular inertia term for an off-centre strike. Set a positive fracture cost in joules for each target using a documented scale for the existing `BlockProperties::hardness` and the occupied volume. A soft tile should break at an energy that leaves a harder tile intact. Set density and fracture constants explicitly in the fixture so expected outcomes can be calculated.
- Give a strike one finite budget capped by the body's available kinetic energy. Distribute it across the contact footprint, visiting intersected cells in the direction of travel, nearest first, with a canonical tie-break for simultaneous hits. Spend the cost only on successful removals. Deduplicate manifold points and subshapes. Resting or persistent contact cannot repeatedly spend the incoming energy. A new closing strike after separation can damage a second target.
- Rebuild damaged collision before advancing through it. When a support breaks under impact, reconcile the outgoing motion with the incoming state and spent energy. For a straight drop through a fully broken ledge, carry the residual downward speed corresponding to the unspent kinetic energy. Let surviving surfaces supply the ordinary Jolt collision response. Apply this adjustment once per strike and bound outgoing linear plus angular energy. Verify a ledge can break, the piece can continue, and the ground below can receive a separate dent.

**Rest.** Keep the mesh and body through hits, bounces, tipping and sliding. Require natural Jolt sleep, zero **linear and angular** velocity, and sustained support by current, static world geometry beneath the piece. Use a short fixed-step support window, re-query support at the final pose, and invalidate it if a dent, support revision, renewed motion or pending collider affects the footprint. Angle and linear-speed thresholds can identify a candidate, but only the supported zero-motion state can commit. In Jolt 5.7 deactivation clears both velocities, so a body administratively paused for missing data must have its own waiting state. A timeout, an instant of zero speed at the apex, a side-wall touch, or a sleeping body on another moving piece cannot stamp tiles.

**Settlement.** Transform the original material-labelled payload at its final pose into canonical destination cells. Use a fixed raster rule, for example greatest occupied overlap per target with a stable material tie-break and a minimum fill threshold. Test the one-block case explicitly so a rotated block split among several cells still produces one block. Preserve connected wood and representative volume for larger pieces, and document the allowed raster error. Reserve all candidate cells together, verify support and revision again, and place only into available volume. For grid-rounding conflicts, choose the nearest eligible cell overlapping the source voxel using stable tie-breaks. If a concurrent edit takes the space, rebuild the candidate or wake the body to settle again. Use ordinary, non-growing fallen wood block IDs mapped to the matching bark/core materials. Current living wood carries `natural_growth` and can be filtered from edit detection. Verify the settled wood survives tree growth, LOD rebuild and reload. Remove the dynamic body only after the entire placement has committed. [Block properties](../../src/game/items/block.hpp)

**Save while falling.** Checkpoint the cut, the active payload, pose, orientation, both velocities, phase and committed impact sequence at a fixed-step boundary. Recreate the body and reacquire its swept terrain before resuming. Save logical game data in a versioned section with stable material keys, independent of Jolt body IDs, callbacks and GPU resources. Treat a missing section in an old save as an empty set. Use an atomic operation record for source cut plus spawn, and for final tile writes plus retirement. Keep enough data to reconcile older region snapshots and independently written structure records by ID after restart. A save between hits preserves the first dent and continues the same fall. A failed write retains the last recoverable record and pending changes for retry. [Save integration](../../src/game/world/save/save_catalog.hpp) · [Region payloads](../../src/game/world/save/region_file.hpp)

## 6. Acceptance tests and handover

Register the new fixed-step cases in `tests/CMakeLists.txt`, using the existing Release-safe test driver, region scratch directory and controlled job completion. Use a fixed seed, timestep and job count. Compare canonical cells, materials, impact order and support state. Use tolerances for poses and velocities while the body is moving. [Test workflow](../../tests/README.md)

| Case | What must pass |
| --- | --- |
| Debug walk | Existing ramp runs/corners, thin walls at speed, low ceilings, ledges, snow, compound cells and wrap tests run through Jolt. Light load holds on a thin lid, heavy load breaks it once and falls, bed-supported ice holds. |
| One block and a structure | Drop one block from two heights and two equal-size payloads of different density. Choose fixture values straddling the fracture threshold. Verify exact damaged cells, stronger material surviving, and heavier/faster impacts spending more energy. Test a rotating piece striking with its tip. |
| Saw cut | An incomplete saw kerf produces no body. Completing the cut creates exactly one mesh/body with the expected bark/core payload. A repeated cut or a reload creates no duplicate. The remaining stump regrows according to its species. The elder bole settles and a severed high limb falls. |
| Several targets | Strike a thin destructible ledge and then the ground below. Check the first hole and continued motion before the second contact. Verify both damage sets and zero deposited wood during rebound, rotation, or sliding. Remove support during the rest window and require another fall. Verify exactly one final deposition at supported zero motion. |
| **High elder branch, never-saved landing** | Cut a seeded elder limb hundreds of metres above its landing, with the camera pinned at the cut. Assert the target slab is absent from the chunk manager and has no saved chunk blob before impact. Place a known intermediate target via the generated structure fixture. Drive production fixed steps and jobs until the branch breaks the target, dents the generated ground, and settles off-camera. Check a named cell beneath the original surface, a surviving neighbour, and the final fallen wood. Save and restart **before the first player visit**. Verify the same cells on first normal load and a second unload/reload. Run the same fixture with the landing resident and compare both ordered damage sets and settled tiles. |
| Save and streaming races | Repeat with an unloaded, previously edited saved slab. Protect a prior excavation and a player replacement. Save mid-flight and between the two strikes. Force unload during a pending write, camera arrival during scratch generation, and retry after interrupted settlement. Verify one cut, one instance of each dent, one deposition, and later edits surviving replay. Include a cross-region or wrapped-seam landing. |
| Visual and cost check | In a developer build, watch an ordinary tree tip, a high branch cross the camera's detail boundary, and the mesh rotate and settle with the right wood and lighting. Capture cut, first hit and rest. Record payload cells, collider children, peak scratch slabs, mesh build time, fixed-step time and owner-thread commit cost on the elder run. Check that streaming still advances. |

Run these commands after implementing and registering the cases. Also build once in a clean directory with `DEV_BUILD=OFF` to check that felling works independently of the developer panel.

```sh
cmake -S . -B build -DDEV_BUILD=ON -DBUILD_TESTING=ON
cmake --build build --target app world_logic_tests --parallel
ctest --test-dir build -N -R 'physics|probe|surface_ice|tree_cut|tree_settle'
ctest --test-dir build --output-on-failure -R 'physics|probe|surface_ice|tree_cut|tree_settle'
ctest --test-dir build --output-on-failure

cmake -S . -B build/physics-sse42 -DBUILD_TESTING=ON -DUSE_AVX2=OFF \
  -DUSE_AVX=OFF -DUSE_FMADD=OFF -DUSE_F16C=OFF -DUSE_LZCNT=OFF -DUSE_TZCNT=OFF
cmake --build build/physics-sse42 --target app world_logic_tests --parallel
ctest --test-dir build/physics-sse42 --output-on-failure -R physics
```

Land the checkpoints in order. Update the tree modding guide when adding fallen-material mappings or density fields, and record the measured limits and tuning values here alongside the high-drop test result.

## Implementation notes (first pass)

Landed in this change:

- A headless `physics` target owns Jolt registration, world lifetime,
  game-owned poses/shapes/contacts and a box-drop restart test. The root build
  enables `DOUBLE_PRECISION`, leaves the vendored AVX2 default intact and
  disables the optional GPU compute backends.
- `VoxelCollision` builds disposable static compounds from immutable
  `ChunkManager` snapshots: merged cube runs plus one convex hull per shaped
  or compound part, including environmental solids. `collisionRevision`
  combines chunk identity, topology and a per-chunk `solidStamp`, so direct
  test/game edits invalidate stale colliders without hashing every cell.
- `GroundedProbe` now drives a box `JPH::CharacterVirtual` (0.25 m half-width,
  1.69 m collision height, 1.55 m eye offset, gravity 20, terminal 25). The
  existing walk/ramp/ice/compound/snow/wrap fixtures run through it; the
  fixtures use small position tolerances where a rigid character settles a
  few centimetres differently from the old analytic support snap.
- `falling::Simulation` merges payload cells into a compound body, uses
  density-based mass and centre of mass, stamps normal-impact damage through
  `WorldEditor`, keeps the body through bounces, and deposits material cells
  only at a supported zero-motion rest. One-block and soft-vs-hard target
  tests cover the path.
- `TreeSimulation::onFell` emits the pruned cut's sparse wood mask with the
  species bark/core ids. `GameplayState` builds a payload from it and spawns
  the fall.

Measured build flags: default `clang++` emits `-mavx2 -mbmi -mpopcnt
-mlzcnt -mf16c -mfma` and `JPH_USE_AVX2/JPH_USE_AVX/JPH_USE_FMADD/JPH_USE_F16C`;
the compatibility cache with the documented `USE_*=OFF` options emits only
`-msse4.2 -mpopcnt`. Both link `JPH_DOUBLE_PRECISION`. The SSE4.2 directory is
`build/physics-sse42`; `app` and `world_logic_tests` build there with
`DEV_BUILD` off, and the four physics cases pass.

The collision cache now keeps stable slabs across streaming updates and
releases the Jolt body slots when a slab changes or leaves the window. The
walk probe steps at 60 Hz and waits for collision data along its next move.
Empty ready slabs permit ordinary movement and falls. Image-space collider
keys let a moving body cross either wrapped seam continuously.

Fells draw voxel wood with the block shader and the detached branches and
leaves with the foliage shader. Thin and small trees and mesh-only limbs
apply actor damage and remain visible for about a second once supported and
quiet. Severed trunks start with a small tilt and matching velocity around
the downhill rim. Voxel trunks start their settlement timer after tipping
and reaching support near or on both sides of their centre of mass. Larger
voxel falls can fracture terrain once, on the first forceful hit against
terrain, and deposit their wood after resting or sustained support. The fall keeps
its first-impact state across saves. A second cut cannot spawn a concurrent
copy of the same trunk. Fall simulation requests the terrain
slabs along each body's next sweep through normal streaming and suspends
that body until the slabs become available.

The versioned `FALL` section in `structures.dat` records each active fall's
ID, wood, crown, pose, velocities and actor hits, along with player health.
The structure override and the active fall share one atomic file write.
Terrain changes are queued and flushed before their fall checkpoint is
replaced or retired. Old saves without the section start with no active
falls. The walk probe is the current gameplay damage target and the dev
panel displays its health.

The region and structure files still have independent writes. A crash
between them can load a previous fall checkpoint over newer terrain.
Settled cells still reuse living wood IDs, and mesh-only wood has no item
drop until items are implemented.
