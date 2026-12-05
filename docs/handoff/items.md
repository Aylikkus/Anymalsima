# Handoff: items, placeables, Luau content, and skeletal animation

**Status (6 December 2026): steps 1–4 (dependencies, build baseline, the ozz
runtime kernel, the sandboxed Luau asset-script loader, and the native
item/capability/action registry) landed; steps 5–17 are planned.** Build the
item foundation before NPCs, but make the first NPC plan executable without
redesigning items.
V1 succeeds when a player can carry and see a tool or prop, place snapped and
free-posed objects across chunk/region/world seams, collide with and interact
with them, save and reload them, and run native mine, chop, and cook actions
through the same definitions an NPC will query. Static and skinned glTF assets
use one model pipeline; ozz-animation supplies skeletons, clips, blending, and
locomotion motion. [NPC plan](npc-v1.md) ·
[Physics](physics.md) · [Structures](structures.md) ·
[Game vision](../../IDEA.md)

## 1. Agreed decisions and scope

- There are two **placement modes**, not two unrelated item databases:
  - `snapped`: a tile anchor and quarter-turn yaw for workstations, furniture,
    and other large objects.
  - `free`: a double-precision position and arbitrary quaternion for books,
    lamps, and other small objects that need visual placement freedom.
- Every placeable also has an inventory representation. Use one
  `ItemDefinition` with an optional `PlaceableDefinition`, rather than separate
  inventory-item and placed-item keys that can drift apart.
- A definition's local model/collision bounds must fit within **16×16×16 tiles**.
  This is a local-space cap, not a requirement to occupy a whole chunk and not
  a promise that an arbitrarily rotated world AABB spans only 2×2×2 chunks.
- Losing support has per-definition `drop` or `break` behavior. There is no
  `remain` result. A genuinely floating/magical object declares no support
  requirement from the outset.
- A full authored solid cell blocks sunlight and water. A chair, book, lamp, or
  other partial cell does not, even though its collision can stop a character.
  Do not approximate a model's whole AABB as opaque or watertight.
- A composition is made of individually persistent, collidable, removable, and
  destructible parts. Each part obeys the 16-tile cap. Group completion controls
  group-level capabilities; removing a part does not silently delete the rest.
- Current Luau content consists only of built-in item scripts under `assets/`.
  Separate-folder mods, mod manifests, dependencies, and mod management are
  future work. Keep the native API boundary compatible with that future without
  implementing a mod host now.
- V1 Luau is deliberately restricted: declarative definitions, capabilities,
  recipes, limited events, and declarative local UI. The API must grow through
  versioned native services, not by exposing pointers or unrestricted Luau.
- The first NPC-ready acceptance actions are pickaxe → rock, axe → wood, and a
  campfire/oven → a declared food recipe. NPCs need not exist to test the action
  registry, reservations, executors, persistence, and capability queries.
- Add **ozz-animation 0.17.0** now. It is engine infrastructure shared by future
  players/NPCs and skinned assets, not an item-specific dependency. Physics
  remains authoritative for movement and collision.

### V1 exclusions

Do not add arbitrary per-frame Luau, native library loading, Luau worker jobs,
unrestricted custom shaders, general soft-body/destructible mesh physics,
automatic structural collapse, separate mod folders, or script hot reload into
a running save. OBJ is static-only; skeletal animation comes from glTF. Do not
voxelize arbitrary item meshes into `structure_voxels` just to obtain LOD.
Full skeletal character gameplay belongs to the NPC/protagonist work, but the
import, playback, blending, attachment, and locomotion foundation is tested here.

## 2. Architecture and ownership

Suggested module boundaries; adjust filenames to neighboring code without
merging the ownership rules:

| Area | Suggested location | Owns |
| --- | --- | --- |
| Neutral model data | `src/engine/render/` | CPU vertices, submeshes, bounds, material references, LODs, skin binding |
| Skeletal runtime | `src/engine/animation/` | ozz asset wrapper, pose sampler, blend layers, motion delta, attachment transforms; existing UI tweens remain independent |
| Model assets | `src/render/` | Validated glTF/OBJ import, shared CPU/GPU assets, texture/model lifetime, deferred GPU deletion |
| Definitions | `src/game/items/` | Item, placement, support, collision, recipe, capability, and animation-set definitions |
| Luau | `src/game/scripting/` | Built-in asset-script discovery, one sandboxed Luau state, per-script environments, API adapter, resource budgets, plain-data state conversion |
| Inventory and identity | `src/game/items/` | Stable unique IDs, stacks, inventories, owner/holder/reservation references |
| Placed records | `src/game/world/placeables/` | Persistent poses, spatial index, support graph, residency, occupancy revisions, composite links |
| Item actions | `src/game/actions/` | Shared action descriptions, validation, claims, progress, interruption, commit results |
| Item presentation | `src/game/world/placeables/` | Placement preview, item renderer, light probes, emissive registration, loose-item visuals |
| Persistence | `src/game/world/save/` | Versioned codecs and save-catalog access; no Luau objects or EnTT/Jolt/bgfx handles |

`PlacedItemStore` is the authoritative native store, not an EnTT registry with
one permanent entity per object. Active physics/render/action objects refer to
64-bit stable IDs and revisions. EnTT may later hold temporary actor components,
as decided in `ecs-selection.md`.

All definition loading and Luau calls occur on the main/simulation owner thread.
Workers receive immutable native definitions and asset bytes. GPU creation and
submission stay in the existing renderer flow. Saves contain stable content
keys, never numeric Luau registry references or definition load-order IDs.

## 3. Core contracts

### 3.1 Definitions and instances

`ItemDefinition` needs at least:

- Namespaced `id`, localization key, PNG icon key, `tags`, stack limit, and
  optional model/hand-attachment transform.
- Optional unique-state fields such as durability, quality, or charges. Stack
  only interchangeable definitions with equivalent persistent properties.
- Optional `PlaceableDefinition`: placement mode, local bounds, collision,
  support requirements/providers, full solid cells, interaction points,
  unsupported behavior, light/thermal emission, and placement rules.
- Structured `capabilities` and native action/recipe references.
- Optional bounded Luau event names and declarative UI definition.

Use stable `ItemId` and `PlacedItemId` 64-bit values for unique objects. A
`PlacedItemRecord` stores its item/definition key, canonical anchor, pose mode,
orientation, owner, optional support attachment, optional composite link,
revision, and validated native/script state. Owner, holder, and reservation are
separate references, matching `npc-v1.md`; there is no universal shared colony
inventory.

The current `components/inventory.hpp` and `ownership.hpp` are sketches using
transient EnTT handles. Audit/replace them at the first real consumer rather
than saving those handles. An inventory has its own stable ID so an eventual
person, container, or settlement can refer to it without inheriting a temporary
ECS identity.

### 3.2 Pose and bounds

Use metres/tiles, Y up, canonical stored X/Z, and double-precision world pose.
Store a snapped pose as an integer anchor plus yaw index 0–3. Store a free pose
as double position plus normalized quaternion and its placement mode. Reject
non-finite values and invalid scales during loading and placement.

Keep separate local bounds for rendering, collision, support, and full-cell
occupancy. Compute the transformed world AABB for indexing; never assume the
number of covered chunks from the 16-tile local cap. Resolve the nearest wrapped
image for drawing, physics, and queries with `WorldWrap`, including both X and Z
and legacy bounded-Z saves.

### 3.3 Collision, occupancy, and support are different data

- **Collision:** authored boxes/convex parts or full-cell-generated boxes. It is
  used by characters, placement overlap, item raycasts, and loose drops. Render
  triangles are not the default collider.
- **Full solid cells:** sparse local grid cells explicitly certified by the
  author to fill a complete tile. These feed light/sky/fluid obstruction. A
  dense 16³ allocation per small item is forbidden; use sparse runs/lists and
  share immutable definition data.
- **Support:** requirements and explicit support surfaces/sockets. It is not
  inferred from whatever triangle a downward ray happens to hit.

A free-posed definition may declare full cells only when its final transform is
grid-aligned within a documented epsilon. Otherwise those cells cannot be
certified as filling a world tile and contribute no full-cell obstruction.
Snapped full-cell blockers are the normal case.

### 3.4 Capabilities and actions

Compile Luau declarations into immutable native `Capability`, `Recipe`, and
`ActionDefinition` records after validation. NPC planning never invokes a Luau
callback or inspects a model.

A capability can describe:

- Tool action, accepted target tags, tool tier, work rate, and required skill.
- Station action, recipe set, input/output inventory roles, and food/output tags.
- Storage, seat/rest, support surface, light/heat source, or interaction slot.

An action description includes prerequisites, actor/tool/site/inventory roles,
permission policy, expected duration/work, stamina cost, relevant skill,
expected target revision, claims, interruption rules, and expected effects.
Execution validates current conditions again at commit. Give every committed
segment an ID so moving between local and distant executors cannot duplicate a
yield.

Add target tags to block definitions and expose tree wood through the same
`ActionTarget` query. Hardness and existing tree-cutting rules remain native.
Recipes name stable item keys, counts, optional food/type tags, required station
capabilities, work, and outputs. A food item's tags/nutrition fields are item
definition data, not a future NPC-only side table.

Provide these query/executor seams before NPCs:

- `findCapabilities(actor inventories, reachable placed items)`.
- `describeAction(action, actor, target, tool/site)` returning the same expected
  effects used for AI scoring.
- `reserve`, `start`, `advance`, `interrupt`, `commit`, and `release`.
- A compact persistent station/work summary that does not require a resident
  model, collider, Luau state, or chunk mesh.

### 3.5 Support rules

Support requirements include `none`, `floor`, `wall_mount`, `ceiling`, or an
explicit item-surface kind. Providers describe floor/table-top areas, wall
mounts, brackets, and attachment sockets. A bracket may attach to a suitable
solid block and provide `wall_mount`; a bare wall does not satisfy that mount
unless the item declares its own direct wall-anchor rule.

Snapped placement validates transformed occupancy and required support cells.
Free placement starts from a unified world raycast, aligns to the chosen
surface/socket within its tolerances, and records the supporter ID plus local
attachment transform where applicable. A table-top raycast is accepted only if
the hit item advertises a compatible surface at that location.

A supporter cannot move while dependents remain attached: picking it up first
runs loss-of-support resolution. Placement rejects support cycles. Placement,
removal, and terrain edits mark dependent records dirty and revalidate them in
stable ID order, including unloaded records.

- `drop`: retire the placed record once and create one loose unique item/drop.
  Nearby drops use Jolt and the item collider; distant drops use a durable,
  deterministic support result and become active when approached.
- `break`: retire the record and produce only its declared remains, possibly
  nothing.
- Save in-flight drops and operation IDs. Cascade resolution must not duplicate
  items after reload or when several supporters are removed in one operation.

## 4. Luau asset-content contract

### 4.1 Content layout and lifecycle

V1 discovers only `assets/data/items/*.lua`, recursively if subdirectories are
useful for organization. There is no `mods/` directory, mod manifest, mod
dependency resolver, enabled-mod list, or external content permission UI.
Namespaced keys such as `core:iron_pickaxe` provide stable save identities and
leave room for future separately distributed mods without requiring that host
now.

Generate a deterministic, sorted `item_scripts` list in
`assets/definitions.json`. Keep it separate from the existing JSON `data`
entries, whose loaders call `FileIO::readJson`. The scripting loader reads these
bounded text files itself; Luau never resolves arbitrary paths. Model and image
references remain native asset keys constrained beneath `assets/`.

Load scripts in manifest order. Duplicate IDs are errors and silent overrides
are forbidden. Save stable item keys and the item API version, not script
load-order IDs. If a definition is removed or fails to load, its existing saved
record becomes an inert placeholder and remains preserved. Never rewrite an
unknown item as air or delete its inventory stack. Hot reload is a later
development tool, not a runtime mutation mechanism in V1.

Each script returns a definition table. Illustrative shape only—the validator,
not this example, is authoritative:

```lua
local item = {
    api_version = 1,
    id = "core:iron_pickaxe",
    name = "item.iron_pickaxe.name",
    icon = "items.iron_pickaxe",
    stack_size = 1,
    model = { path = "models/items/iron_pickaxe.glb" },
    capabilities = {
        {
            action = "core:mine",
            target_tags = { "rock", "ore" },
            tier = 2,
            work_rate = 1.0,
            skill = "mining"
        }
    }
}

function item.on_interact(context)
    return {
        title = "item.iron_pickaxe.name",
        buttons = {
            { id = "inspect", label = "ui.inspect" }
        }
    }
end

return item
```

