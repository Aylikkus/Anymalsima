# Handoff: square-atlas octahedral sphere worlds

Status: **steps 1–9 implemented with the exceptions and follow-ups recorded
below; step 10 (creation selector and acceptance) implemented. Torus remains
the default; SphereOctahedral is selectable in the creation menu. Headless
logic, generation, chunk/mesh, light and LOD CPU measurements and a
same-size saved-camera device draw/frame comparison are recorded; interactive
device travel/build/save checks and Tracy seam-travel captures remain
unverified in this environment.** See Progress for the recorded Torus baseline
and measurements.
Prepared on 2026-12-10 after comparing normalized octahedral and Peirce
quincuncial projections against the current world implementation.

This is a plan for a second world-generation mode. The existing wrapped
rectangular world remains **Torus** and remains the default. The new mode is
**SphereOctahedral**. Its main gameplay goal is that a character can travel
from the North Pole to the South Pole, build a home on either pole, save, and
continue without a wall, duplicate persistent tile, lighting discontinuity,
or camera snap.

## 1. Decisions and scope

### Projection and storage

- Use the **normalized square-domain octahedral projection**, not Peirce.
  Peirce's four equatorial inverse-scale singularities are unsuitable for a
  uniform gameplay grid.
- Use one canonical square tile atlas. Do **not** add triangular chunks,
  triangular region files, face IDs, or separate per-face save formats.
- The North Pole is the atlas centre. The South Pole is the identification of
  its four corners. The equator is the inner diamond; its four octahedral
  vertices touch the outer-side midpoints.
- A sphere world has `width == height` regions. With `R = width`, its atlas is
  `N x N` tiles, where `N = R * WorldWrap::RegionSize` (128). Existing region
  steps already make `N` a multiple of the 2048-tile terrain LOD root.
- Chunks remain 16x16x16. `ChunkCoord`, `TilePos`, canonical region filenames,
  region-file local indices, vertical slabs, edit keys, and stable placed/item
  IDs remain canonical and need no face component.

### Gameplay geometry: one space, not two incompatible spaces

**Authoritative gameplay remains atlas-Cartesian.** One tile is one gameplay
metre, +Y is local radial up, and detailed blocks retain their current shapes.
Physics, collision, DDA raycasts, support checks, water capacity, local light
propagation, and placed-item geometry all use this same space.

An **unwrapped surface image** is the infinite square tiling obtained by
rotating alternate atlas copies through 180 degrees. A player,
ray, physics world, or render view works in one continuous unwrapped chart.
Chunks crossing its view are drawn as identity- or 180-degree-rotated images
of their canonical data. A seam crossing is a coordinate/frame rebase, not a
physical teleport.

This is an **orbifold covering chart**, not a globally one-to-one flat map.
At each equatorial side midpoint, two canonical tiles meet with quad-mesh
valence 2 and total atlas-Cartesian angle `pi`. Arbitrarily small unwrapped
neighborhoods there contain two required images of those canonical tiles.
Rendering, physics, lighting, and LOD must retain both signed images while
sharing canonical data. Saving or editing still touches the canonical object
once. This local projection artifact must remain explicit; hiding it by
canonical-ID deduplication leaves chart quadrants empty.

The normalized sphere embedding is shared by:

- the creation/overview planet and its picker;
- latitude, climate, day/night, spherical noise, and other global scalar
  fields;
- diagnostics that report a spherical position.

**Do not deform detailed gameplay vertices onto the sphere in this project.**
Do not put a nonlinear vertex warp on top of flat collision, and do not switch
Jolt to radial gravity. Distant terrain uses the same unwrapped atlas chart as
near terrain, so the detail/LOD boundary does not change geometric models.

Seeing geometrically curved terrain while standing on the planet is a separate
future rendering/physics project. If that becomes a requirement, stop and
write a new design covering curved collision, picking, items, fluids, and LOD;
a shader-only warp is not an acceptable implementation.

### Compatibility

- Existing saves without a shape field are Torus. Existing bounded-Z saves
  retain their generator-version behavior.
- Sphere worlds are new worlds. There is no cell-for-cell Torus-to-sphere save
  conversion.
- Record the exact projection convention in save data. A later equal-area or
  otherwise changed projection is a different projection version, not a silent
  change to old worlds.
- Keep the Torus preview and Torus generation byte-for-byte behavior wherever
  practical. Add regression tests before branching shared code.
- The Torus-specific Ice Grave polar-band layout is not carried into sphere
  mode. Sphere worlds instead use a polar cap around the atlas centre and four
  corners (generator 90, sized for area parity with the Torus bands); the
  ordinary latitude-driven polar climate and snow remain underneath. This plan
  does not edit `IDEA.md`.

## 2. Exact mathematical convention

Implement this once in a CPU-only library and use it everywhere. Do not
reimplement slightly different formulas in preview, generation, and gameplay.

### 2.1 Atlas coordinates and cells

For a continuous atlas point `(x,z)`:

```text
u = 2*x/N - 1
v = 2*z/N - 1
```

Thus `(u,v)` normally lies in `[-1,1]^2`. Tile `(tx,tz)` owns the half-open
cell `[tx,tx+1) x [tz,tz+1)`. Sample its centre at `(tx+0.5,tz+0.5)`.
Because `N` is even, both poles and all four equatorial side midpoints are
grid vertices, never tile centres. Do not move them onto a tile centre in a
later convention revision.

The sphere uses its own Cartesian coordinates `(sx,sy,sz)` with **+Y north**.
This is distinct from a voxel's `(x,y,z)`, where Y is height above the local
surface.

### 2.2 Atlas point to unit sphere direction

Let:

```text
s = abs(u) + abs(v)
h = 1 - s
signNZ(a) = a < 0 ? -1 : +1
```

For the northern inner diamond (`h >= 0`):

```text
q = (u, h, v)
```

For a southern outer triangle (`h < 0`), evaluate both assignments from the
original `u,v`:

```text
qx = (1 - abs(v)) * signNZ(u)
qy = h
qz = (1 - abs(u)) * signNZ(v)
q  = (qx, qy, qz)
```

Return `normalize(q)`. Consequently:

```text
atlas centre (0.5N,0.5N)       -> (0,+1,0), North Pole
atlas corners                  -> (0,-1,0), South Pole
side midpoints                 -> equatorial octahedron vertices
|u| + |v| = 1                  -> equator
```

For an optional nominal embedding radius, use
`radius = N / sqrt(4*pi)`, which makes total nominal sphere area equal `N^2`.
At voxel height `y`, the nominal radial offset is `y - SEA_LEVEL_Y`. This
radius is for preview/global calculations only; it does not change gameplay
collision sizes.

### 2.3 Unit direction to atlas point

For unit direction `n = (nx,ny,nz)`:

```text
L = abs(nx) + abs(ny) + abs(nz)
u = nx / L
v = nz / L
```

If `ny < 0`, fold using the original `u,v`:

```text
u' = (1 - abs(v)) * signNZ(u)
v' = (1 - abs(u)) * signNZ(v)
```

Otherwise `(u',v') = (u,v)`. Return:

```text
x = (u' + 1) * N/2
z = (v' + 1) * N/2
```

The South Pole has four valid representations. The direction-to-atlas fold
chooses `(N,N)` deterministically; topology helpers must understand the other
three as equivalent positions, not as four copies of one tile.

### 2.4 Integer tile/chunk/region canonicalization

This is the authoritative discrete seam rule. It is exact integer arithmetic,
not projection-and-round-back.

For a signed integer tile coordinate `(x,z)`:

```text
ix = floorDiv(x, N)
iz = floorDiv(z, N)
rx = x - ix*N                 // in [0,N)
rz = z - iz*N                 // in [0,N)
turn = floorMod(ix + iz, 2) == 0 ? Identity : Rotate180
```

For `Identity`, canonical tile is `(rx,rz)`.
For `Rotate180`, canonical tile is `(N-1-rx,N-1-rz)`.

Apply the same rule in units of chunks or regions. This is valid because `N`
is divisible by both. There is no chunk straddling an atlas boundary in
storage.

For a continuous point, first return `(x,z,Identity)` unchanged when it is
already in the **closed** canonical square `[0,N]^2`. Otherwise use the same
`ix,iz` and local remainders. In a `Rotate180` tile of the infinite tiling:

```text
canonicalX = N - rx
canonicalZ = N - rz
turn vector (dx,dz) = (-dx,-dz)
```

The initial closed-square rule makes continuous canonicalization idempotent,
including at upper-boundary aliases. It also gives exact boundary points a
deterministic identity frame; transit code still preserves the unwrapped
direction rather than deriving its direction from that frame.

A continuous canonical result may therefore lie on the closed upper boundary
`N`. That is a valid boundary alias. **Continuous transforms are for positions,
not cell ownership.** DDA and tile queries first identify the unwrapped cell,
then apply the integer rule in section 2.4. Flooring the transformed position
is side-incorrect at rotated integer grid lines. For example, the origin of
unwrapped tile `N+1` maps to continuous `N-1`, while that unwrapped cell's
integer rule selects canonical tile `N-2`.

Do not independently wrap `N` to zero: on opposite outer edges that would
select a different spherical point. The closed-boundary equivalences are:

```text
(N,z) ~ (N,N-z)       (0,z) ~ (0,N-z)
(x,N) ~ (N-x,N)       (x,0) ~ (N-x,0)
all four corners      ~ South Pole
```

At a side midpoint, an alias can have the same canonical coordinates with the
opposite turn. This is why the continuous point alone is not a frame.

Use distinct `CanonicalSurfacePoint` and `UnwrappedSurfacePoint` value types;
do not pass a canonical continuous point back through the unwrapped-point
canonicalizer by accident. The closed-square early return is a second line of
defence, not a substitute for those types.

`Rotate180` is its own inverse. Composition of these image transforms still
produces only `Identity` or `Rotate180`; no 90-degree turn or reflection is
needed for this convention.

### 2.5 Local images and transforms

Put `WorldShape` in the existing `world/enums.hpp`, so settings and save
metadata do not include the topology implementation. Use small value types
along these lines (names may be adjusted to local style):

```cpp
enum class WorldShape : uint8_t { Torus, SphereOctahedral };
enum class SurfaceTurn : uint8_t { Identity, Rotate180 };

struct TileImage {
    TilePos canonical;       // y is unchanged
    TilePos unwrapped;       // signed tile coordinate in the caller's chart
    SurfaceTurn turn;        // unwrapped -> canonical
};

struct ChunkImage {
    ChunkCoord canonical;
    TilePos unwrapped;       // signed chunk coordinate in the caller's chart
    SurfaceTurn turn;
};

struct SurfaceTransform {
    // Integer translation and turn, with point and vector transforms,
    // inverse, and composition. Y is never rotated.
};
```

A canonical chunk's local mesh stays unchanged. For a 16-tile chunk, its image
transform is either:

```text
Identity:  (lx,y,lz) -> unwrappedOrigin + (lx,y,lz)
Rotate180: (lx,y,lz) -> unwrappedOrigin + (16-lx,y,16-lz)
```

Transform all eight AABB corners for render/physics bounds. Never rotate only
an origin and reuse the canonical min/max.

Object anchors use the **continuous origin transform**, not integer cell
canonicalization. A rotated snapped or free anchor maps as `N-rx` and gains
two quarter turns; its covered cells separately use `N-1-rx`. An anchor may
legitimately retain closed upper alias `N`. Never modulo-wrap that anchor to
zero. This distinction is required for asymmetric footprints, half-step poses,
and tree anchors.

### 2.6 Exact vertices, diagonals, and player transit

- Four central tiles meet at the North Pole grid vertex. Ordinary continuous
  movement through the centre needs no edge transform.
- Four distinct corner tiles meet at the South Pole in a local unwrapped
  neighbourhood. They are not four aliases of one tile.
- Each equatorial side midpoint has **quad-mesh valence 2** and total
  atlas-Cartesian angle `pi`. Its two adjacent canonical tiles each reach the
  other through two different faces. Adjacency is therefore a face-labelled
  multigraph there, not a set of unique canonical neighbor IDs. North and
  South have ordinary valence 4.
- Face neighbors are the primary rule. Construct a diagonal by composing two
  face steps in the caller's unwrapped chart, then canonicalize once.
  Deduplicate local coverage by full signed image, never solely by canonical
  ID. Canonical-ID deduplication is for storage and mutations only.
  For example, with `A=(N-1,N/2)` and `B=(N-1,N/2-1)`, both `down(A)` and
  `right(A)` select canonical `B`, through different oriented faces.
- A minimal circuit around a side midpoint returns to the same canonical pose
  with `Rotate180` holonomy. Returning to the original signed unwrapped image
  and `Identity` requires the doubled/full unwrapped circuit. Test both.
- Preserve unwrapped position and direction while crossing an exact vertex.
  The entered unwrapped tile selects the outgoing sector. Do not choose an
  outgoing sector from a canonical corner alone.
- Atlas +Z is not globally south, and a straight unwrapped line is not
  necessarily a spherical geodesic. Compass/navigation output uses the shared
  sphere direction. The basic North-to-South acceptance route goes from atlas
  centre toward a corner; a centre-to-side-midpoint route is a separate
  singularity test, not the definition of southward travel.
- Grid-vertex DDA ties use the existing deterministic axis order. Pole tests
  must include off-axis paths as well as exact-centre paths.

## 3. Architecture to introduce

Add `world/topology/` and register it in the game CMake target. Update
`src/game/AGENTS.md` when the directory exists.

### `sphere_octahedral.{hpp,cpp}`

CPU-only, independent of World, renderer, assets, and jobs:

- atlas/direction forward and inverse functions;
- nominal radius/height helpers;
- projection version constant;
- optional analytic/finite-difference Jacobian diagnostics for tests and
  future global vector fields.

### `surface_topology.{hpp,cpp}`

A value object constructed from `WorldShape`, `projectionVersion`, width,
height, and generator version. It owns or delegates to the existing Torus
`WorldWrap` behavior. The saved projection version selects the spherical
projection strategy; generator version is not a substitute for it.

Required operations:

- shape, tile/chunk/region dimensions, and square-sphere validation;
- canonical point/tile/chunk/region with turn;
- identity and 180-degree transform composition/inversion;
- signed unwrapped neighbor steps for tile/chunk/region;
- chunk/region image transforms for rendering and physics;
- nearby-image enumeration around a signed unwrapped focus;
- local-frame conversion for points, directions, yaw, and item quarter turns;
- spherical direction at a canonical or unwrapped point;
- chart distance explicitly separate from spherical/geodesic distance.