A placeable table additionally declares `placement`, `collision`, `support`,
`full_cells`, `interaction_points`, and station capabilities. Use arrays and
explicit fields rather than functions that inspect terrain during registration.

### 4.2 Sandbox and budgets

Use one Luau state for the built-in item registry, a global allocator limit,
and a dedicated Luau environment table for each script. Scripts cannot access
one another's globals or retain references into another script environment. A future mod host
can move third-party content into separate states without changing item
schemas; that host is outside the current implementation.

- Use Luau 0.749's upstream CMake project. Disable its CLI, tests, web build
  and unused targets; link only `Luau.VM` and `Luau.Compiler` for V1. The
  pinned `Luau.CodeGen` target remains available for a later native-codegen
  path without changing the content schema.
- Open only the base library plus `table`, `string`, `math`, `bit32`, and
  `utf8`, then call `luaL_sandbox` to freeze the library tables and string
  metatable. Never open or expose `os`, `debug`, `buffer`, `vector`,
  `coroutine`, `package`, FFI, unrestricted `require`, bytecode loading,
  environment escape, or native module loading. Create a fresh environment
  table for each script and copy only the approved library subset into it.
- Compile bounded source with `luau_compile` and load the resulting bytecode
  with `luau_load` into that environment. Scripts never supply precompiled
  bytecode. Type annotations are accepted and erased at compile time; use
  `bit32.band`/`bit32.bor` for bit operations and `//` for floor division.
- Apply safepoint, wall-clock, memory, output, and state-size/depth limits to
  execution and conversion. Bound native string/table inputs too; a VM
  interrupt cannot preempt every long C-library operation. A script error or
  budget violation disables that script with a useful asset/item location, not
  a process crash.
- Expose opaque IDs and request objects. Never expose `UIManager`, EnTT, Jolt,
  bgfx, filesystem paths, chunk pointers, or arbitrary memory.
- Convert persisted script state to a bounded nil/boolean/number/string/table data
  model with deterministic key ordering. Functions, userdata, coroutines, and
  executable bytecode are not save data.
- Document the Luau language surface: type annotations are available, `//`
  performs floor division, and bit operations use `bit32` (`bit32.band`,
  `bit32.bor`). Luau does not provide Lua 5.4 features or native FFI access.

This reduces attack surface and resource abuse; it is not a claim that native
VM vulnerabilities or every denial-of-service possibility are eliminated.

### 4.3 Events and local UI

V1 events are `on_placed`, `on_removed`, `on_interact`, and a named UI event.
They run only after native range/target/permission/revision validation and may
return a bounded request: update declared state, offer an action, or replace the
session's declarative UI. They cannot directly mutate the world.

A native interaction session tracks actor, item, revision, claims, and UI state.
It closes on removal, unload of required local execution state, excessive
range, actor death, or conflicting reservation. Native C++ builds labels,
buttons, progress meters, and item slots through the existing widget tree.
Every button event is validated again. NPCs call the same actions without a UI.

## 5. Persistence and spatial residency

Start with a world-scope, atomically written `items.dat` using
`SectionContainer`: one authoritative record per unique item/placed object, next
ID state, inventories, support/composite references, and loose drops. Keep item
actions in a versioned `actions.dat` when the shared action service lands, so
progress and claims have one owner. Derive in-memory spatial indexes on load;
do not duplicate a placed record into every crossed region file.

This keeps seam behavior and V1 save coherence simple. Hide IO behind store
interfaces and benchmark memory/write cost. If real saves outgrow a monolithic
file, introduce region pages/checkpoints without changing stable IDs or the
store API; do not prematurely create two independently authoritative copies.

Codecs must round-trip both pose modes, negative Y for future layers, canonical
seam coordinates, unknown content keys, unknown sections, and missing legacy
files as empty. Reject malformed lengths, non-finite poses, duplicate IDs,
invalid references, and unsupported versions with `SerializationError`. Bump a
section version for every layout change and retain old decoders.

The runtime store provides:

- ID lookup and immutable definition lookup.
- Exact world-AABB overlap queries for chunks/regions and interaction ranges.
- Full-cell occupancy snapshots with revisions for light/fluid workers.
- Compact station/action summaries for future distant NPC work.
- Resident presentation/collision sets, built from coverage rather than the
  anchor's chunk alone.

No record is rendered or collided once per overlapped chunk. One placed ID has
one presentation instance; its nearest world image is selected per consumer.

## 6. Models, mesh LOD, lighting, and animation

### 6.1 Import and LOD

Pin `tinygltf` for glTF 2.0 and `tinyobjloader` for OBJ. Support static opaque
and alpha-cutout meshes, external/embedded images through the native asset
root, glTF skins/clips, and a documented small material subset. Reject network
references, escaping paths, invalid accessors, NaNs, unsupported skin counts,
and excessive vertex/index/texture/joint/clip counts. OBJ animation is out of
scope.

Import performs one explicit axis/unit conversion, applies the definition
transform, and validates final local bounds against 16 tiles for placeables.
Do not silently rescale an oversized workstation. Cache imported assets by
content hash, import options, dependency version, and pipeline version.

Use `meshoptimizer` to generate discrete LODs, including skin-aware attribute
preservation where applicable. The bgfx `12-lod` example supplies prebuilt-LOD
switching/stipple ideas and `42-bunnylod` a specific progressive mesh approach;
neither is a general importer. Keep collision/support at full authored fidelity
and select render LOD by nearest wrapped bounds and screen-space error with
hysteresis. Optional dither transitions must not change picking or collision.

Share CPU/GPU meshes by model key and LOD. Workers produce CPU results; the
owner publishes them for upload. Follow existing bgfx ownership/deferred-delete
rules and screen-size culling. Tiny distant objects should cull rather than
remain drawn to the terrain horizon.

### 6.2 Light and shadow integration

Create an item shader using `world_surface.sh` conventions and bind
`LightRenderer::appendUniforms`, sky occlusion, material textures, and far-light
uniforms. Keep transforms eye-relative for normal draws and light-relative for
shadow draws.

Generalize the foliage-style CPU sampling instead of binding one chunk's light
volume to a model that may cross chunks. Small models can use one sample. Large
models can declare a small bounded set of local light probes; sample sky and
artificial light/chroma at those points and interpolate/select per vertex or
submesh. LODs retain equivalent probe behavior. Re-sample only when relevant
light revisions or the item transform changes.

Register placed and held emitters as entity-owned `LightSource`s with the shared
`LightEmission` data. Extend the entity near-field path in
`BlockLightPropagator`, update on movement/removal, and include item meshes in
`LightShadows` casters. Call `geometryChanged` with the changed world bounds.
Full solid cells additionally feed the sky heightmap and voxel opacity
snapshots; placing/removing them dirties the same sky/light paths as a tile edit
without becoming a terrain edit.

Fluid profiles treat only certified full cells as closed. Initially reject a
full-cell placement that would overwrite existing liquid unless a native,
accounted displacement operation explicitly supports it. Never delete water as
a side effect of placement. Partial objects retain the ordinary open fluid
profile. Removal restores the profile and lets normal hydrology resolve flow.

### 6.3 ozz-animation and locomotion

ozz 0.17.0 supplies runtime sampling/blending and offline
skeleton/animation/track builders. Its 0.17.0 root CMake file requires
**CMake 3.30**, so raise the root requirement and build documentation when
vendoring it. Disable ozz samples, howtos, tests, tools, FBX, and its duplicate
glTF executable; build the required runtime/offline libraries through
`add_subdirectory`. Keep ozz headers behind engine wrappers.

The shared glTF importer converts joint hierarchies, inverse-bind data, clips,
and tracks into `RawSkeleton`/`RawAnimation`, then builds immutable ozz runtime
assets. Verify that a mesh's skeleton hash matches its animation set. Preserve
stable joint and clip names for attachments and definitions.

The engine animation API provides:

- Shared immutable skeleton/clip assets and per-active-actor pose buffers.
- Sampling, normalized blend layers, cross-fades, local-to-model conversion,
  and a render joint palette.
- Named-joint/socket transforms for held items. Static props do not allocate an
  animation pose.
- A native locomotion controller driven by actual controller velocity,
  grounded state, movement direction, and action state. In-place clips are the
  default; physics moves the capsule.
- Optional root motion through ozz offline motion extraction and runtime motion
  sampling/blending. Apply a fixed-step motion delta through the character
  controller's sweep, never by teleporting the render transform or bypassing
  collision. Gameplay-critical root motion must not depend on render LOD.