Do not give callers a single `nearestImage()` answer for every case. Ties
occur along every outer edge, at South-corner aliases, and especially at side
midpoints. Provide both a deterministic nearest helper with a total ordering
over **all seam ties** for ordinary consumers and an enumeration API for local
coverage, physics readiness, lighting halos, and other correctness-critical
neighborhoods.

Keep `WorldWrap` while migration is in progress. `World::topology()` becomes
the new authority; `World::wrap()` remains as a compatibility shim for Torus
and unmigrated fixtures. `ChunkManager` exposes the same topology value.

### `surface_field.{hpp,cpp}`

One generation-field entry point:

- Torus: call the existing periodic `SoilGenerator::field`, periodic noise,
  and hash paths unchanged.
- Sphere: evaluate continuous scalar fields from the shared unit sphere
  direction and a seeded 3D noise implementation in `src/engine/generation/`.
- Independent per-cell random values may hash the canonical tile/region ID;
  continuous fields must not hash one side of a seam independently.

For a field whose old scale is `scale` tiles, a starting sphere-noise frequency
is `N / (2*pi*scale)`. Tune appearance only after seam correctness; do not
change Torus tuning.

The noise is smooth on the sphere, but this projection generally makes it only
**C0, not C1**, in atlas coordinates across the inner equator
`|u|+|v|=1` and other octant boundaries. Accept those derivative creases in
this version; do not claim a seamless derivative or silently blend terrain
heights across a region-wide band. Tangent/weather conversion uses the
piecewise projection Jacobian and the caller's unwrapped sector at a boundary.

### Local frame and residency rules

- Runtime camera/player/ray coordinates are signed unwrapped coordinates.
  Canonicalize for storage and canonical lookup; do not modulo-wrap the player
  independently on X and Z.
- Rebase with the topology transform and apply the same transform to position,
  horizontal velocity, camera yaw, rays, drops, and item frames. A 180-degree
  image turn adds `pi` to chart-relative yaw and two quarter turns to snapped
  item yaw.
- Avoid repeated boundary rebase jitter by retaining unwrapped coordinates
  between deliberate rebases. Rebase on region migration or when precision
  requires it, with a deterministic boundary convention and hysteresis.
- Canonical chunk data and GPU/light-volume resources are shared by all visible
  images. Mesh and near-light jobs run only in the canonical chunk frame.
  Residency keys for drawing/collision/LOD include canonical ID, signed
  unwrapped image, and turn; persistence keys include only the canonical ID.
- A duplicate means the same canonical ID inserted twice at the **same signed
  image/pose**. The same ID at distinct required side-midpoint images is not a
  duplicate. Interaction hits retain `(object ID, image ID)` until the nearest
  hit is chosen; storage/mutation then uses the object ID once.

## 4. Implementation steps

Each step must build and run its focused tests before the next. Keep sphere
creation hidden behind test fixtures until the final enablement step. Do not
make a partially supported sphere mode selectable in normal play.

### Step 1: baseline and projection/topology kernel

**Files**

- Add `world/topology/sphere_octahedral.*`, `surface_topology.*`; register
  them in the game target and the headless `world_logic_cpu` test library.
- Add `tests/unit/game/world/sphere_projection_tests.cpp` and
  `sphere_topology_tests.cpp`; register each CTest case with the driver.
- Run existing `world_wrap`, preview, persistence, and grounded-probe tests as
  the Torus baseline. Record a small deterministic Torus region-array hash and
  representative generated-chunk hashes before shared code is touched.

**Work**

1. Implement the formulas and integer parity canonicalization above.
2. Implement transform inverse/composition and chunk image transforms.
3. Keep Torus delegation behavior identical, including legacy bounded Z.
4. Document closed upper-bound continuous aliases in the API comments.

**Tests**

- Direction round trips at deterministic random points and at centre, every
  corner, every side midpoint, every octant edge, and values immediately to
  either side.
- Integer canonicalization over `[-2N,2N)^2`: exactly 16 preimages per
  canonical tile, correct turn, and canonicalizing again is identity.
- In test atlases with `N >= 16`, face-neighbor IDs are unique away from
  exceptional tiles. At each side midpoint, assert the exact pair of adjacent
  canonical tiles and the expected repeated neighbor through two faces.
  Composing a face step with its opposite returns the original tile and frame.
- A minimal side-midpoint circuit has `Rotate180` holonomy; the doubled
  unwrapped circuit restores the signed image and `Identity`. Corner circuits
  and all four South sectors are correct.
- The two side-midpoint canonical tiles produce all four image quadrants in an
  arbitrarily small local query. No quadrant is lost by image deduplication.
- Continuous point/vector transforms agree with integer tile transforms,
  including negative coordinates and exact grid lines. Continuous
  canonicalization is idempotent at every closed upper-boundary alias. DDA
  cell ownership always uses the unwrapped cell's integer rule, never
  `floor(transformedPoint)`.
- A North-to-South off-axis route and exact-vertex routes have no duplicate
  signed image or missing visited tile. Required canonical-ID repetitions at
  side midpoints are checked explicitly.

### Step 2: versioned world shape and creation model

**Files**

- `world/world.hpp`, `world/save/world_meta.*`, save catalogue and codec tests.
- `game/states/create_world_state.*` and its size-slider widgets. Keep one
  settings model rather than adding a second sphere-only copy.

**Work**

1. Add `shape` and `projectionVersion` to `WorldGenSettings`, `World`, and
   `WorldMeta`. Defaults are Torus and projection 0; this sphere convention is
   projection 1.
2. For sphere, force height from width and reject non-square or invalid saved
   dimensions. Keep the existing region lattice.
3. Advance the world container format to 5 with backward-compatible reading
   of format 4. Change `supportsWorldLoad()` from exact equality to an explicit
   supported set/range: accept 4 and 5, reject 3 and future versions. Format-4
   saves are Torus; reject a hand-edited non-Torus shape in that format. Older
   builds, which only accept format 4, must not be
   allowed to reinterpret a format-5 sphere as Torus.
4. Add generator version `SphereOctahedralVersion` after the current version.
   Branch generation on shape; Torus output must remain unchanged.
5. Store the shape in `World` before any generation pass. Do not infer sphere
   topology merely from a new generator number. `save_catalog::create` copies
   shape/projection from the world settings. `readWorldMap` installs them into
   `World` **before** `GeneratedHydrology::build` or any terrain query.
6. Make `world.json` the sole shape authority for existing `GENS` v1 payloads.
   After decoding, overwrite `genSettings.shape` and projection from metadata
   and validate dimensions. Do not let an absent `GENS` shape silently revert
   the world to Torus.
7. Save camera yaw in the canonical chart frame. On save, transform the
   unwrapped runtime pose and yaw together. On load, restore that same frame.

**Tests**

- Missing shape reads as Torus; unknown JSON keys still round-trip.
- Format-4 Torus loads; a format-4 sphere declaration is rejected; format-5
  sphere round-trips; malformed shape, projection, dimensions, and camera
  values are rejected.
- New Torus generation matches the recorded pre-change fixture. Existing
  generator-version feature gates retain their old behavior.

### Step 3: topology-aware generation and climate

**Files**

- `world/generation/world_generator.cpp`, `terrain_sampler.*`,
  `surface_sampler.*`, `soil_generator.hpp`, feature/landmark neighborhood
  code, `world/climate/world_climate.hpp`, `world/sky/day_night.hpp`.
- Add `world/topology/surface_field.*` and a seeded 3D noise primitive under
  `src/engine/generation/`.

**Work**

1. Replace generation's direct modulo neighbor/index operations with signed
   unwrapped region coordinates plus canonical lookup. A 5x5
   `TerrainNeighborhood` stores the turn of each captured region.
2. Keep scalar regional data scalar. Rotate vector data such as river flow or
   wind when expressing it in the neighborhood's frame.
3. Route continuous terrain, soil, vegetation, and feature fields through
   `SurfaceField`. Preserve the existing Torus functions exactly.
4. Compute sphere latitude from `direction.y` at region/tile centres, not from
   region row. Seasonal sign and amplitude use spherical latitude.
5. Add the shared CPU daylight helper `dot(sunDirection, surfaceDirection)`.
   Keep overhead sky exposure separate from rendering's sun direction. Shader
   presentation belongs to Steps 6 and 9, not this CPU generation step.
6. Do not carry Torus Ice Grave band selection into sphere. Keep normal cold
   polar regions, snow, sea ice, and buildable terrain at both poles; generator
   91 adds sphere-specific Ice Grave polar caps.
7. Make global BFS/DFS, distance-to-water, feature footprints, and landmark
   queries work across oriented boundaries without clamping or losing a
   face-labelled path. Use finite `(canonical ID,SurfaceTurn)` path states,
   with a separate canonical ownership set for scalar generation. Full signed
   image keys are reserved for bounded local neighborhoods; global searches
   must not enumerate the infinite unwrapped tiling.
8. Define oriented generated river paths now, before preview/chunk/LOD use.
   Store anchor-relative signed points or per-segment frames, version `RIVR`,
   and include shape/projection in `river_profiles.dat` cache validity. Old
   Torus payloads continue to load.
9. Make deterministic flora/tree candidates, anchor poses, directional
   skeletons, and structure slab coverage topology-aware now. Canonical chunk
   generation must never depend on which image requested it. Runtime item and
   falling-tree physics remain in Step 8.

**Tests**

- Continuous fields agree when sampled from either side of every outer edge,
  corner, and inner-equator diamond segment. Tests assert C0 continuity and
  document the accepted derivative crease rather than requiring C1.
- Polar climate is cold around all four central and all four corner regions;
  equatorial seasonal amplitude approaches zero.
- Rivers retain their frame across seams and agree between map, preview,
  chunk, and LOD sampling. Cached profiles invalidate on shape/projection
  changes.
- Tree/flora anchors and generated slab contents agree from either image,
  including asymmetric skeletons and footprints.
- Global searches terminate with `(canonical ID,turn)` states, retain required
  two-frame paths, and never expand an infinite signed-image sequence.
- Same seed gives the same map under different worker counts/cancellation
  retry order. No generation job reads live mutable World state.
- Existing `wrap_terrain_seam`, climate, weather, and Ice Grave Torus tests
  remain unchanged and pass.

### Step 4: spherical creation/overview preview

**Files**

- Add `world/preview/preview_sphere.*`; reuse the shared projection library.
- `ui/widgets/world_preview_planet.cpp`, `render/renderer.cpp`, atlas capture
  and landing navigation.
- Add `shaders/atlas_sphere/` if the Torus-specific `atlas_planet` relief and
  clearance logic cannot be shared cleanly.
- `tests/unit/game/world/preview_sphere_tests.cpp`.

**Work**

1. Build a sphere mesh from eight projected octant regions with identical
   shared-edge samples. Split grid quads on every octant boundary; do not
   interpolate one large quad across a fold.
2. Use normalized sphere directions for smooth geometric normals. Terrain
   relief is a preview-only radial offset.
3. Pick triangles in 3D. Convert the hit direction back through the shared
   inverse projection; do not barycentrically interpolate incompatible folded
   UVs across a seam.
4. Preserve the existing Torus preview path, orbit behavior, atlas textures,
   landing pins, and flat-map navigation.
5. Add a hidden debug sphere preview first. Do not expose the mode in the
   normal creation menu yet.

**Tests**

- Every numbered region in a small atlas can be picked, including regions at
  every outer edge/corner and around the North Pole.
- Shared-edge vertices have identical positions within tolerance; no T-junction
  or second pole copy produces a visible/pickable hole.
- Flat-map and spherical landing selection name the same canonical tile.
- Existing `preview_planet_tests.cpp` passes unchanged.

### Step 5: chunk lookup, meshing, editing, raycast, and near light

**Files**

- `world/chunk/chunk_manager.*`, `chunk_mesher.*`, `location_manager.*`,
  `camera_work_queue.hpp`.
- `world/editing/*`, `world/voxels/tile_raycast.hpp`.
- `world/lighting/sunlight_propagator.*`, `block_light_propagator.*`,
  `light_sources.*`, `light_volume_manager.*`,
  `world/sky/sky_height_map.*`.
- Read-only generated-hydrology/reservoir projection used by chunk jobs.
- Read-only `world/weather/snow_cover.*`, `surface_ice.*`, and polar-snow
  selection/projection used by meshing.
- Integration tests derived from `world_wrap_tests.cpp`.

**Work**

1. Move tile/chunk/region canonicalization behind `SurfaceTopology`. Keep
   canonical `ChunkHandle` and region-store identity.
2. Enumerate signed unwrapped region/chunk rings around the focus. Load each
   canonical region once; multiple visible images share it.
3. Build mesh and near-light results **only in the canonical chunk frame**,
   using fixed face-labelled oriented canonical neighbors. Key jobs/results
   only by canonical identity/revision, never by a requesting image.
   Signed image transforms belong to drawing and collision residency.
4. Build canonical halo windows as oriented chunk images, not independent X/Z
   wraps. Include `LightVolumeManager`'s independent 27-chunk halo in this
   migration. Enumerate emitter contributions as `(source ID,image ID,turn)`:
   one canonical emitter can reach a side-midpoint target through two oriented
   faces, while the resulting canonical light job still runs only once.
   Keep worker inputs immutable and preserve revision rules.
5. Add an oriented `SolidCellSnapshot`/halo adapter. A 180-degree neighbor
   image rotates `TileShape`, compound pieces, environmental geometry, shape
   opacity, fluid face openings, and returned normals. Rotate explicit cell
   geometry or use a verified shape-rotation table; preserve provenance IDs.
6. Run DDA in the caller's continuous unwrapped chart. Determine each cell
   with the integer unwrapped rule, then transform ray origin and direction
   into that canonical cell before shape/piece intersection. Transform the
   hit normal back. Return canonical tile/placement data and unwrapped hit
   position/normal as separate fields.
7. Move read-only generated-hydrology, reservoir, snow, and ice projection
   used by chunk jobs onto the same canonical/oriented queries. Replace
   per-axis snow/ice selection with bounded multi-image selection. Runtime
   flow and deposition remain Step 9.
8. Route edits through canonical tile IDs while remeshing/relighting every
   affected local image boundary. Full-cell overlay lookups remain canonical.
9. Replace work-queue flat-period distance with nearest topology-image
   distance and a deterministic total ordering over all seam ties.

**Tests**

For every outer edge, side midpoint, and South corner:

- tile lookup from both sides selects the expected canonical cell;
- meshed shared faces match with no duplicate signed-image face or crack;
- a ray crosses, reports the canonical hit, and places on the correct adjacent
  cell with the correct unwrapped normal;
- asymmetric ramps, wedges, compound pieces, snow/ice, and partial-cell water
  rotate geometry, opacity, openings, and local ray hits correctly;
- direct and indirect sunlight and artificial light cross with the same
  attenuation as an interior path. A side-midpoint emitter contributes through
  every required `(source ID,image ID,turn)` while its canonical job runs once;
- edits remesh both sides once per affected canonical chunk and survive codec
  round trip;
- two image requests share one canonical mesh/light job and result;
- stale worker results cannot publish into a newer frame/revision.

### Step 6: oriented rendering, streaming, and terrain LOD

**Files**

- `game/states/gameplay_state.cpp`, `engine/render/renderer_api.hpp`,
  world renderers, `world/lod/*`, `world/structures/structure_voxels.*`.
- `shaders/block/`, `shaders/terrain_lod/`, `shaders/sky_colors.sh`, and shared
  world-surface code as needed.

**Work**

1. Replace `relativeTransform` for world geometry with a topology image
   transform. Translate/rotate around local Y only. Transform mesh bounds and
   use the existing eye-relative double-to-float boundary.
2. Keep light-volume sampling in canonical chunk-local coordinates. Supply
   canonical atlas position **and canonical material normal/tangent** for
   triplanar/noise/world-phase effects. Compute triplanar weights, TBN, and the
   normal-mapped result in that canonical frame, then rotate the resulting
   normal back into the unwrapped shading frame. Eye-relative rotated
   positions must not rotate the texture field differently across a seam.
3. Give every required block/LOD/foliage/shadow draw the same image frame.
   Derive local daylight from the canonical sphere direction. For normal-map
   shading, transform the spherical sun vector into the atlas tangent frame
   through the projection Jacobian at the vertex or patch, using the caller's
   unwrapped sector at a singular vertex; do not reuse one
   global +Y sun direction or one global daylight strength. Preserve bgfx
   property lifetimes, shadow-view order, and scheduled resource deletion.
4. Make LOD selection operate on signed unwrapped root patches. Canonicalize
   patches for build/cache identity, retain image transform for drawing, and
   apply 2:1 balance and skirts across seams. Sphere has no bounded-edge wall.
5. Use `N >= 2*viewDistance + 2*rootSize` to bound the number of atlas copies
   considered by distant selection, and clamp the effective sphere view/far
   plane to satisfy it. This does **not** eliminate required canonical-ID
   repetition at side midpoints, even within one chunk. Default-sized worlds
   need no clamp; small worlds may lose High's full 8192-tile range.
6. Rebase camera-centred sky, glow, cover, weather, and occlusion windows by
   frame. On a turn change, rebuild through a double-buffered path rather than
   pretending a 180-degree rotation is a translation.
7. Move far-light, glow, and shadow-caster image selection here. Enumerate
   every required `(source ID,image ID,turn)` for local coverage rather than
   keeping one nearest image, while retaining canonical light/shadow budgets.
8. Stream canonical regions with the existing bounded unload/save budgets.
   Do not duplicate worker generation or region writes for another image.

**Tests**

- LOD selection covers the focus without a duplicate signed patch image,
  world wall, T-junction, or >2:1 image neighbors across every seam. Required
  side-midpoint images share canonical mesh/cache entries but are all drawn.
- Detail joins, structure proxies, snow/ice, and far-light casters use the same
  image transform as chunks. Every required far-light/glow image is present,
  with no same-image duplicate or unbudgeted shadow allocation.
- Canonical material normals/TBNs and normal-mapped results agree across a
  rotated seam, including asymmetric normal maps and singular-sector sunlight.
- Large-coordinate and million-tile Torus tests still pass. Sphere eye-relative
  rendering remains finite after repeated seam rebases.
- CPU mesh/light/cover data is identical whichever image requests it.

### Step 7: player camera, physics, and seamless pole travel

**Files**

- `world/grounded_probe.*`, `world/physics/voxel_collision.*`,
  `game/physics/*` only where a pose/rebase hook is needed,
  `game/states/gameplay_state.cpp`.

**Work**

1. Keep the character upright in its unwrapped chart and gravity at local -Y.
2. Build static terrain bodies at their oriented image poses. Key collision
   residency by signed image and canonical revision. Placed-item stores and
   bodies join in Step 8; do not leave a half-migrated item path enabled here.
3. On deliberate rebase, transform character pose, camera position/yaw,
   horizontal velocity, active ray, and nearby dynamic bodies together. Pitch
   and vertical velocity are unchanged.
4. Preserve the current readiness checks before movement and add all oriented
   images touched by the character box. At a corner, wait for the whole
   neighborhood rather than allowing a one-frame unsupported fall.
5. Keep global +Y as the chart's camera up. A turn changes chart-relative yaw,
  not the visible world direction.

**Tests**

- Repeat the existing grounded X/Z seam tests for every sphere edge and corner.
- Walk continuously from north to south in a small flat fixture, including
  exact and off-axis pole crossings. Feet stay supported, height is stable,
  and reversing the path restores the original canonical tile and yaw.
- Sprint across a corner and side midpoint while new chunks stream; no
  unsupported frame, same-image body duplication, missing required image,
  fall, or visible camera snap occurs.
- Save/reload during and immediately after a crossing restores the same place
  and view.

### Step 8: placed items, drops, trees, and flora

**Files**

- `world/placeables/*`, `world/trees/*`, `world/flora/*`,
  `world/physics/falling_payload.*`, related save codecs.

**Work**

1. Store an item's canonical anchor pose in its anchor chart. Transform the
   anchor with the continuous origin rule, add two quarter turns on Rotate180,
   and canonicalize covered cells with the integer rule. Evaluate footprints
   in a continuous unwrapped frame. One object crossing a seam has one save ID.
2. Replace single canonical-world AABB assumptions with oriented local bounds
   plus canonical bucket coverage. Drawing, picking, collision, support, and
   composite queries resolve the same anchor image.
3. Canonicalize every authored full cell. Deduplicate persistent records by
   placed ID, but presentation/collision residency by `(placed ID,image ID)`.
   Never duplicate the saved object or its drops.
4. Preserve snapped quarter-turn semantics. Free-placement surface frames use
   the unwrapped hit normal and local chart up.
5. Run loose-drop and falling-payload physics in the active unwrapped chart;
   transform pose and linear/angular motion on rebase and canonicalize on
   settlement/save.
6. Run runtime tree growth/cuts against the topology-aware generated sources
   from Step 3. Large sources expose topology-aware slab coverage, not a
   single atlas AABB spanning a seam.
7. Keep support graphs, action targets, ownership, revisions, and save IDs
   canonical and unchanged.

**Tests**

- Place, pick, rotate, construct, support, remove, and reload multi-tile items
  over every seam and both poles. No same-image collider/model duplication,
  duplicate canonical full cell, or second salvage is produced. Required
  side-midpoint images retain distinct `(item ID,image ID)` presentation and
  collision entries.
- Cover snapped anchors, half-step poses, free poses, asymmetric footprints,
  and tree anchors at exact outer boundaries, including upper alias `N`.
- Trees and large flora rooted beside a seam have identical generated wood and
  instances from either side and after save/reload.
- Falling trees/drops cross without a velocity flip, same-image duplicate
  body, or second settlement. Existing item and tree suites retain Torus
  behavior.

### Step 9: hydrology, weather, sky, and world-scope simulations

**Files**

- `world/hydrology/*`, `world/weather/*`, `world/climate/*`, `world/sky/*`,
  far-light and thermal-source registries, `world_map_codec.*` as required.

**Work**

1. Key water, snow, ice, thermal, room-air, and light-source state by canonical
   tile/column IDs. All six-neighbor flow and room flood fills use topology.
2. Preserve logical cell volumes and global Y water levels. Flow directions and
   measured openings are transformed into the target chart before use. Reuse
   the framed rivers and read-only projection from Steps 3 and 5.
3. Move sphere weather scalar fields to spherical direction sampling. Advect
   storm centres in a spherical/tangent model or another explicitly seamless
   model; do not reuse independent X/Z plane-wave wrapping.
4. Convert wind and emitter directions into the current unwrapped chart through
   the piecewise projection Jacobian. At an octant boundary, use the caller's
   unwrapped sector; do not average incompatible tangent frames. Precipitation
   still traces local chart -Y. Connect the CPU daylight helper to sky/weather
   presentation here and in Step 6.
5. Keep far-light, sky-occlusion, thermal, and glow indices canonical. Reuse
   Step 6's multi-image selection for far-light/glow rendering and apply the
   same rule to thermal and local gameplay queries.

**Tests**

- Rivers and local/reservoir flow cross seams without teleporting, losing
  volume, reversing a direction, or duplicating a body. Save/reload preserves
  the ledger and polyline frames.
- Weather, cloud cover, precipitation, wind, temperature, and polar snow are
  continuous from both sides and at both poles.
- Room air and heat propagate through a seam-built wall correctly; far lights
  and their shadows use the same nearby image as geometry.

### Step 10: enable creation and complete acceptance

**Work**

1. Add the world-shape selector. Torus is default. Sphere couples the size
   sliders to a square and labels the projection clearly.
2. Remove the hidden-development gate only after all previous tests pass.
3. Update `src/game/AGENTS.md` for `world/topology/`, this handoff's Progress
   section, and any affected modding/documentation conventions. Do not change
   `IDEA.md` without maintainer approval.
4. Record measured Torus/sphere generation time, chunk/mesh/light throughput,
   LOD upload volume, draw count, and frame time at the same size and quality.
   Profile seam-heavy travel with Tracy; do not optimize projection math before
   measuring.

**Required manual/device checks**

- Create Torus and Sphere worlds with the same seed and verify their respective
  previews and landing selection. Torus appearance must not regress.
- Walk north-to-south and back at ordinary and high speed. Cross every edge,
  side midpoint, and corner; check camera, terrain, textures, light, LOD, and
  weather continuity.
- Build and inhabit a multi-tile structure on each pole. Place walls, ceilings,
  furniture, lamps, trees/plants, and water; mine and rebuild across boundaries.
- Travel at least three regions away and back, autosave, exit, continue, and
  verify all edits, item support, actions, fluids, weather deposits, camera,
  and no `.tmp`/`.corrupt` leftovers.
- Repeat while cancelling generation, streaming, and during application exit.

## 5. Cross-cutting invariants

These are review requirements, not optional cleanup:

- **Canonical identity:** a tile/chunk/region/object has exactly one save ID.
  Distinct required signed images share that ID and are not second persistent
  objects. Only the same ID at the same signed image/pose is a duplicate.
- **One gameplay geometry:** physics, picking, support, lighting, near meshes,
  and LOD all use the same unwrapped chart and image transforms.
- **No independent axis wrap:** sphere canonicalization always uses the joint
  `(ix+iz)` parity. Independent X and Z modulo produces corner errors.
- **No hidden clamp:** outside coordinates are canonicalized, never treated as
  an empty world edge.
- **Frame-explicit APIs:** names/types distinguish canonical, unwrapped local,
  and spherical vectors. A bare `Vec3` at a subsystem boundary needs a comment
  stating its frame.
- **Determinism:** generation depends on canonical identity, seed, and explicit
  frame, never worker order, pointer address, or whichever image requested it.
- **Bounded jobs:** preserve immutable snapshots, revision rejection,
  cancellation, and bounded dispatch/publication. A turn change must not cause
  a whole-world rebuild.
- **Compatibility:** Torus and map-less fixture behavior is not rewritten to
  look more elegant; sphere behavior branches through the new abstraction.

## 6. Build and validation commands

Use bounded parallelism and the existing test registration:

```bash
cmake --build build --target app --parallel 8
cmake --build build --target world_logic_tests --parallel 8
ctest --test-dir build --output-on-failure -R 'sphere|wrap|preview'
ctest --test-dir build --output-on-failure -L gameplay
```

Also run the affected engine/save/integration suites and a Release build for
assertions that must remain active outside Debug. Device checks are separate
from default CTest. If no display/GPU is available, report them as unverified
and give the manual steps above rather than treating headless success as visual
validation.

## 7. Completion criteria

Sphere mode is complete only when:

1. All topology/projection invariants and subsystem seam tests pass in default
   headless CTest and Release.
2. Existing Torus tests and saves pass without behavior changes.
3. A character can traverse both poles, reverse direction, build there, save,
   reload, and continue with matching geometry, lighting, physics, and items.
4. LOD and streaming show no seam wall, duplicate signed patch image, missing
   required side-midpoint image, unsupported physics frame, or unbounded
   rebuild.
5. Manual rendering/device checks pass, or are explicitly reported as still
   unverified.
6. Measurements are recorded here and no unresolved correctness workaround
   (shader-only curvature, per-axis modulo, pole teleport, hidden clamp)
   remains.

## Progress

### Step 1 — baseline and projection/topology kernel (2026-12-10)

Done:

- Added `src/game/world/topology/sphere_octahedral.{hpp,cpp}`: the normalized
  square-domain octahedral forward/inverse projection, the deterministic
  South-Pole `(N,N)` inverse choice, projection version `1`, and the nominal
  `N/sqrt(4*pi)` radius. CPU-only; no World, renderer, asset or job dependency.
- Added `src/game/world/topology/surface_topology.{hpp,cpp}`: `Torus` via the
  existing `WorldWrap` (including legacy bounded Z), `SphereOctahedral` integer
  tile/chunk/region canonicalization with the joint `(blockX + blockZ)` parity,
  continuous canonicalization with the closed upper-bound alias rule,
  `SurfaceTransform` inverse/composition, tile/chunk image transforms, signed
  face steps, nearby-image enumeration, deterministic nearest-image tie
  ordering, sphere direction, chart versus spherical distance and
  yaw/quarter-turn frame conversion.
- Added `WorldShape` to `world/enums.hpp`.
- Registered the new sources in the `game` target and the headless
  `world_logic_cpu` library.
- Added `tests/unit/game/world/sphere_projection_tests.cpp` and
  `sphere_topology_tests.cpp`, registered as `game.world.sphere_*` with label
  `sphere`. Their 17 cases cover cardinal points, deterministic round trips,
  C0 continuity at the inner equator and octant lines, South-Pole
  representatives, 16 preimages per canonical tile/chunk/region, face-neighbour
  uniqueness outside the eight side-midpoint tiles, the exact `A`/`B` two-face
  adjacency, minimal/doubled side-midpoint holonomy, all four South sectors,
  four-quadrant local coverage at a side midpoint, continuous transforms and
  idempotent upper aliases, the DDA `N+1` grid-line distinction, rotated chunk
  image corners, transform composition/inversion and yaw/quarter-turn frames,
  nearest-image ties, Torus delegation, and North-to-South routes.