- Near/mid animation update budgets; distant actors do not evaluate skeletal
  poses. Animation LOD must not alter action timing or simulation outcomes.

ozz does not replace the existing UI `Animator`/tween system, NPC decisions,
Jolt controllers, or a future character state machine. It supplies the skeletal
and motion primitives those systems consume.

## 7. Ordered implementation steps

Land these in order. Each step must build `app` and the affected headless test
targets; do not start a later system by duplicating an earlier contract.

### Step 1: dependencies and build baseline

- Pin and download:
  - Luau `0.749`.
  - ozz-animation `0.17.0` (`744eb9d99f606eda849acb0b1204f7a3dc20bca1`).
  - tinygltf `v2.9.0`, tinyobjloader `v2.0.0rc13`, meshoptimizer `v0.25`.
- Build Luau through its upstream CMake project with CLI/tests/web disabled and
  `EXCLUDE_FROM_ALL`; link only the VM and compiler libraries. Do not require a
  system Lua installation or a binder-managed runtime.
- Raise `cmake_minimum_required` to 3.30 for ozz 0.17.0. Set ozz options off for
  tools/samples/howtos/tests/FBX/gltf tooling and build only required libraries.
- Update `download_dependencies.py`, README dependency/build requirements,
  third-party notices, and relevant build guidance. Keep downloaded trees out of
  version control.

**Acceptance:** clean configure/build; a tiny linked executable compiles and
loads a typed Luau chunk in a sandboxed state and builds an ozz skeleton. No
system installation or vendored sample/test executable is needed.

### Step 2: ozz runtime kernel

- Add engine-owned wrappers for immutable skeleton/animation assets, sampling,
  blend layers, local-to-model output, motion deltas, and joint lookup.
- Implement the native in-place locomotion blend controller against synthetic
  idle/walk/run clips and a velocity/grounded input struct.
- Add offline root-motion extraction and fixed-step delta application data, but
  no direct Jolt writes from the animation module.

**Acceptance:** headless tests sample known transforms, normalize zero/partial
weights, cross-fade without NaNs, resolve named joints, preserve attachment
transforms, and produce expected loop/root-motion deltas. Identical inputs do
not depend on worker count. Existing UI tween tests still pass.

### Step 3: sandboxed asset-script loader

- Implement deterministic discovery of `assets/data/items/*.lua`, the generated
  `item_scripts` manifest, one sandboxed Luau state, per-script environments,
  source/bytecode/path limits, safepoint/time/memory budgets, API version
  checks, and diagnostics.
- Expose only definition registration and safe utility APIs. Persist no Luau
  objects. Add removed/failed-definition placeholders for existing saves; do
  not add mod metadata or a mod-directory loader.

**Acceptance:** valid asset scripts load deterministically. Scripts attempting
`ffi`, `os`, `io`, DLL loading, `require`, bytecode, escaping paths, infinite
loops, excess memory/state, or cross-script global access fail safely. Removing
a definition before reload preserves its unknown saved record and exposes no
capability.

### Step 4: native item/capability/action registry

- Implement item/placeable/support/collision/recipe/capability schemas and
  validation, stable keys, icon/model references, food/target tags, and the
  action query interface.
- Add block target tags and a tree-wood action-target adapter.
- Add small core pickaxe, axe, campfire/oven, table, bracket, wall lamp, and book
  fixtures; real art may initially be simple developer assets.

**Acceptance:** registry queries identify the exact accepted rock/wood targets,
recipe inputs/outputs and food tags, required tool tiers, work costs, station
use positions, and unsupported definitions. No NPC or Luau call is needed for
these queries.

### Step 5: model and animation asset pipeline

- Implement validated static glTF/OBJ import, textures/material subset, bounds,
  shared model cache, meshoptimizer LODs, and malformed-input diagnostics.
- Convert glTF skins/clips to ozz assets, verify skeleton compatibility, extract
  optional motion, and return joint palettes/attachment data through the step-2
  API.

**Acceptance:** CPU fixtures cover embedded/external textures, static and skinned
meshes, coordinate conversion, oversized models, invalid accessors, LOD index
validity/error bounds, and skeleton mismatch. A two-bone procedural asset bends
as expected and a locomotion set blends without changing collision data.

### Step 6: item identity, inventory, claims, and base save codec