- Recorded the pre-change Torus baseline before any shared code branch. With
  `WorldGenSettings::fromSeed(20241128)`, 2x2 regions and the generator version
  current at this step:
  - region-array hash
    `16875050747803177440`;
  - encoded chunk hashes at slab `y = 22`, region `(0,0)`: chunk `(0,0)`
    `11077190202839674961`, `(5,11)` `10376926484298881236`, `(7,7)`
    `2881953080262710770`.
  These are asserted by `game.world.torus_baseline_region_and_chunk_hashes`.
- Existing Torus baseline stays green: `ctest -R
  'game.world.(wrap_|probe_|preview_)'` passed 128/128 and `ctest -R
  'game.(save|physics).'` passed 56/56.
- `cmake --build build --target app --parallel 8` succeeds. No device or
  visual checks were performed in this headless environment.

Not done at this step: `ChunkManager` authority, sphere
generation/climate, preview, rendering, physics, items, hydrology and the
creation selector remained steps 3–10. `sphericalDistance` is a central angle
in radians and chart distance is the straight unwrapped difference; no
geodesic navigation API is exposed yet.

### Step 2 — versioned world shape and creation model (2026-12-10)

Done:

- `WorldShape`, `TorusProjectionVersion`, `SphereOctahedralProjectionVersion`,
  `defaultProjectionVersion` and `validWorldDimensions` live together in
  `world/enums.hpp`. `sphere_octahedral::ProjectionVersion` now derives from
  the shared sphere constant instead of duplicating it.
- `WorldGenSettings` carries `shape` and `projectionVersion` alongside the
  existing seed/dimension model. `applyShape()` records the shape's projection
  version and forces a square atlas for a sphere; `setShape()` keeps the pair
  in step. The creation screen stores one `WorldShape` setting (Torus until the
  enablement step) and applies it to the settings it hands to `WorldGenTask`.
- `World` carries `shape` and `projectionVersion`, restores its settings pair
  with `setShape`, exposes `topology()` through `SurfaceTopology::fromWorld`,
  and makes `wrap()` close both axes for a sphere while preserving the legacy
  bounded-Z torus rule.
- `WorldGenerator::generate` installs the resolved shape before its first pass,
  and `WorldGenTask` resolves shape-owned dimensions before capturing worker
  settings so preview stages describe the same square atlas. A sphere input is
  rejected with a clear message until topology-aware generation (step 3); no
  half-supported sphere map can be produced or selected.
- `WorldMeta` format is now 5. `supportsWorldLoad()` accepts formats 4 and 5
  and rejects 3 and future formats. `shape` (missing = Torus) and
  `projectionVersion` (missing = 0) round-trip; format 4 descends to Torus
  only; a sphere requires projection 1 and positive square dimensions; unknown
  shapes, wrong projections, non-square sphere dimensions and malformed camera
  values (wrong types, non-finite numbers, negative distance) are rejected.
- `save_catalog::create` copies the shape/projection from the world settings
  and validates them. `readWorldMap` installs shape/projection from `world.json`
  before `GeneratedHydrology::build` or any terrain query, so an absent `GENS`
  v1 shape cannot revert a sphere save to Torus. `GENS` remains v1 and
  `world.json` was the sole shape authority at that step. [Format 6](feature-sets.md)
  also pins the shape in `FGEN` and checks agreement on load.
- `GameplayState::writeMeta` saves a sphere camera position and chart-relative
  yaw through the canonical topology image together; torus saves keep the
  existing values. Load restores the canonical frame directly.
- Added `tests/unit/game/world/sphere_world_tests.cpp` with eight cases:
  metadata defaults and format-5 sphere round-trip, invalid shape/projection/
  dimension rejection, invalid camera rejection, format-4 Torus metadata and
  load compatibility plus format-3 retirement, world topology selection
  (`World::topology()` and `wrap()`), the shared settings square/version model,
  hidden sphere generation, and save-catalogue shape authority installed
  before map queries. Registered under `game.world.sphere_world_*` with label
  `sphere`.
- Updated `src/game/AGENTS.md` for the format-5 shape authority and the
  `World::topology()`/shape settings contract.

Validation on 2026-12-10:

- `game.world.sphere_world_*` passed 8/8.
- Focused `game.world.(sphere_|wrap_|torus_baseline|dimension_|world_map_roundtrip|save_)`
  passed 49/49; the recorded Torus region/chunk hashes are unchanged at
  generator 56.
- `ctest -L save` passed 67/67.
- `ctest -R 'sphere|wrap|preview'` passed 162/162.
- `ctest -L gameplay` passed 896/896 in the configured Release build.
- `cmake --build build --target world_logic_tests --parallel 8` and
  `cmake --build build --target app --parallel 8` succeed. No device or visual
  checks were performed in this headless environment.

Not done: `ChunkManager` topology authority, sphere generation/climate,
preview, rendering, physics, items, hydrology and the creation selector remain
steps 3–10. Saves created at step 2 record format 5 and the Torus shape unless
a test fixture sets another shape. The sphere generator guard was intentional
and was replaced by step 3.

### Step 3 — topology-aware generation and climate (2026-12-10)

Done:

- Added `src/engine/generation/noise_3d.hpp`: allocation-free, deterministic
  smooth 3D value noise and fBm used by sphere surface fields.
- Added `src/game/world/topology/surface_field.{hpp,cpp}`, the single
  continuous-field entry point. Torus delegates to the original
  `SoilGenerator::field`/`unit` calls unchanged. Sphere evaluates `value`,
  `elevation`, `temperatureNorm`/`temperatureC` and `humidity` from the shared
  unit direction, with a starting angular frequency of `N/(2*pi*scale)`.
  Per-cell values hash the canonical tile, so every signed image agrees.
- Added `src/game/world/generation/sphere_generation.cpp`:
  - height, humidity and temperature from the shared sphere direction;
  - water-distance BFS and a priority-flood drainage graph whose neighbour
    steps use `SurfaceTopology::stepRegion`, never independent X/Z modulo;
  - one oriented coarse river polyline per retained mouth, stored in a signed
    unwrapped chart anchored at its source;
  - ordinary latitude-driven biomes/features (beach, permafrost, glacier, sea
    ice, ice sheet, coral, dunes, vegetation, clearings) with no Torus Ice
    Grave band and no atlas-row polar feature; generator 90 adds sphere polar
    Ice Grave caps around the atlas centre and corners.
- `TerrainNeighborhood` now carries the shape's `SurfaceTopology` and
  `SurfaceField`. `assemble` captures the 5x5 signed sphere region halo with
  each image's turn and rotates `RiverInfo::flow` for a `Rotate180` image.
  `at()` resolves a sphere query through the joint-parity signed offset.
- `TerrainSampler` has one continuous sphere height path
  (`normalHeightsAt` -> `SurfaceField::surfaceYAt`), sphere sea fill, seam-free
  `belowSea`, and cube-only terrain at this stage. Torus sampling, coasts,
  cliffs, landforms and Ice Grave remain on the existing code path.
- `world_climate` adds `seasonalAmplitudeSphere`/`seasonalOffsetSphere` and a
  sphere `at()` branch. Latitude comes from `direction.y`, so seasonal
  amplitude vanishes at the equator and both poles are symmetric. Step 3 kept
  Ice Grave disabled for a sphere; generator 90 now selects sphere polar caps
  and `features::polarWeight` resolves their folded neighbors through the
  topology.
- Added the shared CPU daylight helper
  `daylightFactor(sunDirection, surfaceDirection)` in `world/sky/day_night.hpp`.
  It mirrors the sky's twilight band; overhead sky exposure stays separate.
- `snow::polar::Baselines` evaluates a sphere world from the shared direction
  and dated sphere climate, so starting polar packs sit at both poles rather
  than along atlas rows; the equator has no polar baseline pack.
- `RIVR` is now v2 and appends one image-frame byte per river point when a
  world carries oriented paths. Torus and legacy payloads stay on v1 and encode
  byte-identically. The reader accepts v1 and v2. `river_profiles.dat`
  fingerprints now include world shape and projection.
- `save_catalog::readWorldMap` installs shape before any query and, at this
  step, skipped the Torus `GeneratedHydrology` build for a sphere. Generator 59
  later builds it for sphere maps; see "Sphere hydrology" below.
- Added `tests/unit/game/world/sphere_generation_tests.cpp` covering map
  generation, Ice Grave absence, determinism, spherical-latitude climate and
  seasonal amplitude, seam-consistent terrain sampling at all four edges and
  corners, inner-equator/octant C0 continuity, canonical per-cell values,
  daylight, RIVR frame round-trip, a saved sphere map round-trip without a
  Torus hydrology build, and pole-versus-equator starting snow. The former
  hidden-generation test now asserts a fixture-generated sphere map.
- Updated `src/game/AGENTS.md` for `surface_field`, sphere generation, the
  Torus-only Ice Grave rule and `RIVR` v2.

Validation on 2026-12-10:

- `ctest -R 'game.world.sphere'` passed 33/33.
- Focused `game.world.(torus_baseline|wrap_|probe_|preview_|climate_|soil_|vegetation_|generation_|terrain_)`
  passed 184/184; the recorded Torus region/chunk hashes are unchanged.
- `ctest -L save` passed 67/67.
- `ctest -L gameplay` passed 905/905 in the configured Release build.
- `cmake --build build --target world_logic_tests --parallel 8` and
  `cmake --build build --target app --parallel 8` succeed. No device or visual
  checks were performed in this headless environment.

Deliberately deferred and explicit limitations:

- At this step sphere had no `GeneratedHydrology` and no river carving. That
  was completed by generator 59 (see "Sphere hydrology" below).
- Most complex Torus landmarks (cliffs, ravines, volcanoes, salt flats,
  badlands, floodplains, deltas and their wetland clusters) are not selected
  on a sphere yet. Generator 60 selects and shapes plateaus and craters through
  the shared seam-safe relief selector, including the small-atlas crater
  fallback and seam-consistent region/water queries; the remaining families
  still have Torus-only selection and geometry. The staged parity plan is
  [`sphere-world-landmarks.md`](sphere-world-landmarks.md).
- Starting with generator 62, sphere terrain uses the shared natural ramp and
  corner rules. The rules read canonical voxel heights across folded atlas
  edges, and signed chunk and LOD images rotate the resulting profiles with
  the local chart. Earlier sphere saves retain their cube-only baseline.
- Soil, ground-cover and vegetation micro-fields still use the Torus periodic
  helper with the atlas period; terrain heights and climate are the seam-free
  fields above. Canonical chunk generation is single-valued, so this is a
  visual crease rather than a hole, but it is not yet C0 at every seam.
- Flora/tree generation remains canonical (it no longer depends on an atlas
  row) but oriented anchor/skeleton image transforms are step 8.
- `ChunkManager` image residency, preview, rendering, physics, items and the
  creation selector remain steps 4–10. Sphere stays hidden in normal play.

### Step 3.1 — Torus-like sphere elevation calibration (2026-12-11)

Done:

- Recalibrated `SurfaceField::elevation` to the Torus `getHeight` composition:
  a low-frequency continent field raised to 1.35, a squared upland field gated
  by the continents (weight 0.26), and one small detail octave. The old 0.56
  land bias was removed.
- Added a monotonic soft cap from normalized height
  `HeightProfile::MountainStart` (0.60). It peaks at 0.84, below
  `HeightProfile::MountainTop` (0.85), so a sphere cannot reach the `heightToY`
  clamp and no region can sit on a flat `PeakY` plateau. The old curve put 5%
  of sampled regions at that clamp.
- Bumped `WorldMeta::GeneratorVersion` to 57 (`SphereHeightVersion`). Torus
  generation and its saved output are unchanged.
- Added the CTest case
  `game.world.sphere_elevation_matches_the_torus_height_distribution`, which
  aggregates nine seeds and asserts the median, water share, highland share
  and the absence of peak plateaus. The sphere map/river codec tests now build a
  32-region atlas, because a 16-region atlas is too coarse for the new, wetter
  seed 4242 map to grow a connected reach.
- Measured aggregate over nine seeds (uniform sphere directions), old sphere
  versus Torus versus new sphere:

  | field | old sphere | Torus | new sphere |
  | --- | --- | --- | --- |
  | median | 0.553 | 0.447 | 0.448 |
  | p90 | 0.791 | 0.621 | 0.627 |
  | p95 | 0.850 | 0.665 | 0.672 |
  | p99 | 0.955 | 0.733 | 0.743 |
  | max | 1.000 | 0.898 | 0.821 |
  | water | 38.8% | 64.8% | 65.3% |
  | above 0.70 | 21.7% | 2.5% | 3.0% |
  | at/above 0.85 | 5.08% | 0.01% | 0% |

Validation: full `ctest --parallel 8` passed 1004/1004 (`-L world` 796/796,
`-L save` 67/67); `world_logic_tests` and `app` build.

### Step 3.2 — continuous sphere chunk base and soil retention (2026-12-12)

Done:

- Added `HeightProfile::heightToYContinuous`, the unrounded form of the shared
  height curve. Region heights still use the integer `heightToY`.
- `SurfaceField::surfaceY` now builds the sphere chunk base from the continuous
  curve. Previously it used the integer function, so the base was a one-metre
  staircase before relief was added. Every stair edge has slope 1.0, and the
  shared soil-retention rule strips soil once slope reaches 0.75; this is why
  sphere land read as bare rock with soil only in isolated pockets.
- Bumped `WorldMeta::GeneratorVersion` to 58 (`SphereSoilVersion`). Torus
  generation and its saved output are unchanged.
- Added continuous-curve checks to `terrain_height_profile`.

Measured per-region soil retention with the production sampler (seed 4242,
128-region worlds, land columns only):

| shape | slope >= 0.25 | slope >= 0.5 | fully stripped | mean retention |
| --- | --- | --- | --- | --- |
| sphere before | 29–76% | 26–71% | 15–42% | 0.31–0.74 |
| sphere after | 28–87% | 0.4–40% | 0–4% | 0.70–0.99 |
| Torus | 18–54% | 0–30% | 0–4.8% | 0.69–1.00 |

The remaining steep-sphere samples are mountain regions, like the steep Torus
samples; ordinary plains now keep their soil and ground cover.

Validation: full `ctest --parallel 8` passed 1004/1004; `world_logic_tests` and
`app` build. The seam-consistency check now allows a 1 cm difference between the
two distinct directions either side of an octant fold; the old 1e-3 tolerance
only held because the integer base rounded both sides to the same metre.

### Step 4 — spherical creation/overview preview (2026-12-10)

Done:

- Added `world/preview/preview_sphere.{hpp,cpp}`. It builds one preview mesh
  from the eight projected octants at 64 subdivisions per octant edge, with
  duplicated boundary samples so every shared edge lands on identical
  positions. Each triangle stays inside one quadrant and one side of the inner
  equator; no quad is interpolated across a fold. Vertices are unit sphere
  directions scaled by the preview-only radius, and the geometric normal is
  that same smooth direction.
- Sphere picking is a 3D triangle raycast against the same mesh, accelerated
  by atlas-space AABB patches. Sun/moon occluders share the existing body
  sphere test. The winning hit direction goes through
  `sphere_octahedral::atlasFromDirection`, so the preview and generation agree
  on the canonical region/tile; the upper alias `N` folds to the last owned
  region for a valid canonical lookup. No barycentric UV interpolation is
  used across a seam.
- The creation widget now branches on `World::isSphere()` for the preview
  mesh, orbit bodies and picking; the Torus path keeps `preview_planet`
  unchanged. Sphere orbit bodies use a tilted circular orbit clear of the
  planet silhouette.
- Added `shaders/atlas_sphere/{atlas_sphere.vert,atlas_sphere.frag,
  varying.def.sc}` and the `atlas_sphere` render program. It shares the
  atlas background, sky and body passes, uses smooth sphere normals, applies a
  small preview-only radial vertex offset from the relief height, and maps the
  relief gradient through a local octahedral tangent frame. Sphere texture
  sampling clamps at the atlas square instead of repeating; atlas symbol
  stamps and relief gradients also clamp because the square's opposite edges
  are different points of the sphere.
- Added a DEV_BUILD-only `ANYM_SPHERE_WORLD` switch to `CreateWorldState`.
  It generates a hidden spherical world so the preview can be inspected, but
  CHOOSE stays disabled: sphere gameplay/rendering/streaming remain later
  steps and the mode is still absent from the normal creation menu.
- Added `tests/unit/game/world/preview_sphere_tests.cpp`, registered as
  `game.world.preview_sphere_*` with the existing `preview` label. Its five
  cases cover octant/fold splits, shared-edge and pole positions, every region
  in 2x2 and 4x4 atlases, exact and off-axis pole picking, corner/edge/centre
  landing agreement with the flat map, and orbit clearance.

Validation on 2026-12-10:

- `ctest -R 'preview_sphere|preview_planet'` passed 14/14; the existing Torus
  planet preview tests are unchanged.
- `ctest -R 'sphere|wrap|preview'` passed 176/176.
- `ctest -L gameplay` passed 910/910 in the configured Release build.
- `python3 generate_assets.py` compiled both `atlas_sphere` stages and added
  only the new `atlas_sphere` shader key.
- `cmake --build build --target world_logic_tests app --parallel 8`
  succeeds. No device or visual checks were performed in this headless
  environment, so the new shader and sphere silhouette are unverified on a
  GPU.

Deliberately deferred and explicit limitations:

- Sphere planet preview is available only after generation publishes the
  world, matching the existing Torus behaviour during generation. The stage
  overview remains the flat atlas.
- `ChunkManager` image residency, sphere gameplay rendering, physics, items,
  hydrology and the creation selector remain steps 5–10. Entering sphere
  gameplay stays blocked.
- Relief on the sphere remains preview-only radial vertex offset and
  normal/UV perturbation; no gameplay vertex warp or curved collision was
  added.

### Step 5 — chunk lookup, meshing, editing, raycast and near light (2026-12-10)

Done:

- `ChunkManager::topology()` now exposes the live `SurfaceTopology`; it is
  recomputed from `World` so headless fixtures that install dimensions after
  manager construction keep the previous live behaviour. Tile/chunk/region
  lookup, full-cell lookup and water-column lookup use its integer rule.
  `canonicalTileZ`/`canonicalChunkZ` remain only on Torus liquid paths.
- Streaming rings and the work queue use topology. `LocationManager` enumerates
  signed region rings and loads each canonical region once; `CameraWorkQueue`
  measures to the nearest signed chunk image and orders seam ties by squared
  distance, signed x, signed z, turn, then age and canonical identity.
  `withdrawOutside` uses the same nearest-image distance.
- Mesh jobs remain keyed by canonical chunk identity/revision. Neighbour
  capture canonicalizes signed face chunks through the topology, and the
  worker's `NeighbourFn` returns the canonical cell seen through the image
  turn. `ChunkMesher::Neighbour` rotates `TileShape` and, through a new
  `SolidCellSnapshot` adapter, compound pieces, environmental geometry and
  their openings for a Rotate180 image. `hasNoGeometry` reads the same
  oriented face cells.
- `tile_geometry::TilePiece::rotated180()` and
  `CellGeometry::rotated180()` rotate a cell about its vertical centre.
  Plane offsets use `d' = d - nx - nz`; piece translation flips sign.
- `WorldEditor` canonicalizes every edit through the topology, rotates authored
  shapes, struck faces and piece placements for a Rotate180 image, and remeshes
  the oriented canonical face neighbour. Edited induced positions in
  `BlockChange` stay canonical.
- `castTileRay` runs in the caller's signed unwrapped chart. Each cell selects
  its canonical owner with the integer rule, transforms ray origin/direction
  into canonical cell coordinates for a Rotate180 image, intersects there and
  transforms the hit normal back. The result keeps canonical tile, piece and
  revision data plus the unwrapped hit position and normal. The placement
  offset is the canonical delta to the unwrapped placement cell for a sphere
  and the existing face step for Torus.
- `SunLightPropagator` and `BlockLightPropagator` resolve chunk neighbours
  through the topology. Their halo inputs carry a per-slot `SurfaceTurn`;
  Rotate180 slots map local x/z to canonical `(15-x, 15-z)`, and block emitters
  (including cone directions) are rotated into the target's unwrapped chart.
  The light volume manager's independent 27-chunk halo uses the same rotation
  through `LightVolume::build`/`buildCover`.
- Added `SurfaceTopology::regionImages` and `nearestRegionImage` for region
  streaming and unload distance.
- Added `tests/unit/game/world/sphere_chunk_tests.cpp`, registered as
  `game.world.sphere_chunk_*` and `game.world.sphere_topology_region_*` with
  label `sphere`: canonical alias lookup on all four side-midpoint quadrants
  and all four South sectors, rotated neighbour shape/geometry, a shared
  side-midpoint face culled through the rotated canonical wall but not when
  the wall is on the canonical far side, raycast and edit across the side
  midpoint, sunlight attenuation across the seam, block light crossing the
  same seam, nearest topology-image work-queue ordering, and region-image
  enumeration/nearest distance.
- Updated `src/game/AGENTS.md` for the `ChunkManager::topology()` authority,
  oriented halos and the unwrapped DDA contract.

Validation on 2026-12-10:

- `ctest -R 'game.world.sphere_chunk_'` passed 7/7; the region-image case is in
  the same `sphere` label set.
- `ctest -R 'sphere|wrap|preview'` passed 184/184.
- `ctest -L save` passed 67/67.
- `ctest -L gameplay` passed 918/918 in the configured Release build.
- `cmake --build build --target world_logic_tests app --parallel 8`
  succeeds. No device or visual checks were performed in this headless
  environment.

Deliberately deferred and explicit limitations:

- Sphere rendering, physics and streaming images remain steps 6–7. The chunk
  manager still stores one canonical handle per chunk; signed image residency
  belongs to drawing/collision, so this step verifies oriented lookup, meshing
  inputs and canonical light data rather than a visible sphere world.
- Hydrologically generated sphere rivers were not carved at this step; that
  deferral is resolved by generator 59 (see "Sphere hydrology" below) and the
  runtime weather/hydrology state remains step 9. Chunk-job water columns are
  canonicalized, but snow/ice `SnowCover` slabs stay keyed by canonical chunk
  and are rotated only when presented through an image; full multi-image
  snow/ice selection and deposition are step 9.
- Tree/flora anchors, structure overrides and placed items remain canonical or
  Torus-shaped until step 8. Their image coverage is not yet part of mesh or
  light halos.
- `ChunkManager` ceiling/structure/tree region queries still use canonical
  region storage; they do not yet enumerate duplicate side-midpoint images for
  global searches.

### Step 6 — oriented rendering, streaming and terrain LOD (2026-12-10)

Done:

- Added `imageRelativeTransform` to `engine/render/renderer_api.hpp`. It
  places a mesh stored in `[0,sizeX) x [0,sizeZ)` at a signed chart origin and,
  for a `Rotate180` image, rotates it 180 degrees about the square's vertical
  centre. The transform is built in double like `relativeTransform`; Y is
  never rotated and the signed square keeps the same axis-aligned bounds.
- Added `PatchImage`, `PointImage`, `SurfaceTopology::nearestPatchImage`,
  `patchImages`, `nearestPointImage` and `pointImages`. They return the
  deterministic nearest signed image of a square patch or continuous point
  (with the fractional offset reflected for a `Rotate180` image) and enumerate
  every required signed image intersecting a bounded chart rectangle. At a
  side midpoint one canonical object legitimately contributes two distinct
  images; both are drawn from one canonical cache entry.
- `GameplayState` draws near chunks in the sphere's caller chart. It
  enumerates signed images with `chunkImages` around the eye, deduplicates by
  signed image rather than canonical ID, and draws each image from the shared
  canonical mesh. A side midpoint legitimately draws the same canonical chunk
  twice, with opposite turns. Light volumes stay canonical chunk-local, so
  rotated images add no mesh, light or region work.
- **Canonical material frame.** `ImageFrameUniforms` supplies a stable
  per-draw `u_image_frame` uniform. A rotated image's material shader maps the
  unwrapped world position back with `canonical = K - unwrapped`
  (`K = canonicalOrigin + unwrappedOrigin + size` in XZ), so triplanar
  weights, texture phases, ground cover, water/lava patterns and normal maps
  sample the canonical atlas on both sides of a seam. The normal-mapped result
  is rotated back into the unwrapped shading frame. Identity draws share a
  disabled uniform. Covered by
  `sphere_render_image_frame_maps_rotated_world_to_canonical`.
- **Spherical sun frame.** `sphere_octahedral::sunInAtlasFrame` expresses the
  sun in the local atlas tangent frame through the forward projection
  Jacobian (Gram-Schmidt orthonormalized), and `SurfaceSunUniforms` caches a
  per-draw `u_surface_sun`. `surfaceSunLight` and foliage translucency use it,
  so normal-map sun facing and direct-sun strength follow the local sphere
  direction instead of one global chart `+Y`; unbound programs still fall
  back to `u_sky_sun`. Covered by the two `sphere_render_sun_frame_*` cases.
  The uniform is canonical-frame: block/terrain normals remain canonical and
  a `Rotate180` image does not turn the sun a second time (that made slopes
  shade differently on the two sides of a seam). `terrain_lod` evaluates the
  direction per vertex from `u_lod_sun_frame` in `shaders/sphere_sun.sh`, so a
  large root patch cannot split a seam into day and night; joins bind the
  per-draw direction at their window centre.
- Distant terrain enumerates every required signed image of each canonical LOD
  patch with `patchImages` and applies the image turn in the model and
  shadow-caster transforms, while keeping the mesh, material/cover/water maps
  and cache entry canonical. `TerrainLod::sphereViewLimit` and
  `TerrainLodManager` clamp a sphere view/far plane so the root ring fits
  inside one atlas period; a world too small for one root disables distant
  terrain instead of introducing a world wall. The High preset's full range is
  unchanged on default-sized worlds. Sphere patch selection runs in one
  signed unwrapped chart on both axes and canonicalizes each result through
  the joint parity rule, so the reflected partner coordinate survives the
  seam; distance, culling and detail coverage use the nearest signed patch or
  chunk image. Detail joins map their signed columns and LOD patches through
  `canonicalTile`, sampling the detailed and LOD sides through their own image
  frames so a seam-edge vertex is inside the LOD patch as its matching upper
  alias. `SurfaceSampler::canonicalColumn` canonicalizes every two-coordinate
  sample as one pair, so an alias `N` samples the reflected canonical column
  rather than the opposite atlas edge; this removes the false LOD walls that
  appeared along the atlas and pole seams.
- **Structures and casters.** `StructureLod` enumerates `patchImages` for each
  drawn slab and shadow caster, rotates the canonical mesh and material frame,
  and keeps one canonical proxy. The near chunk shadow-caster pass in
  `GameplayState` enumerates `chunkImages` around each light and places every
  required image with the same transform as the main pass.
- **Foliage, trees and items.** `FloraRenderer` enumerates signed chunk images
  around the eye, draws each required image from the shared plant cache, and
  adds `pi` to instanced yaw for a rotated image. `TreeRenderer` places crowns
  and billboards at the nearest `PointImage`/`RegionImage` and turns their
  yaw; culling widens for the mirrored crown. `ItemPresentation::relativePose`
  places a free/snapped pose at `nearestPointImage` and composes a 180-degree
  Y rotation, so placed models and drops keep one canonical ID.
- **Far lights and glare.** `visibleFarLights` gained a topology overload:
  on a sphere it enumerates every required signed image of a far light that
  reaches the eye, so a side-midpoint emitter contributes through both
  oriented faces while shadow slots remain per canonical source. `drawGlare`
  does the same and turns a spotlight cone for a rotated image. Covered by
  `sphere_render_far_light_images_keep_side_midpoint_pair`.
- `tests/unit/game/world/sphere_render_tests.cpp` was extended with six
  cases: the material K mapping, nearest point-image reflection, the two
  required point images, the local sun radial component, the North-Pole sun
  frame, and the two far-light images.

Validation on 2026-12-10:

- `ctest -R 'game.world.sphere_render_'` passes 11/11.
- `ctest -R 'sphere|wrap|preview|torus_baseline'` passed 196/196.
- `ctest -R 'terrain_lod|lod_'` passed 47/47.
- `ctest -L save` passed 67/67; `ctest -L gameplay` passed 928/929 with one
  pre-existing load-timing test flaking under load (it passes alone).
- `cmake --build build --target world_logic_tests app --parallel 8` succeeds
  and `python3 generate_assets.py` compiles the changed shaders. No device or
  visual checks were performed in this headless environment.

Deliberately deferred and explicit limitations:

- **Detail joins.** The join mesh still uses `WorldWrap::relativeWindow`, so a
  join window that crosses an atlas edge is drawn at the wrapped translation
  rather than through the oriented topology image. Chunks, patches,
  structures, foliage, trees, items, far lights and shadow casters are
  oriented; the near/detail join band is the remaining renderer.
- **Camera-centred texture windows.** Sky occlusion, distant glow, the
  weather map and the sky/cover windows still recentre on canonical camera
  coordinates. Step 7 now supplies the signed unwrapped runtime pose and
  rebases it into the canonical block, but these windows still need the
  double-buffered turn rebuild described there.
- The far-light shadow atlas keeps one cube per canonical source id; a
  side-midpoint duplicate image contributes its per-pixel term and glare but
  shares that source's shadow map.
- No device or GPU validation has been performed. The shader material frame
  and spherical sun are compiled and CPU-tested but not visually verified, so
  rotated texture/normal continuity and per-image daylight remain unverified
  on hardware.
- Streaming evaluates canonical regions; `RegionStore` still owns one copy per
  region, which is preserved intentionally.

### Step 7 — player camera, physics and seamless pole travel (2026-12-10)

Done:

- `VoxelCollision` now owns one disposable static slab per signed chunk image
  instead of one per canonical chunk. A sphere slab carries its `SurfaceTurn`;
  a `Rotate180` image is built from the same canonical snapshot with a
  half-turn body pose at the signed origin plus one chunk on X/Z, so its world
  bounds are exactly the caller's signed chunk square. `cellAt` inverts the
  turn before resolving the canonical tile and piece, and `readyAt` uses the
  signed image key. The Torus branch keeps the original independent X/Z modulo
  and legacy bounded Z unchanged.
- `GroundedProbe` keeps a sphere's feet in the caller's signed unwrapped chart.
  `feetD()` no longer wraps a sphere, gravity stays local `-Y`, and `rebase`
  is the one deliberate frame change: it builds the target collision images,
  checks the whole character footprint is ready, then applies the topology
  block transform to the feet and `pi` to the chart-relative yaw. A failed
  readiness check restores the old chart and retries later. Placed-item bodies
  remain on their Torus-shaped path and are intentionally not attached to a
  sphere probe before step 8.
- `GameplayState` keeps the player camera and probe unwrapped. The old
  per-frame independent X/Z wrap now runs only for Torus. A sphere rebases when
  the camera leaves the canonical atlas block or changes canonical region, and
  the region, chunk, snow and ice lookups canonicalize through the joint
  topology rule instead of wrapping X and Z separately. Ice contact reflects
  the local footprint fraction for a rotated image. Camera save uses the block
  transform rather than `canonicalPoint`, so an exact atlas boundary saves the
  applied turn with the pose.
- `physics::Character::setFeet` can preserve the current vertical speed during
  a rebase; existing callers keep the resetting default.
- Added `tests/unit/game/world/sphere_physics_tests.cpp`, registered as
  `game.world.sphere_physics_*` with label `sphere`. Its five cases walk across
  every side midpoint and the South-Pole corner with stable support, walk the
  full North-Pole-to-South-Pole diagonal and back to the same canonical tile,
  cross the exact North-Pole vertex off-axis, verify oriented collision
  residency is stable and duplicate-free at a side midpoint, verify a rebase
  preserves the canonical cell and adds the half-turn to yaw, and round-trip a
  crossing camera pose and yaw through canonical `WorldMeta`.

Validation on 2026-12-10:

- `ctest -R 'sphere_physics_'` passed 5/5.
- `ctest -R 'sphere|wrap|preview'` passed 200/200.
- `ctest -R 'probe_|wrap_z_grounded_probe_crosses_pole'` passed 6/6.
- `ctest -L save` passed 67/67; `ctest -L gameplay` passed 934/934.
- `cmake --build build --target world_logic_tests app --parallel 8` succeeds.
  No device or visual checks were performed in this headless environment.

Deliberately deferred and explicit limitations:

- **Detail joins and camera-window turns.** The detail-join band still uses
  `WorldWrap::relativeWindow`. Sky occlusion, distant glow, the weather map and
  the sky/cover windows still index the canonical frame; the player now rebases
  into the canonical block at each seam, but the explicit double-buffered
  turn-rebuild path for those windows is not implemented or device-verified.
- **Placed items, drops and falling trees.** Their collision and physics paths
  remain Torus-shaped until step 8. A sphere probe leaves placed-item bodies
  disabled rather than running a half-migrated image path. There are no other
  dynamic character bodies in the probe world yet, so a rebase currently
  transforms the character, camera, yaw and terrain residency only.
- **Hydrology, weather and ice runtime.** Sphere snow/ice and weather remain
  step 9. The camera-facing focus used by snow and ice now canonicalizes
  through the topology, but their runtime fields and deposition are unchanged.
- The creation selector still hides sphere mode. No GPU/device camera, pole
  travel or save/reload-in-game check has been performed.

### Step 8 — placed items, drops, trees and flora (2026-12-10)

Done:

- `PlacedItemStore` and `LooseDropStore` now own a `SurfaceTopology` instead of
  a bare `WorldWrap` (`setWorldWrap` remains a Torus shorthand). Canonical
  saves keep one record per object; a sphere free pose reflects its rotation
  when the continuous canonical point lands in a `Rotate180` image, a snapped
  pose gains two quarter turns, and the closed upper alias `N` is preserved.
- Added `PlacedItemImage`, `LooseDropImage`, `nearestImage`, `images`,
  `imagesInChunk`, `ResidencyImage` and `ImageResidency`. They enumerate every
  required signed image by transformed bounds and deduplicate by signed image,
  never only by canonical ID. `query` still returns each saved ID once.
  `imageResidencyFor` gives distinct `(placed ID, signed image anchor, turn)`
  presentation and collision entries at a side midpoint while the store keeps
  one record.
- Authored full cells canonicalize through `SurfaceTopology`; a record's
  aliased image therefore cannot write a duplicate or a different canonical
  full cell. `fullCellSnapshot`, `worldBounds` and save codecs remain
  canonical.
- Placement evaluates footprints, terrain overlap, placed support and item
  overlap in the caller's continuous unwrapped chart on a sphere, then stores
  the canonical pose. Snapped quarter turns and half-step anchors are
  canonicalized with the integer/continuous rules; `alignToSurface` still
  returns the unwrapped hit frame.
- Picking (`castPlacedItemRay`, `castWorldRay`) and placed support enumerate
  signed images and report the nearest `(ID, image)` hit. `PlacedRayHit` carries
  the image turn. `PlacedItemCollision` keys one static body per
  `(placed ID, signed image, turn)` and builds it from the image pose;
  `GroundedProbe` now attaches item bodies on a sphere and refreshes them on
  rebase.
- Loose drops use the same image queries. `LooseDropBodies` builds one body per
  required signed image and canonicalizes the settled pose back through
  `canonicalPose`, so a reload cannot create a second drop or item. Settlement
  searches the canonical cell through the joint topology rule.
- `WorldItems` receives `World::topology()` from gameplay. Placed-light
  positions and cone directions are canonicalized with the image turn; the
  published light record stays one canonical source.
- `falling::Simulation` traverses, fractures and deposits through the live
  topology: shock cells and deposit cells use the integer rule, checkpoints
  save canonical pose/rotation/horizontal velocity, and `Simulation::rebase`
  transforms live bodies (including settling deposits) when the camera
  rebases. `GameplayState` calls it from `rebaseCameraToCanonical`.
- Canonical tree columns stay canonical. A sphere chunk image rotates the
  whole canonical chunk, trees included, so `makeTreeColumn` adds no
  cross-atlas duplicate; large/small flora instances and wood are still a pure
  function of canonical chunk identity and survive save/reload. Broad species
  (footprint >= 16 m or a landmark) are rejected when their crown or roots
  would cross the atlas edge, and `TreeVersion` 6 records the placement
  change. `TreeRenderer` gathers and wishes for regions through the signed
  topology images, so crowns and billboards across a seam are visible at
  their real distance instead of being filtered out by independent X/Z wrap.
- Added `tests/unit/game/world/sphere_items_tests.cpp` with eight cases:
  side-midpoint one-record/two-image identity and residency, placement/picking
  across the seam, the upper alias and reflected free rotation, codec reload
  with unchanged images and full cells, snapped-yaw image round trip, the South
  corner as one record across opposite images, loose-drop image identity and
  idempotent settlement, and support through a rotated supporter image. Added
  `tree_sphere_canonical_column_has_no_seam_duplicate`.
- Updated `src/game/AGENTS.md` for the topology-aware item/drop stores,
  per-image collision and picking, falling payload rebase and the tree-column
  rule.

Validation on 2026-12-10:

- `game.world.sphere_item_*` and `game.world.sphere_loose_drop_*` passed 8/8;
  `tree_sphere_canonical_column_has_no_seam_duplicate` passed.
- `ctest -R 'sphere|wrap|preview'` passed 209/209; the recorded Torus
  region/chunk hashes are unchanged.
- `ctest -L save` passed 67/67; `ctest -L gameplay` passed 943/943.
- `cmake --build build --target world_logic_tests app --parallel 8` succeeds.
  No device or visual checks were performed in this headless environment.

Deliberately deferred and explicit limitations:

- **Distant structure slabs at an atlas seam.** Canonical chunk wood, chunk
  images, `StructureLod` patch images and the sky projections are topology
  aware, but a massive tree whose canonical `structure_voxels::Source::bounds`
  physically spans the atlas square still relies on the existing canonical
  X-wrap projection. Its near chunks are correct; a dedicated seam-aware slab
  planner for `structure_voxels` remains follow-up work.
- **Runtime hydrology, weather and ice.** Water/snow/ice runtime state and
  deposition remain step 9. Placed full-cell and light projections use the
  topology; reservoir flow and weather advection do not yet.
- The creation selector still hides sphere mode. No GPU/device placement,
  pickaxe, tree-fall or save/reload-in-game check has been performed.

### Step 9 — hydrology, weather, sky and world-scope simulations (2026-12-10)

Done:

- `world_weather::at` now has a sphere branch. Cloud cover, precipitation,
  temperature offset, wind angle and wind speed are sampled from the shared
  unit direction through seeded 3D value noise, so every outer edge, South
  corner alias and both poles are ordinary positions. Storm centres drift by
  rotating the sampled direction about a seeded great-circle axis instead of
  subtracting atlas X/Z plane waves. The wind tangent is projected through the
  same Gram-Schmidt Jacobian frame as the sun
  (`sphere_octahedral::atlasVectorFromSphere`,
  `SurfaceTopology::directionToChart`) and turned into the caller's signed
  image. `Sample::daylight` now carries `daylightFactor` from the local surface
  direction through the shared CPU helper.
- `weather_history::Cache` canonicalizes a sphere cell with
  `SurfaceTopology::canonicalTile`, so a signed image and its rotated alias
  share one dated weather cell; Torus keeps the existing X wrap and legacy Z
  clamp.
- `Reservoirs` owns a `SurfaceTopology` (`setTopology`). Local cell keys,
  `creditLocal`, `adoptLocal` and the six-neighbour `flow`/`fillCut` use the
  joint canonical rule. A horizontal step is taken from the source's identity
  image through `stepTile`, carries the target `SurfaceTurn`, and rotates a
  partial-cell `fluid::Profile` with `rotated180()` before the shared face is
  measured. Vertical flow is unchanged. `ChunkManager` installs the live
  topology, and `waterAccess`, `fluidProfileAt`, `waterSourceAt`,
  `waterSinkAt` and `waterOpeningAt` canonicalize through it (including a
  turned target profile). At this step a sphere world owned a local/rain/melt
  ledger even though it had no `GeneratedHydrology`; generator 59 adds the
  generated reach/basin graph too.
- Snow and ice terrain adapters distinguish settlement canonicalization from
  weather-query canonicalization. Torus settlement keeps its historical
  X-wrap/closed-Z contract; a sphere overrides both to
  `topology.canonicalTile`. `SnowSettlement` canonicalizes deposits, melts,
  pack edits, weather cursors and restore validation jointly; `precipitation`
  uses the query form. `surface_ice::Simulation` and `breakPatch` canonicalize
  their columns jointly. `ChunkSnowTerrain` and `ChunkIceTerrain` implement the
  sphere override through `ChunkManager::topology()`.
- `thermal::Query` enumerates `SurfaceTopology::pointImages` for a sphere, so a
  source reaches a target through every required signed image while the
  detailed and regional sums stay one per physical contribution.
  `ThermalSourceTracker` canonicalizes edited blocks through the topology.
- `RoomAir` flood fill steps canonical cells through `SurfaceTopology::stepTile`
  and stores canonical room cells. Room geometry is accumulated in a local
  image selected by `nearestTileImage` from the seed, so a room crossing a seam
  does not average opposite atlas edges. Sphere source seeding and the
  simulated-source distance use point images; `sample` and `debugAt`
  canonicalize the query cell. Torus keeps its previous scan window.
- `SkyHeightMap::watch` canonicalizes an edit through the topology before
  updating its canonical sky-column observation. Sky columns, height-map keys
  and occlusion indices remain canonical; far-light and glare image selection
  already comes from step 6.
- Added `tests/unit/game/world/sphere_scope_tests.cpp` with seven cases:
  weather scalar continuity across an outer edge, all four South corner
  aliases and the North Pole; turned chart wind; daylight from the local
  surface direction; dated weather-history cell identity; a thermal source
  reaching through a side-midpoint image; reservoir local flow conserving
  volume across a seam; and snow aliases sharing one canonical ledger.
- Updated `src/game/AGENTS.md` for the sphere weather, topology-aware
  reservoir/snow/ice/thermal/room/sky behaviour and the daylight field.

Validation on 2026-12-10:

- `game.world.sphere_weather_*`, `sphere_thermal_*`, `sphere_reservoir_*` and
  `sphere_snow_*` passed 7/7.
- `ctest -R 'sphere|wrap|preview'` passed 216/216.
- `ctest -R 'hydrology_|snow_|surface_ice_|weather_|thermal_|room_air_|sky_|far_light'`
  passed 261/261.
- `ctest -L gameplay` passed 950/950.
- `cmake --build build --target world_logic_tests app --parallel 8` succeeds.
  No device or GPU visual checks were performed in this headless environment.

Deliberately deferred and explicit limitations:

- **Sphere rivers and generated bodies (resolved in generator 59).** At this
  step sphere generation still emitted framed coarse river polylines but had no
  `GeneratedHydrology`, carved channels, lake/basin bodies or reach/spring
  budget. The runtime ledger therefore covered local cells, rain, meltwater,
  phase state and pooled local water, not the full Torus reservoir graph on a
  sphere. The framed rivers were preserved for the later carving pass; see
  "Sphere hydrology" below.
- **Partial-cell snow and ice faces at a seam.** Snow settlement canonicalizes
  the target cell but `sillBetween` still uses the caller's X/Z face pair; a
  fully solid cell is unaffected, while an asymmetric partial cell crossing a
  `Rotate180` seam can measure the wrong sill. Reservoir flow does rotate the
  target profile. Ice/snow runtime multi-image deposition and slab selection
  remain bounded to canonical columns rather than duplicated signed images.
- **Sky occlusion map and distant glow windows.** Canonical sky columns and far
  lights are topology-aware, but `SkyHeightMap`'s camera-centred occlusion
  raster (`sampleTerrain`/`eachImage`), `LodLightMap` and the glow origin still
  use the Torus nearest-copy window. Their double-buffered turn rebuild is the
  same remaining step-6 item.
- **Thermal registration and bucket windows.** Sphere thermal queries use
  point images, so correctness does not depend on the bucket walk, but item
  source positions are still stored in their runtime chart and
  `ThermalSourceRegistry::forEachNear` itself remains a Torus bucket window.
- The creation selector still hides sphere mode at this step. No device or
  visual check of sphere weather, snow, ice, rooms, thermal light or hydrology
  has been performed. Step 10 supersedes the selector limitation.

### Step 10 — enable creation and complete acceptance (2026-12-10)

Done:

- `CreateWorldState` now owns one shape dropdown above the seed and size
  controls. `Torus (wrapped)` is the default; `Sphere (octahedral)` selects the
  normalized square-domain atlas. A projection caption names the wrapped
  rectangular atlas or `normalized octahedral v1 (square atlas)`.
- Choosing a sphere immediately squares the paired size sliders: either slider
  continues to drive the single side length, the height label reads
  `(square)`, and `WorldGenSettings::applyShape()` and the existing square
  validation remain the single settings authority. Torus size behavior is
  unchanged. (Superseded: creation now has one size slider that sets width and
  height 1:1, so every new world is square for Torus and Sphere.)
- The DEV_BUILD-only `ANYM_SPHERE_WORLD` gate and the CHOOSE lockout were
  removed. A finished sphere map is selectable and enters the existing
  sphere-aware gameplay path; the mode is no longer hidden behind fixtures.
- Updated `src/game/AGENTS.md` so `SphereOctahedral` is described as
  implemented, the creation selector no longer claims to be hidden, and the
  remaining sphere river/carving limitation is stated next to the gameplay
  contract.
- Updated `tests/README.md` for the new shape-aware benchmark modes and
  sphere-save smoke runs.
- `tests/benchmarks/lod_render_smoke.cpp` now passes `world.topology()` to the
  far-light pass, requests sphere chunks with the canonical joint rule, and
  draws every required signed near-chunk image with `imageRelativeTransform`
  plus the shared image-frame and spherical-sun uniforms. A `torus_save`
  scenario writes a matching 512x512-region synthetic Torus save for a
  same-size device comparison. This is test tooling only; gameplay already had
  the equivalent sphere path.
- Updated the translation catalogs for the shape, projection and square-height
  labels and compiled the Russian/Japanese runtime catalogs.

Validation on 2026-12-10:

- Before removing the gate, the pre-change baseline passed:
  `ctest -R 'sphere|wrap|preview'` 216/216 and `ctest -L gameplay` 950/950.
- After the selector change: `ctest -R 'sphere|wrap|preview'` passed 216/216;
  `ctest -L gameplay` passed 950/950.
- `cmake --build build --target app world_logic_tests --parallel 8` succeeds.
  Release build, 16 hardware threads; the generator caps itself at 12 workers.

Measured CPU baselines (Release, no GPU or display):

- **World generation**, seed `20241128`, 128x128 regions (16384x16384 tiles),
  synthetic test assets, `preview_baseline`:
  Torus 2.82 s and 81,508 KiB peak resident; Sphere 0.0083 s and 8,100 KiB.
  This was measured before generator 59: the old sphere path had no
  `GeneratedHydrology` build or Torus landmark/hydrology pass, so it compared
  the two generation paths without equal feature work.
- **Chunk columns, generation and mesh**, `shape_benchmark`, 64 chunks over
  region 16,16 of the 32x32-region scene, one thread:
  Torus natural 51.7 ms columns, 1.6 ms chunk generation, 28.8 ms meshing
  (39,772 vertices, 17,266 triangles); Sphere 15.9 ms, 1.2 ms, 8.8 ms
  (15,592 vertices, 7,796 triangles). Mean mesh time was 0.450 ms/chunk for
  Torus and 0.137 ms/chunk for Sphere in this window.
- **Near sunlight scheduler**, `lighting_benchmark` with 8 workers and explicit
  air: Torus startup 4,913 chunks reached first direct light and complete
  indirect light in 1 frame / 5.52 ms and settled in 89 frames / 286.9 ms;
  Sphere startup 4,352 chunks reached 1 frame / 5.32 ms and settled in
  83 frames / 256.6 ms. These are scheduler updates, not rendered frame times.
- **Distant LOD CPU builds**, `lod_benchmark`, 96x96-region scene, 244 patches,
  1280x720, view 4096, Low material settings, one thread:
  Torus current generator 152.7 MiB, 14,141.6 KiB largest upload, 2,054,949
  vertices, 1,644,603 triangles, 11.88 s; Sphere 186.8 MiB, 17,847.2 KiB,
  2,927,281 vertices, 2,013,154 triangles, 8.60 s. Flat/legacy baselines were
  53.9 MiB for Torus and 57.6 MiB for Sphere. The two current-generator scenes
  exceed the benchmark's Low 64 MiB exit check; the unchanged HEAD Torus run
  produces the same 152.7 MiB, so that check is a pre-existing current-scene
  budget observation, not a selector regression. These are CPU mesh bytes, not
  GPU residency or per-frame upload at runtime.
- **Device draw count and frame time**, `lod_render_smoke`, 1280x720,
  offscreen Vulkan on an AMD Radeon RX 6600 (RADV NAVI23, Mesa 26.2.4), Low
  terrain preset, 600-frame saved-camera run:
  Sphere from a 512x512-region format-5 save drew 34 detail chunks and 398
  draws in total, with 61.0 MiB resident LOD, 663.8 KiB largest upload,
  CPU frame p50/p95 6.46/8.70 ms, GPU frame p50/p95 5.21/5.63 ms, and a
  30.0 ms worst CPU frame. A synthetic 512x512-region Torus save at the same
  preset drew 25 detail chunks and 868 draws in total, with 55.2 MiB
  resident (63.9 MiB peak), 14,503.9 KiB largest upload, CPU p50/p95
  7.05/10.64 ms, GPU p50/p95 2.55/2.93 ms, and a 27.6 ms worst CPU frame.
  The two saves have different generated content, so this compares the same
  atlas size and quality preset rather than identical terrain. The saved
  sphere capture contained near chunks and no world wall; seam-heavy travel,
  interactive creation-menu, pole-walk, building, autosave/exit and Tracy
  capture checks were not performed in this session.

Required manual/device checks (not performed here):

- Create Torus and Sphere worlds with the same seed and verify their previews
  and landing selection; Torus appearance must not regress.
- Walk north-to-south and back at ordinary and high speed, crossing every edge,
  side midpoint and corner; check camera, terrain, textures, light, LOD and
  weather continuity.
- Build and inhabit a multi-tile structure on each pole with walls, ceilings,
  furniture, lamps, trees/plants and water; mine and rebuild across boundaries.
- Travel at least three regions away and back, autosave, exit, continue, and
  verify edits, item support, actions, fluids, weather deposits, camera, and no
  `.tmp`/`.corrupt` leftovers.
- Repeat while cancelling generation, streaming, and during application exit.
- Capture seam-heavy travel with Tracy and compare draw count, LOD upload volume
  and frame time between Torus and Sphere at the same size and quality.

Known follow-ups outside this step's tests:

- The step 6 detail-join band and camera-centred sky/glow/weather/occlusion
  window rebuilds remain as documented in steps 6 and 9.
- The step 8 seam-aware distant structure-slab planner remains follow-up work.
- Sphere generation still has no carved river/lake bodies or basin budget.
- The current natural-terrain LOD scene exceeds the standalone benchmark's Low
  resident-mesh check for both shapes; measure the real runtime budget on a
  device before treating that check as a pass.

### Seam lighting fix (2026-12-11)

A sphere world could show a hard dark band beside an atlas seam, most visibly
where four seams meet at the South Pole, that disappeared when the area
streamed in as voxel chunks. Two frame errors caused it:

- `SurfaceSunUniforms` turned `u_surface_sun` by 180 degrees for a `Rotate180`
  image while the shaders keep geometric normals canonical. Slopes therefore
  shaded differently on the two sides of a seam. The uniform is now always the
  canonical `sunInAtlasFrame` direction; the `rotate180` argument is gone.
- Distant terrain sampled the sphere sun once per LOD patch. A root patch
  spans up to 2048 tiles, so neighbouring patches at a pole seam could fall on
  opposite sides of the daylight threshold. `u_lod_sun_frame` now carries the
  canonical patch origin and atlas size, `shaders/sphere_sun.sh` mirrors the
  octahedral projection and tangent frame, and `terrain_lod.vert` evaluates
  the direction per vertex. `surfaceLight` takes that direction explicitly.
  Detail joins, which use the block program with no light volume, bind the
  per-draw `u_surface_sun` at their window centre instead of falling back to
  the global chart sun.
- `SkyHeightMap::sampleTerrain` sampled its camera-centred occlusion raster
  through independent X/Z wrapping. Beside the South-Pole seam that reads the
  opposite atlas corner's terrain, which can put a false mountain above open
  ground and darken a large LOD area (`surfaceStructureSky` multiplies sky
  exposure only there; near chunks use voxel light). The raster now passes
  signed texel coordinates to `SurfaceSampler`, whose `canonicalColumn`
  applies the joint parity rule, and reuses an overlap only when the signed
  delta is inside the previous window.

Validation: `python3 generate_assets.py` compiles `terrain_lod`, `block`,
`foliage` and `world_item`; `cmake --build build --target app --parallel 8`
succeeds; the full `ctest` suite passes 992/992. The dark-band disappearance on
a device was not re-captured in this headless environment.

### Transient seam darkening and LOD gap fix (2026-12-11)

Follow-up after a device check:

- **Transient dark patch after a seam rebase.** `LightRenderer` positioned the
  camera-centred `SkyOcclusionMap` with `WorldWrap::relativeWindow`, which
  shifts the map origin by whole atlas periods. On a torus that is the same
  terrain; on a sphere the shifted copy is the `Rotate180` image of each
  column. A map built just before a rebase therefore sampled mirrored terrain
  and darkened distant LOD for the few seconds until the replacement map
  arrived. A sphere now binds the map's absolute signed origin; outside its
  window the shader returns open sky instead of a wrong column.
  `foliage_light::coarseSky` uses `SurfaceTopology::nearestPointImage` for the
  same reason.
- **Dotted LOD cracks.** The `patchEdge` skirt discard compared the canonical
  vertex normal with the eye-relative drawn position. A `Rotate180` image
  culled the wrong side of the overlapping skirt pair, exposing a dotted line
  of the skirt or the background. The test now uses
  `surfaceTurnNormal(v_normal)`, the normal in the drawn frame.
- **2:1 balance in the signed chart.** The neighbour ownership grid used
  `p.x / Cells`, truncating negative coordinates toward zero. Negative and
  small positive cells collapsed together, so a seam-adjacent patch could
  keep a >2:1 neighbour and leave a T-junction gap. Grid cells now use floor
  division on both signed axes.

Validation: shaders regenerate, `app` builds, and the full `ctest` suite
passes. The sphere selection test now also checks 2:1 spacing between adjacent
signed patch images. Device confirmation of the transient darkness and the
gaps is still pending.

### Seamless sphere clouds (2026-12-11)

Cloud shape was still a two-dimensional atlas lattice: `terrain_sky.frag`
evaluated `cloudNoise3` from `u_sky_cloud_offset` (drift-adjusted canonical
region plus local offset) and wrapped its cells independently on X and Z.
Crossing a seam rebased the camera, changed the region anchor, and selected
the `Rotate180` copy of the noise field, so the cloud deck visibly jumped.

`SkyState::cloudSphere` now carries the eye's signed chart XZ and the atlas
size; `WeatherRenderer` fills it for a sphere and `SkyRenderer` binds
`u_sky_cloud_sphere`. `mappedCloudNoise` canonicalizes each sampled atlas point
with the joint parity rule, converts it through
`sphereDirectionFromAtlas`, and evaluates the same octaves on that unit
direction (scaled by `128*sqrt(4*pi)` so one lattice cell keeps the old
128-tile size). All signed images of one physical cloud column therefore
produce the same shape. The torus path is unchanged.

Validation: `terrain_sky` compiles, the app builds, and the full `ctest` suite
passes 992/992. Device confirmation is still pending.

### Seamless sphere sky sun (2026-12-11)

The sky pass still read the one global `u_sky_sun` direction. A sphere seam
rebase turns the camera yaw by 180 degrees, so the sun and moon jumped to the
opposite side of the sky (and could disappear behind the camera) while the
terrain kept using its local spherical sun.

`SkySunPresentation` (`world/sky/sky_sun_presentation.hpp`) now owns the
sky-pass sun in the camera's chart tangent frame. Each frame it eases toward
`SurfaceTopology::sunInAtlasFrame` at the camera's canonical position, using a
1.5 s exponential ease along the great-circle arc. When
`GameplayState::rebaseCameraToCanonical` actually
turns the yaw, it calls `turn180()` first (negating the chart X/Z components),
so the sprite keeps its screen position at the crossing; the easing then moves
it toward the new local direction. The radial component is unchanged by the
turn, so local day/night stays correct. `SkyState::localSun` carries the value,
`SkyRenderer` binds `u_sky_local_sun`, and `terrain_sky.frag` uses it for the
sun/moon sprites, the twilight/night blend and cloud lighting, falling back to
the global direction on a torus.

`tests/unit/game/world/sphere_render_tests.cpp` covers the turn invariant
(the same yaw plus 180 degrees sees the turned sun at the same angle) and the
eased convergence. The atlas/terrain lighting still uses the canonical
per-draw sun; only the sky backdrop is eased.