- Implement stable IDs, stack equivalence, unique properties, inventories,
  owner/holder/reservation references, transfer validation, and `items.dat`.
- Keep reservations tied to an action ID with explicit release on completion,
  interruption, transfer, removal, or death.

**Acceptance:** stack/unique transfers conserve counts and owners; two workers
cannot reserve one unique tool; reload preserves IDs and claims; malformed and
old/missing files follow the codec rules. Transient EnTT handles never appear in
saves.

### Step 7: placed store and seam-safe spatial index

- Implement canonical snapped/free records, transformed AABBs, overlap indexes,
  residency sets, full-cell snapshots, revisions, and save/load integration.

**Acceptance:** place one object across a chunk boundary, a region boundary, X
wrap, and Z wrap; repeat with a rotated free object touching more than 2×2×2
chunks. Every overlap query finds exactly one ID, drawing/collision residency
has no duplicates, legacy bounded Z is respected, and unload/reload is stable.

### Step 8: placement validation and support graph

- Implement snapped quarter turns, free surface/socket placement, unified
  candidate results, collision overlap, support providers/requirements, bracket
  mounts, cycle rejection, and attachment persistence.

**Acceptance:** tables support valid objects; books retain arbitrary pose on a
 table; lamps require a bracket unless self-anchored; unsupported air/wall
 placement fails; chunk/region/world-seam supports work; supporter unload does
 not invalidate a valid attachment. Preview and commit return identical failure
 reasons for the same world revision.

### Step 9: unified picking, placement preview, and Jolt collision

- Return a nearest-hit variant containing either `TileRaycastHit` or a placed
  item ID/revision/local hit. Use authored item colliders and preserve tile hit
  behavior.
- Add static item bodies to the shared active physics context, using the same
  wrapped images as characters. Invalidate by item revision, not mesh/LOD state.

**Acceptance:** nearest tile/item picking works across seams; a character cannot
 walk through a table but can pass partial spaces allowed by its collider;
 streaming and reload do not duplicate bodies; a far LOD never removes collision.

### Step 10: support loss and loose drops

- Implement stable-order dependent revalidation, `drop`/`break`, local Jolt
  drops, durable distant settled drops, operation IDs, and save/resume.

**Acceptance:** removing a table drops a book once; breaking a bracket applies
 the lamp's configured behavior; chained support loss cannot cycle or duplicate
 goods; reload during a fall and during a multi-item cascade conserves every
 item. Magical floating fixtures use `support = none`, not a loss exception.

### Step 11: full-cell sky, light, and water obstruction

- Publish immutable full-cell overlays/revisions to sky heightmap, sunlight and
  block-light opacity snapshots, fluid profiles, and relevant room/path queries.
- Reject unaccounted liquid displacement. Keep partial-cell items out of these
  whole-cell barriers.

**Acceptance:** a full opaque item darkens the cells below and closes the fluid
 profile at both chunk and world seams; removal relights/reopens correctly. A
 book, chair, and partial lamp change neither sunlight nor water. No terrain edit
 is fabricated and save/reload produces the same light/fluid result.

### Step 12: item rendering, LOD, light probes, and emitters

- Add static/skinned item draws, shared LOD selection, screen-size culling,
  dither/hysteresis if used, CPU light probes, far lights, shadow casters, and
  entity light registration.
- Add held-item rendering through a named socket/attachment transform, with a
  static debug attachment until protagonist meshes arrive.

**Acceptance:** headless selection/caching tests plus a device smoke scene show
 correct wrap transforms, LOD hand-over, light-probe continuity, moving/removing
 emitters, shadow invalidation, and skinned attachment. Record draw calls, mesh
 memory, import time, and frame cost. Without a display, mark visuals unverified
 and provide reproduction steps.

### Step 13: interaction sessions and declarative local UI

- Implement native range/line-of-sight/permission/revision checks, sessions,
  declarative controls/events, native storage/crafting panels, and cancellation.

**Acceptance:** a script can open its allowed panel and request a declared
 action, but cannot forge another item/actor, retain a widget, or commit after
 moving away/removing the station. Keyboard/pointer, UI scale, and language
 switching remain functional.

### Step 14: mine, chop, and cook through the shared action service