### Sphere time zones (2026-12-11)

A sphere is a planet, not a wrapped atlas: position now determines local solar
time and local daylight. `world/climate/solar.hpp` is the shared sun path. The
planet spins around +Y; the reference meridian points along +Z and the hour
angle is zero at global noon. The axial tilt is 20 degrees and the declination
is derived from the 360-day calendar (`world_calendar::yearFraction`): day 0
is northern midwinter, day 180 is northern midsummer. The sun direction is
`(cos(dec)*sin(hour), sin(dec), cos(dec)*cos(hour))`. Local daylight is
`dot(sun, surfaceNormal)`, so time zones, seasons, polar day and polar night
all follow from one dot product. A torus keeps the original tilted global
great-circle path until its own preview-derived model exists; this prevents a
global-elevation regression for torus shaders.

`world/climate/local_time.hpp` derives the local offset without saving any
extra state. On a sphere, longitude is `atan2(direction.x, direction.z)` and
the offset is `-longitude/(2*pi)` days, wrapped to `[-12, 12)` hours. Local
time is global time plus that offset. It is a continuous function of position,
not a per-region constant, so walking never steps at a region border; a
`regionOffsetHours` helper samples a region centre for labels only. Longitude
is meaningless at a pole, so the offset fades to zero above roughly 78 degrees
of latitude and the polar cap uses global time. The
`WorldClock` and `world.json` `worldDays` remain the only saved time
authority. The time panel shows local date/time first and global time second.

The daily climate curve now uses local days, so the warmest part of the day is
local afternoon everywhere. Event cadence (plant stages, weather history,
snow settlement) stays on the global 24-hour clock; only continuous local
conditions (sun angle, local temperature, snowmelt) vary with position. No
separate local-night event path is needed.

Rendering follows the same rule. `LightRenderer::setSky` binds
`u_sky_local_sun`, and `sky_colors.sh` prefers it for the sky pass and for
programs without their own local sun. `terrain_lod.vert` keeps using the
global sun through `skyGlobalSunDirection()` for its per-vertex tangent
transform, and `world_surface.sh` uses `surfaceDaylight(sun)` instead of one
global day scalar. That makes a pole in polar day lit while the opposite pole
is dark. `SkySunPresentation` still turns the sky sun with a seam rebase and
eases it toward the local direction, but its target is now the full local
elevation.

Instanced foliage and placed items do not follow the camera presentation
value. Their normals already carry the image turn, so both stages evaluate the
canonical-frame sun at the draw's signed chart position and turn it by the
same image parity (`sphereSunForSignedPoint`, atlas side in `u_sphere_sun`).
Foliage packs the result into two unused varying slots. This keeps crowns,
plants and items shaded like the canonical chunk beneath them on both sides of
a seam. `surfaceFog` takes that same sun instead of the camera value, so
distant hills do not retint while `SkySunPresentation` settles after a
crossing.

Two further rebase artifacts were removed. The foliage gust lattice now uses
the canonical atlas point, because a signed gust position reflects at the
seam and made every crown jump to a different sway phase. LOD detail coverage
stays in the signed drawn frame: `uploadCoverage` writes each required signed
image at `image.unwrapped - detailX`, so `terrain_lod` subtracts its
eye-relative `u_detail_origin` from `v_position` (the shadow caster uses the
light-relative form of the same window). Sampling a canonicalized point there
mixed frames because `u_world_eye` is only the eye phase modulo 128 tiles;
the discard mask then slid with the camera and left simplified LOD over
detailed ground, which z-fights on flat terrain and water. Finally, a crown
that has already been
drawn keeps its Near/Far detail while its wood chunk remeshes; a cut or a
seam-driven stream-in no longer swaps it to the distant whole-tree crown for
a few frames.

The torus now uses the same model's major-angle component: X runs once around
the major circle with X=0/W as the reference meridian, the whole tube (inner
rim, outer rim and everything between) shares one time zone, and the offset is
independent of the tube angle/Z. Its local sun is the tilted reference path
shifted by `-X/W` turns, wired through `world_solar::torusLocalDirection`,
`world_time::offsetHours`, climate, weather daylight, the camera sky and the
per-draw/per-vertex shader suns. `skyAtTime` torus values remain the X=0
reference sky; local callers sample the position's local days.

Tests in `tests/unit/game/world/sphere_scope_tests.cpp` cover longitude
offsets, seam continuity, calendar declination with polar day/night, local
afternoon climate and the torus stub. `flora_tests` keeps a torus regression
check and exercises the sphere model.

Validation: shaders regenerate, `app` builds and the full `ctest` suite passes
1000/1000. Device confirmation of local day/night, the polar caps and the
local/global time panel is still pending.

### Creation preview seams and infinite regional scroll (2026-12-12)

The creation preview reused `World::wrap()` for the sphere atlas, and that
helper reports a wrapping square for a sphere. The regional and site views
therefore treated the atlas as periodic: panning or opening a site across the
outer square edge sampled the opposite atlas side and drew a hard seam even
though gameplay was smooth there. The 3D globe also uploaded a periodic,
wrap-sampled texture and built periodic mip edges for a chart that is not
periodic.

A sphere atlas square is not a torus, but it can still be panned forever by
unfolding it into the signed chart. An odd atlas block is reflected in both
axes and rotated 180 degrees, exactly the joint-parity rule gameplay uses.
The regional view now follows that rule and the site view remains a bounded
canonical window.

- `previewMapWrap` keeps a sphere's site window inside the square; the regional
  centre is unbounded. `PreviewNavigation` stores the sphere topology, maps an
  unwrapped hover or drill-down position back to a canonical region, and
  canonicalizes a drill-down centre before opening the site.
- `preview_regional` carries a `sphere` source flag. `placeTile` unfolds signed
  tile cells into the canonical tile plus a 180-degree turn, keeps the display
  cell unwrapped, and records the canonical build window separately.
  `preview_build` samples that canonical window; the widget draws a turned tile
  with flipped texture coordinates.
- `WorldPreview` draws the full-atlas underlay for sphere as reflected blocks
  and skips the coarse region backdrop, whose lattice would expose the fold.
- The preview surface sampler and regional palette blend the symmetric chart
  pair at the four outer atlas edges over one region, so coarse per-region
  attributes do not leave a content seam where the unfolded copies meet.
  Regional height and snow filters read past the edge into the rotated
  neighbour. Directional shading fades at the fold where the chart turns.
- The atlas compares peaks with their neighbours across the fold. On the
  globe, volcanoes and peaks reserve space on both sides of the join.
  Higher volcanoes take priority, followed by peaks ranked by elevation and
  local relief. These spacing rules affect the illustration only.
- The globe texture (`planetRgba`/`planetReliefRgba`) builds clamped mips and
  symmetrizes all four square edges (and the four South-Pole corners) at every
  mip level. The octahedral mesh sews each square edge onto itself with the
  opposite chart coordinate, so the two halves must carry the same texels. The
  sphere globe is uploaded with clamp sampler flags instead of repeat.

The fold blend flattens the true field a little within one region of an outer
edge; that is bounded and only affects the preview. Device confirmation of the
globe and a long cross-edge regional scroll remains a manual check on a GPU
build.

### Sphere hydrology: lakes, rivers, depressions and preview (2026-12-12)

Generator 59 (`WorldMeta::SphereHydrologyVersion`) completes hydrology for
octahedral sphere worlds. The existing oriented `RIVR` polylines are still the
coarse drainage graph; `GeneratedHydrology` now builds on top of them instead
of being skipped.

- Since generator 61, the largest face-connected group of submerged region
  centers identifies the open ocean. The shoreline survey follows flooded
  tiles from those regions across the octahedral seams. Enclosed lowlands can stay dry, and a river channel
  through one keeps the surrounding region's depression label.
- The regional priority flood and basin refinement run on canonical region
  rings and canonical tile steps. Upland lake bodies have refined footprints,
  storage curves, outlets and map coverage. Enclosed below-sea basins can
  collect rain-fed lakes where the climate supplies enough moisture.
- Moisture falls off with distance at a scale proportional to the atlas
  width. The ocean supplies moisture to basin floors. Nearby low ground
  also moderates slopes, where warm, dry plains and hills can carry dunes.
- River route construction stays in one signed unwrapped chart, where the
  oriented polyline is contiguous. Beds, reach profiles, lake outlets,
  confluences and springs are derived there. `finalizeSpansForSphere` then
  samples each span and publishes canonical span pieces, springs, outlets,
  lake inlets, reach ceilings and river indexes. A reach crossing an octant
  seam therefore exists on both sides of the atlas instead of jumping to the
  opposite edge.
- `TerrainSampler` applies `GeneratedHydrology::carve` to the sphere field and
  routes sphere water through the generated reach/lake/sea query. Chunk
  columns, collision, distant LOD and previews therefore share one carved
  surface and one water table.
- `generateSphere` builds hydrology after features, then labels `LAKE`/`OASIS`
  and depression regions and fills `previewWater` from the ocean and refined
  lake coverage. The finished sphere atlas builds its river symbols from the
  canonical spans, so rivers are drawn where chunks carve them.
- `readWorldMap` builds sphere hydrology for generator 59 and later, honouring
  the `river_profiles.dat` cache. Older sphere saves keep their uncarved
  rivers. Generators 59 and 60 keep their original sea rule on reload.
  `RIVR` v2 frames remain the map format, and the profile cache stores the
  canonical spans.

Validation: `ctest` passes 1014/1014 (including `sphere_hydrology_carves_*`,
`sphere_chunk_terrain_carves_generated_rivers`, sphere map/profile round trips
and the full preview/hydrology/wrap suites). `cmake --build build --target app
--parallel 8` succeeds. Device confirmation of sphere river meshes and the
globe preview remains a manual GPU check.

### Sphere ground cover and polar surfaces

Generator 63 lets eligible ground covers establish topsoil in cold and dry
sphere regions with no regional vegetation. The normal soil and ground-cover
rules still decide which species can grow and how much cover a column gets.
Desert dunes retain their bare-sand rule.

Generated water below a −15 °C annual mean can carry a permanent ice sheet
even between flagged regions. Chunks and distant terrain use the same
spherical climate and signed atlas neighbours for ice. The finished sphere
atlas uses starting-day snow supply with slope estimated from the four
neighbouring regional elevations. It uses the published wet mask, coastal
shelves and seasonal ice targets. This avoids building terrain and surveying
water at one detailed column per cold region. A shore, ramp or steep slope
can therefore have different cover when zoomed in. Regional and site
previews use finer terrain samples and the same snow retention rules as
gameplay, so below-freezing air alone does not paint a slope white.

### Timing the handoff to the globe

The last atlas from the current generation remains visible until the globe
can draw. To measure the CPU work from generation through the finished globe
textures, build the Release target `preview_pan_baseline` and run both shapes
with matching seeds and dimensions.

```sh
cmake --build build --parallel 6 --target preview_pan_baseline
ANYM_MEASURE=1 build/tests/preview_pan_baseline 90 128 128 atlas sphere
ANYM_MEASURE=1 build/tests/preview_pan_baseline 90 128 128 atlas torus
```

The replay loads game content and uses a 1536-pixel long edge. It excludes
intermediate UI frames, river clips, GPU upload and input dispatch. In the
game, compare the trace marks `generate pressed` and `atlas interaction enabled`.
The overview cover cache uses one entry per region. Shoreline refinement
samples at most nine columns per output pixel for worlds up to 512 regions
wide. River certification depends on channel lengths, widths and how many
times rejected routes force a new pass. It fits independent reaches together,
publishes grades between groups and accepts tributaries in receiver order.
After rejecting a channel or replacing a mouth with a delta, it rechecks
the changed regions and every reach linked through overlapping bank and
terrain samples. These regions follow the sphere seams. Distant reaches keep
their grades and connectivity, but every tributary still needs an accepted
receiver. With `ANYM_MEASURE=1`, compare `hydrology river checks` with
`hydrology reused river checks` to see how much work a seed avoids.

Seed 90 on a Ryzen 7 3700X, Release, one run per size, with up to 12
generation workers and six shoreline workers. All times are seconds.
River checks and lake surveys are part of generation.

| Sphere size | River checks | Lake surveys | Generation | Final atlas | Total |
| --- | ---: | ---: | ---: | ---: | ---: |
| 128 × 128 | 2.86 | 2.03 | 5.97 | 4.77 | 10.74 |
| 256 × 256 | 24.52 | 5.06 | 31.27 | 5.06 | 36.33 |
| 512 × 512 | 41.79 | 12.21 | 55.97 | 5.17 | 61.14 |

Before the change, the 128 × 128 sphere took 33.91 seconds, including
15.75 seconds for the final atlas. The equivalent torus took 32.34 seconds
before and 12.85 seconds after. The larger torus comparison runs were still
generating when stopped after 42 seconds at 256 × 256 and 70 seconds at
512 × 512. These are lower bounds. The serial and parallel shoreline passes
produced the same final 128 × 128 sphere atlas hash, `09d74319a32dd4e9`.

For a side length of N regions and a texture with P pixels, the cover and
base raster passes take O(N² + P) work. The sphere drainage priority queue
adds O(N² log N) worst-case work. Those bounds exclude lake surveys, river
geometry and symbols. Here the number of published river spans grew from
29,408 through 61,826 to 100,291. The number of rejected dry routes grew
from zero through two to ten. Timing a single seed cannot establish a
growth law for the full pipeline.

### Terrain and sky across a fold

A column on the far side of an atlas edge belongs to the reflected region
along that same edge. Grass tint interpolates the four signed region centres
through the topology, both for chunk corners and distant cover texels.
Soil selection, depth, exposure, quality and vegetation boundaries sample
the sphere direction at the centre of each tile. A rock contact crossing a
fold can borrow the reflected stack even on dry land. This changes generated
sphere surfaces without adding a save version.

The painted grass tint repeats every 128 tiles. Opposite corners of its noise
lattice share a hash on spheres so a half-turn keeps the pattern continuous.
The block and distant terrain shaders keep material and volume lookups in
mesh coordinates. They turn the sun, normals and directional light together
for shading in the drawn frame.

LOD selection measures distance to the signed patch but reads measured mesh
error and split history using its canonical patch. The cloud displacement
accumulated from wind turns with the camera and sky sun. To check the result,
let clouds drift before crossing a fold, keep the same heading and watch a
cloud edge against a distant peak. The saved-map capture in
[the test guide](../../tests/README.md) provides an overhead sun for
inspecting rock and grass transitions independently of local time.