- Implement persistent action IDs/progress/claims and native executors for the
  three acceptance actions. Mining/chopping use `WorldEditor` and existing tree
  rules; cooking consumes/produces inventory goods atomically at commit.
- Expose expected effects and compact work summaries for future AI and distant
  execution. Revalidate target revision and reservations at every commit.

**Acceptance:** a fake actor with no AI can discover, reserve, start, interrupt,
 save/resume, and finish each action. Rock rejects an axe-only rule, wood rejects
 a pickaxe-only rule, and the station produces exactly the declared food once.
 Repeating with different executor batching and a local/distant handover gives
 the same inventory, terrain, claims, and next deadline.

### Step 15: independently removable composite parts

- Add optional composite definitions: group key, part definitions/local poses,
  required parts, and group capabilities. Validate group placement atomically;
  index and save each part independently.

**Acceptance:** a multi-region test assembly has one group identity and no seam
 duplicates. Removing/damaging one part removes only that part and disables only
 capabilities whose requirements fail. Reload preserves damaged/incomplete
 groups and all remaining supports/actions.

### Step 16: integrated sample content and Luau authoring documentation

- Replace developer fixtures with a small coherent built-in set using the same
  Luau API: one tool per gathering action, one cooking station/recipe, a table,
  book, bracket, lamp, and one small composite.
- Write `docs/modding/items.md` for asset-content authors, covering schema,
  16-tile bounds, both placement modes, collision/support/full cells,
  capabilities/actions, icons/models/LODs, local UI, save compatibility, and
  Luau type/bit rules. Add an animation asset guide covering glTF joints/clips,
  sockets, locomotion, root motion, and limits.
- Update asset generation and module guides for the finalized layout. Document
  that separate-folder mods are future work.

**Acceptance:** adding one Luau script under `assets/data/items/` and
 regenerating the manifest adds one placeable and recipe without changing C++.
 Removing that script preserves existing saves as described above. Generated
 manifests contain only intended changes.

### Step 17: end-to-end hardening and measurements

Run focused tests after every step, then the full suite at integration points:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build --target app world_logic_tests --parallel
ctest --test-dir build --output-on-failure -R 'item|placeable|script|model|animation|action'
ctest --test-dir build --output-on-failure
```

Also exercise Release, relevant sanitizer builds, `DEV_BUILD=OFF`, and a clean
configure with CMake 3.30. Add opt-in device scenes rather than registering GPU
tests in default CTest.

The final matrix includes:

- Both pose modes at chunk/region/X/Z seams, plus legacy bounded Z.
- Save/reload with crossed regions unloaded, pending drops, active work, a
  removed item definition, and a composite missing one part.
- Support loss while terrain and another item are removed in one operation.
- Full-cell versus partial-cell light/water behavior and no unaccounted fluid
  deletion.
- Repeated local/distant action handoffs and cancellation during model/work jobs.
- Shutdown with pending imports, Luau failure, streaming, and deferred GPU meshes.

Benchmark a dense room and a synthetic large save. Record placed/unique counts,
per-record and spatial-index bytes, `items.dat`/`actions.dat` write time, model
and animation cache memory, active colliders, visible instances/LODs, animation
pose cost, p95/p99/worst frame time, and peak process memory. Compare against
the NPC plan's 6 GB whole-game ceiling. Pagination or instancing complexity must
be justified by these measurements.

## 8. Final playable checkpoint

The item foundation is ready for NPC stage 3 when all of the following work
without adding NPC-specific item fields later:

1. Carry a pickaxe, axe, and food ingredients in distinct owned inventories.
2. Place a snapped oven across a region seam and a free-posed book on a table;
   attach a lamp to a bracket at an arbitrary valid wall position.
3. Walk into item collision, interact through local UI, and observe correct
   model LOD, light, and full-cell obstruction.
4. Remove the table/bracket and reload during the resulting drop without losing
   or duplicating anything.
5. Have a headless fake actor perform the exact future NPC queries and complete
   mine, chop, and cook actions with persistent claims and one atomic result.
6. Remove one composite part and see only its dependent capabilities stop.
7. Play a skinned glTF locomotion set through ozz with a held item attached to a
   named joint; physics/action outcomes remain unchanged at every animation LOD.

At that point NPC work can add perception, decisions, routing, social
permission, and cohort scheduling on top of stable item/action contracts rather
than revisiting basic item behavior.
