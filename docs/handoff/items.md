# Handoff: items, placeables, Luau content, and skeletal animation

**Status (7 December 2026): steps 1–20 (dependencies, build baseline, the ozz
runtime kernel, the sandboxed Luau asset-script loader, the native
item/capability/action registry, JSON authoring with the support-schema
cleanup, the validated glTF/OBJ model, collider, LOD, and skeletal-animation
pipeline, generated model icons with a persistent content-addressed cache,
stable item identity with weight inventories, cargo/equipment references,
action claims, and the base `items.dat` codec, the placed-object store with a
seam-safe spatial index, placement validation with the support graph,
unified tile/item picking with static Jolt item colliders, weight inventory,
cargo carrying, anatomy equipment and on-site construction, support loss
with durable loose drops, full-cell sky/light/water obstruction, item
rendering with LOD, light probes and emitters, native interaction sessions
with declarative local UI, the shared mine/chop/cook action service,
independently removable composite parts, the integrated sample content with
Luau authoring documentation, and end-to-end hardening with the dense-room and
large-save benchmark) landed.** Build the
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
- Every item has a required 3D model, a required `PlaceableDefinition`, local
  gameplay bounds, and at least one physical collider. An item with no world
  representation is not valid content. This lets every item be dropped, placed,
  and rendered. Author one `ItemDefinition` in standalone Luau, standalone JSON
  (`*.item.json`), or JSON with a linked behavior-only Luau script; all three
  forms use the same native schema.
- Every item declares a positive **mass in kilograms**. Carrying is separate
  from being placeable. Required carry modes are:
  - `inventory`: small goods and hand equipment; carried by total weight with
    no fixed inventory slot count. `stack_size` limits grouping only.
  - `two_handed`: one bulky instance in the dedicated cargo slot, occupying both
    hands, with speed/stamina/energy penalties and actor-specific lift checks.
- Construction is **opt-in per item**, not inferred from model size. Providing
  construction data makes a new instance start from a blueprint plus delivered
  materials/work and activate only when complete; an item without construction
  data is an ordinary item even when its model is large. After completion the
  finished instance is ordinary: a sufficiently capable actor may carry it in
  the cargo slot, or actors may deconstruct and rebuild it. Construction does
  not make a completed item intrinsically immovable, and direct creation from
  inventory/cargo is not an alternative for constructible objects.
- An actor's strength, body size/reach, species, injuries, equipment, and
  abilities decide whether it can lift an item at all. Small species may fail to
  grip even a light stool. Future strength or telekinesis abilities may raise
  effective mass/dimension limits; normal handling must not assume any actor can
  carry any item.
- An explicit PNG icon always wins. If `icon` is absent, generate an icon from
  the model on first use and cache it outside `assets/`; a changed model or icon
  pipeline invalidates that generated cache entry.
- A definition's resolved local gameplay bounds must fit within
  **16×16×16 tiles**. Explicit `bounds` are optional overrides; otherwise a
  dedicated `COLLIDER_BOUNDS` model node supplies them. This cap is local-space,
  not a requirement
  to occupy a whole chunk and not a promise that an arbitrarily rotated world
  AABB spans only 2×2×2 chunks.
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
| Item actions | `src/game/actions/` | Shared action descriptions, validation, claims, progress, interruption, commit results, interaction sessions and declarative UI requests |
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

- Namespaced `id`, localization key, optional explicit PNG icon key/path,
  `tags`, stack limit, required model, and optional hand-attachment transform.
  An item without an explicit icon derives one from its required model.
- Required `mass_kg` and carry mode: `inventory` or `two_handed`. Carry mode
  controls how the item travels, not whether it can ever be carried. Cargo
  carrying declares hand occupancy, hold points/grip envelope, and optional
  movement/stamina multipliers. Any item can use the cargo slot if the actor's
  effective capacity, reach/grip, and current load permit it.
- Required `PlaceableDefinition` and local bounds: placement mode, collision
  with optional floor/wall support roles, full solid cells, interaction points,
  unsupported behavior, light/thermal emission, and placement rules. Explicit
  `bounds` may override the `COLLIDER_BOUNDS` marker; `icon` remains optional.
- Optional construction data: blueprint footprint/materials, work stages,
  required skill/tools, permissions, and deconstruction salvage. The presence
  of this block declares the item constructible; model size never does.
  Construction is the only way to create that initial instance. Once complete
  it is a normal persistent item and can be carried if actor capacity permits.
  Any item may opt into construction, including one whose bounds fit in a
  single tile.
- Equipment compatibility metadata: accepted anatomy slot tags, conflict groups,
  species/body-layout restrictions, and attachment transforms. Ordinary
  inventory slots do not decide equipment; anatomy does.
- Optional unique-state fields such as durability, quality, or charges. Stack
  only interchangeable definitions with equivalent persistent properties.
- Structured `capabilities` and native action/recipe references.
- Optional bounded Luau event names and declarative UI definition.

Use stable `ItemId` and `PlacedItemId` 64-bit values for unique objects. A
`PlacedItemRecord` stores its item/definition key, canonical anchor, pose mode,
orientation, owner, optional support attachment, optional composite link,
revision, and validated native/script state. Owner, holder, and reservation are
separate references, matching `npc-v1.md`; there is no universal shared colony
inventory.

Ordinary inventory is **weight-based**, not slot-based: its total item mass
cannot exceed the holder's capacity, and item counts are unlimited except by
that capacity, ownership, stack grouping, and gameplay restrictions. Carried
and worn equipment contributes to physical load unless a future storage ability
says otherwise. Equipment itself uses anatomy-defined slots described below,
not generic inventory positions.

An actor has one dedicated bulky-cargo slot in addition to weight inventory and
equipment. A `two_handed` item occupies that slot and both hands while carried;
it is moved as one persistent item instance, not converted into stack goods.
Picking it up removes it from world collision/support/station use, preserves its
state, and displays it in both hands. Cargo mass counts toward the actor's load
and applies movement/stamina penalties. Putting it down or placing it validates
support and space first. Death, incapacitation, or interruption drops or safely
releases the carried instance exactly once.

Each species/creature anatomy definition provides named equipment sockets such
as head, face, torso, back, waist/holster, left/right hand, legs/feet, tail, or
other species-specific points. Items declare compatible socket tags and
conflict groups. Humanoid clothing can require a humanoid shoulder/torso layout;
a species without that anatomy rejects it. Animals, wolves, and dragons likewise
use their own layouts and species-specific garments. The same anatomy data
supplies reach/grip and body-size inputs for cargo lift checks. Slots are not
assumed to be humanoid and are never inferred from a generic inventory index.

The current `components/inventory.hpp` and `ownership.hpp` are sketches using
transient EnTT handles. Audit/replace them at the first real consumer rather
than saving those handles. An inventory has its own stable ID so an eventual
person, container, or settlement can refer to it without inheriting a temporary
ECS identity.

### 3.2 Pose and bounds

Use metres/tiles, Y up, canonical stored X/Z, and double-precision world pose.
Store a snapped pose as an integer anchor, optional half-tile offsets in X
and Z, and yaw index 0–3. The PLAC v2 section stores these offsets. PLAC v1
records retain their original integer positions. Store a free pose
as double position plus normalized quaternion and its placement mode. Reject
non-finite values and invalid scales during loading and placement.

Keep separate local bounds for rendering, gameplay, collision, support, and
full-cell occupancy. When `placeable.bounds` is present it overrides gameplay
bounds. Otherwise exactly one `COLLIDER_BOUNDS` model node supplies them; do not
scan visible geometry to infer them. Every item has a model, so every item gets
bounds from that model or an explicit override. The marker must enclose
selected/manual collision, support areas, and interaction points. Defer those
checks until marker import, but do not reject an omitted `bounds` field during
initial content loading.

Compute the transformed world AABB for indexing; never assume the number of
covered chunks from the 16-tile local cap. Resolve the nearest wrapped image for
drawing, physics, and queries with `WorldWrap`, including both X and Z and legacy
bounded-Z saves.

### 3.3 Collision, occupancy, and support roles are different data

- **Collision:** authored boxes/convex parts or full-cell-generated boxes. It is
  used by characters, placement overlap, item raycasts, and loose drops. Render
  triangles are not the default collider. Omitted collision automatically uses
  named glTF collider nodes when present; JSON/Luau can instead declare manual
  boxes or `collision = "model"` to require those nodes.
- **Full solid cells:** sparse local grid cells explicitly certified by the
  author to fill a complete tile. These feed light/sky/fluid obstruction. A
  dense 16³ allocation per small item is forbidden; use sparse runs/lists and
  share immutable definition data.
- **Support roles:** optional `floor` or `wall` metadata on a box collider.
  A floor collider's upward face supports floor items; a wall collider's
  vertical faces support wall items. No separate provider areas or table-top
  records exist, and support is never inferred from render triangles.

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
- Cargo handling requirements and construction/deconstruction actions, exposed
  with the same expected-cost/effect vocabulary used by NPC decisions.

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

Support requirements are only `none`, `floor`, `wall`, or `ceiling`. `floor`
accepts a suitable terrain floor or an upward support region of a model/manual
collider marked `floor`; `wall` accepts a suitable solid wall tile or a vertical
support region of a collider marked `wall`; `ceiling` requires a suitable solid
tile above. Regions may be rectangular or rounded convex surfaces, so a
cylindrical table top supports items across its disk. Remove `item_surface`,
`table_top`, `wall_mount`, provider arrays, and all bracket/provider enums. A
book simply requires `floor`, so it can rest on terrain or a table's floor
collider without a table-specific rule.

Snapped placement validates transformed occupancy and support contact cells.
Free placement starts from a unified world raycast that identifies a tile or a
placed item's collider part and local support surface. It aligns to the hit
point/normal within tolerances and records the supporter ID, collider part,
local contact point/normal, and attachment transform where applicable. A table
accepts a book only on a surface actually marked `floor`, not on an arbitrary
triangle or collider side.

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

### 3.6 Carrying and on-site construction

Carry modes and construction participate in the same placeable record lifecycle:

- `inventory` items enter owned weight-limited inventories, or an
  anatomy-compatible equipment slot when equipped. Dropping or placing creates
  the same item's world form. Placement does not change its definition or saved
  identity.
- `two_handed` items use the one cargo slot. Pickup validates ownership,
  reservation removal, free hands, reach/grip, clearance, mass and dimensions
  against the actor's effective capacity, current load, and available stamina.
  While carried the item has no world collider or support dependency. Movement
  speed and stamina/energy drain use actor, load, and item modifiers, and both
  hands remain blocked from tools, weapons, climbing, or other two-handed
  actions. Dropping and placing release the slot only after the world record
  commits.
- Construction is opt-in for initial creation: only an item that declares
  construction data needs a saved blueprint with reserved footprint/support and
  the declared items/materials. Actors perform staged work; only the completed
  revision activates collision, support, light, rendering, and station
  capabilities. Partial sites expose only blueprint/staging state.
  Deconstruction uses configured work/tool/skill checks and emits declared
  salvage, which may be raw materials, components, or nothing. An item without
  construction data is created directly as an ordinary item even when its
  model is large.
- After a constructible object is completed, it is no longer
  construction-locked. A capable actor may lift it from its completed pose into
  cargo, carry it, and place it elsewhere. Actors that fail the capacity check
  must deconstruct it and build a new instance. The same rule applies to any
  smaller object that opted into construction.

Size is not an absolute carry prohibition. Construction is an opt-in authoring
choice: an item that declares construction data starts from a blueprint and
normally uses a two-handed cargo profile once it exists; an item without that
data is created directly as an ordinary item. A sufficiently strong actor can
lift a constructed object; weak or small actors cannot and must
deconstruct/rebuild it. Equipment with a valid hand attachment remains
equipment rather than furniture cargo.

An actor's effective lift capacity comes from strength, body mass/size, anatomy
reach/grip, injuries, worn equipment, current load, and abilities. Small species
or weakened actors may fail to lift even a stool; the action reports the
limiting requirement. Exceptional abilities may raise allowed mass/dimensions
for any cargo: strength-based lifting still requires the cargo slot and both
hands, while a future telekinesis method defines its own hand occupancy,
concentration, range, speed, and energy costs. These are actor/action modifiers,
not item prohibitions. Cancel, death, unload, or failed placement must leave the
item in exactly one valid location.

## 4. Luau asset-content contract

### 4.1 Content layout and lifecycle

V1 discovers built-in content beneath `assets/data/items/`; there is no `mods/`
directory, mod manifest, dependency resolver, enabled-mod list, or external
content permission UI. It accepts three authoring forms:

1. `*.lua`: a complete definition table, as landed in step 4.
2. `*.item.json`: one definition object or an array of definition objects using
   exactly the same fields and native `item_json` validator. No Luau execution
   is needed for a static item.
3. `*.item.json` with `"script": "relative/behavior.lua"`: JSON owns the
   complete declarative definition and the linked script supplies only
   `api_version`, the allowed callbacks, and optionally `ui`. The path is
   relative to `assets/data/items/`. A linked script returns no `id`, model,
   capabilities, or other duplicate definition fields, so there is no merge
   precedence to misread. JSON must not also define fields owned by its linked
   behavior script.

The `.item.json` suffix keeps new definitions out of the legacy `thermal.json`
loader and the existing JSON `data` array. Generate deterministic, sorted
`item_scripts` and `item_definitions` arrays in `assets/definitions.json`.
Exclude `*.item.json` from the legacy scan. The content loader first reads JSON
definitions and collects linked script paths, then runs linked scripts in
behavior mode and unlinked scripts in complete-definition mode. Each execution
still receives a fresh environment, including when several JSON items reuse a
generic behavior script.

Model, PNG, and linked-script references remain native paths constrained to
their approved asset roots; Luau never resolves arbitrary paths. Load entries
in manifest order. Duplicate IDs are errors and silent overrides are forbidden.
Save stable item keys and the item API version, not source load-order IDs. If a
definition is removed or fails to load, its existing saved record becomes an
inert placeholder and remains preserved. Never rewrite an unknown item as air
or delete its inventory stack. Hot reload is a later development tool, not a
runtime mutation mechanism in V1.

Each script returns a definition table. Illustrative shape only—the validator,
not this example, is authoritative:

```lua
local item = {
    api_version = 1,
    id = "core:iron_pickaxe",
    name = "item.iron_pickaxe.name",
    stack_size = 1,
    mass_kg = 1.2,
    carry_mode = "inventory",
    model = { path = "models/items/iron_pickaxe.glb" },
    placeable = { placement = "free" },
    equipment = { slots = { "hand_right", "hand_left" } },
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

The equivalent static JSON definition uses the same keys. An explicit icon can
be an existing texture key or an asset-relative PNG path; both bypass generated
icons:

```json
{
    "api_version": 1,
    "id": "core:raw_berries",
    "name": "item.raw_berries.name",
    "icon": "textures/items/raw_berries.png",
    "stack_size": 20,
    "mass_kg": 0.01,
    "carry_mode": "inventory",
    "model": { "path": "models/items/raw_berries.glb" },
    "placeable": { "placement": "free" },
    "food": { "tags": ["food", "raw"], "nutrition": 4, "hydration": 1 }
}
```

To attach behavior, add `"script": "food/berry_behavior.lua"` and keep only
`api_version` and permitted behavior fields in that script. Because every item
is placeable, each definition declares `handling` and `placeable`; objects may
add collision, support, full cells, interaction points, station capabilities,
and construction data as applicable. Use arrays and explicit fields rather than
functions that inspect terrain during registration.

A definition may also declare optional `composite` data:

```json
"composite": {
  "group": "core:forge_group",
  "parts": [
    { "id": "hearth", "item": "core:forge_hearth", "anchor": true },
    { "id": "bellows", "item": "core:forge_bellows", "offset": [1, 0, 0] },
    { "id": "anvil", "item": "core:forge_anvil", "offset": [0, 0, 1],
      "required": false }
  ],
  "capabilities": [
    { "kind": "station", "action": "core:smith", "recipes": ["core:iron_ingot"],
      "requires": ["hearth", "bellows"] }
  ]
}
```

Exactly one part is the `anchor` and must name the defining item at zero offset
and yaw. Each other part names a normal item definition and a local `offset` in
tiles plus an optional quarter-turn `yaw`; snapped parts land on a half-tile
lattice, while free parts follow the anchor rotation. Every part is placed,
indexed, saved and removed as its own record, so load-order ids never identify
a group. A group capability is active only while its `requires` parts are
present; omitting `requires` requires every `required` part. A placement
commits all parts or none.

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

A definition's `ui` table, or an `on_interact`/`on_ui` return value, is plain
data: `title`/`subtitle` strings and `controls` (or the `buttons = {{ id,
label }}` shorthand). Each control has a `type` of `label`, `button`,
`progress`, `item_slot` or `separator`, an optional stable `id`, a
localization-key or literal `label`/`text`, optional declared `action`/`recipe`
keys, an `item` key plus `count` for a read-only slot, and a `progress` value
from 0 to 1. Callback contexts carry only `event` (`interact` or `ui`),
`actor`, `placed`, `item`, `definition`, `revision`, `point`, and for UI events
`control`, `value` and `event_data = { id, ui_revision, value }`. A request is
`{ kind = "action" | "craft" | "storage_item", action, recipe, item }`; the
session accepts only actions/recipes the item already declares and storage
instances in its supplied inventory. Native station and storage capabilities
append recipe inputs/outputs and item slots automatically.

## 5. Persistence and spatial residency

Start with a world-scope, atomically written `items.dat` using
`SectionContainer`: one authoritative record per unique item/placed object, next
ID state, inventories, actor carry-slot references, construction blueprints and
delivered materials, support/composite references, and loose drops. Item
actions live in a versioned `actions.dat` (`ACTN` v1) owned by the shared
action service, so progress, next deadlines and claims have one owner;
`items.dat` keeps the item reservations those claims use. Derive in-memory
spatial indexes on load;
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

### 6.1 Import, authored colliders, and LOD

Pin `tinygltf` for glTF 2.0 and `tinyobjloader` for OBJ. Support static opaque
and alpha-cutout meshes, external/embedded images through the native asset
root, glTF skins/clips, and a documented small material subset. Reject network
references, escaping paths, invalid accessors, NaNs, unsupported skin counts,
and excessive vertex/index/texture/joint/clip counts. OBJ animation is out of
scope.

Import performs one explicit axis/unit conversion and applies the definition
transform. Resolve omitted gameplay bounds solely from `COLLIDER_BOUNDS`, not
from visible vertices. Explicit `bounds` remain an override. Validate the
resolved bounds against 16 tiles and then validate support areas, collision,
full cells, and interaction points against them. Do not silently rescale an
oversized workstation. Cache imported assets by content hash, import options,
dependency version, and pipeline version.

Standard glTF is sufficient for authored colliders: scene nodes preserve names
and transforms. Use this project convention, not a hypothetical glTF physics
extension:

- `COLLIDER_BOUNDS`: exactly one real box mesh for a placeable whose definition
  omits `bounds`. Transform its mesh-local AABB into item space and use the
  resulting item-local AABB as gameplay bounds. It is a bounds marker, not a
  physical collider, and is never submitted to Jolt. The name is exact: a
  trailing dot or other suffix is not a bounds marker. Missing or multiple
  markers are errors when omitted bounds need resolution. Explicit `bounds`
  make the marker unnecessary; supplying conflicting marker and explicit values
  is an authoring error rather than a silent merge.
- `COLLIDER_<name>`: a **physical collider** with its shape inferred from the
  mesh. Transform its vertices into item space. Use an oriented box when they
  form a box; otherwise use their convex hull. This accepts cylinders directly:
  a cylindrical collider becomes a rounded polygonal convex collider, not a
  rectangular one. Concave meshes become their convex approximation, so use
  several collider objects when needed.
- `COLLIDER_FLOOR_<name>`: a **physical collider** of any inferred convex shape
  plus a `floor` support role. Derive the support region from its upward
  boundary/top face: an oriented rectangle for a box, or a convex polygon/disk
  approximation for a cylinder. Reject a floor role without a sufficiently
  upward horizontal region. A round table uses this for its solid top and for
  item support; it is not a trigger-only surface.
- `COLLIDER_WALL_<name>`: a **physical collider** of any inferred convex shape
  plus a `wall` support role on vertical boundary regions. Boxes support their
  vertical sides; cylinders and other convex shapes support at the ray hit with
  that surface's normal. Store the support contact and local normal rather than
  assuming a single planar face. Reject wall regions that are not sufficiently
  vertical. The collider still blocks characters and objects along its full
  inferred volume.

Collider names are case-sensitive and must match exactly one of:

```text
COLLIDER_BOUNDS
COLLIDER_<name>
COLLIDER_FLOOR_<name>
COLLIDER_WALL_<name>
```

`<name>` is a non-empty case-sensitive token of ASCII letters, digits, or
hyphens. It contains no underscore or whitespace. Any other `COLLIDER_*_*` form
is rejected, including unknown roles and extra separators. There are no shape
tokens in names; the importer always infers the physical shape from geometry.

Keep collider objects as separate named mesh objects in Blender and include
them in the glTF export. Do not join them into the render mesh or use an export
filter that omits non-renderable/hidden helper objects; glTF preserves the node
data only if the exporter writes it. Traverse every root listed by the active
scene: Blender may export a collider as a sibling of the model root. These nodes
never enter render meshes, render bounds, LODs, shadow casters, or icon captures.
Omitted `collision` automatically uses named model colliders and must resolve
to at least one physical collider for every item. `collision = "model"`
requires one valid named node; an empty array is invalid for content. A
non-empty manual array is mutually exclusive with model colliders. Manual box
entries may also declare `support = "floor"` or `support = "wall"`; there is
no separate provider schema. Extend the native collision record to represent
transformed boxes and hulls while keeping existing manual AABBs as
identity-transform boxes. Collision uses full authored
geometry regardless of render LOD. Every item model must include the bounds
marker and enough physical collider geometry to be dropped or placed; a bounds
marker alone is not collision.

Use `meshoptimizer` to generate discrete LODs, including skin-aware attribute
preservation where applicable. The bgfx `12-lod` example supplies prebuilt-LOD
switching/stipple ideas and `42-bunnylod` a specific progressive mesh approach;
neither is a general importer. Select render LOD by nearest wrapped bounds and
screen-space error with hysteresis. Optional dither transitions must not change
picking or collision.

Share CPU/GPU meshes by model key and LOD. Workers produce CPU results; the
owner publishes them for upload. Follow existing bgfx ownership/deferred-delete
rules and screen-size culling. Tiny distant objects should cull rather than
remain drawn to the terrain horizon.

### 6.2 Generated model icons and cache

An explicit `icon` texture key or `.png` path always uses that PNG and performs
no model render or cache lookup. Otherwise, on first inventory/UI request,
render the model's LOD0 into a small dedicated offscreen bgfx target with an
orthographic camera, transparent background, deterministic orientation, and
simple neutral lighting. Fit from visible render bounds, not
`COLLIDER_BOUNDS`: gameplay bounds may intentionally exclude small decorative
details that an icon should still show. Exclude collider nodes and world
lighting so icons do not depend on the current place or time. Queue a
bounded number of captures/readbacks per frame rather than rendering every
item during startup.

Store generated files under **`cache/item_icons/`** in the Anymalsima working
directory, never in `assets/` or a world save. Key each entry by the full model
and external buffer/image dependency contents, import options, icon camera and
resolution, and model/icon pipeline versions. Use a cryptographic content
fingerprint in sidecar metadata and validate it on every cache hit; a path or
timestamp alone is insufficient. Atomically publish the PNG and metadata after
readback succeeds. Encode RGBA through the already vendored
`bimg::imageWritePng`; bgfx readback requires `BGFX_TEXTURE_READ_BACK`, the
`BGFX_CAPS_TEXTURE_READ_BACK` capability check, and waiting for the returned
frame number.

A model/dependency/pipeline hash mismatch regenerates the entry. Corrupt or
partial cache files are ignored and rebuilt without blocking play. Load the
result as a caller-owned runtime texture and release it through the normal GPU
lifetime path; generated entries do not modify `assets/definitions.json`.
`cache/` must be ignored by version control. To promote a liked icon, copy the
PNG into `assets/textures/items/`, set the item's explicit `icon`, and regenerate
the asset manifest. A model with neither an explicit icon nor a successful
capture uses the ordinary missing-icon placeholder and reports a diagnostic.

### 6.3 Light and shadow integration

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

### 6.4 ozz-animation and locomotion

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
- Add small core pickaxe, axe, campfire/oven, table, wall lamp, and book
  fixtures; real art may initially be simple developer assets.

**Acceptance:** registry queries identify the exact accepted rock/wood targets,
recipe inputs/outputs and food tags, required tool tiers, work costs, station
use positions, and unsupported definitions. No NPC or Luau call is needed for
these queries.

### Step 5: JSON authoring and support-schema cleanup

- Add deterministic `*.item.json` discovery and route standalone JSON through
  the existing native `item_json` parser. Support one object or arrays, saved-key
  placeholders, and behavior-only linked Luau scripts with no ambiguous field
  merge. Keep `thermal.json` and all legacy loaders unchanged.
- Accept explicit PNG paths as well as existing texture keys; leave `icon`
  optional when a model can generate it later. Current model-only items are the
  generated-icon fixtures; the berry PNGs remain explicit-icon fixtures.
- Make `model`, `placeable`, `mass_kg`, and `carry_mode` required. Keep
  construction/salvage data optional and opt-in: only items that declare it
  need a blueprint, regardless of model size. Add equipment-compatibility data.
  Reject content without a world model, positive mass, bounds source, or
  physical collider. Add fixtures for weight inventory, two-handed cargo, an
  oversized regular item, and a large constructible object that must be built
  from a blueprint before a strong fixture can carry it. Content lacking newly
  required world assets becomes inert until its model is supplied.
- Make `placeable.bounds` optional. Preserve an explicit value as an override,
  leave an omitted value unresolved until its model's `COLLIDER_BOUNDS` marker
  is imported, and defer validation that needs it. Every item has a model;
  model-less definitions are invalid rather than falling back to explicit
  bounds.
- Remove `ProviderKind`, `SupportProvider`, `providers`, `item_surface`,
  `table_top`, and `wall_mount`; there is no bracket or standalone surface
  provider left to migrate. Use `support = { "wall" }` for the wall lamp,
  `support = { "floor" }` for the book/table, add direct ceiling-light coverage,
  and add optional floor/wall roles to inferred convex collision data.

**Acceptance:** equivalent Lua and JSON definitions compile to equivalent native
records. Static JSON starts no script, JSON-linked behavior binds only its own
callbacks, and duplicate IDs/fields and escaping script paths fail clearly.
Definitions with neither `bounds` nor `icon` pass initial loading without being
assigned placeholder assets or premature geometry errors, while missing
`model`, `placeable`, `mass_kg`, `carry_mode`, or physical collision fails
validation. Inventory and cargo profiles round-trip; construction data is
optional, so an oversized model without it remains a regular directly
placed/carried item, while a constructible model stays carryable after
completion by a capable actor. Equipment with incompatible anatomy slots is
rejected. Wall lamps attach directly to declared wall support and ceiling
lights to a solid ceiling. The provider-free table definition remains valid and
gets its book-supporting floor surface only from its model/manual floor
collider.

### Step 6: model and animation asset pipeline

- Implement validated static glTF/OBJ import, textures/material subset,
  `COLLIDER_BOUNDS` resolution without visible-geometry scans, shared model
  cache, meshoptimizer LODs, and malformed-input diagnostics.
- Import `COLLIDER_BOUNDS`, `COLLIDER_<name>`, `COLLIDER_FLOOR_<name>`, and
  `COLLIDER_WALL_<name>` nodes with item-local transforms. Names are
  case-sensitive, `<name>` has no underscore, and any other `COLLIDER_*_*`
  form is rejected. Infer box versus convex hull naturally from geometry.
  Exclude helpers from every visual result, auto-detect physical colliders
  when `collision` is omitted, keep floor/wall colliders physically solid while
  exposing their rectangular/rounded support regions, and implement explicit
  `collision = "model"` validation.
- Convert glTF skins/clips to ozz assets, verify skeleton compatibility, extract
  optional motion, and return joint palettes/attachment data through the step-2
  API.

**Acceptance:** CPU fixtures cover embedded/external textures, static and skinned
meshes, coordinate conversion, oversized models, invalid accessors, LOD index
validity/error bounds, and skeleton mismatch. Fixtures without explicit bounds
resolve solely from one exact marker; missing/multiple/suffixed markers fail
clearly, and visible vertices cannot change that result. Every valid item model
has one bounds marker and at least one physical collider; marker-only or
collider-only models fail item validation. Collider fixtures cover omitted-field
auto-detection, naturally inferred boxes and convex hulls, rotated/scaled boxes,
cylindrical colliders, missing meshes, shear rejection, strict collider-name
acceptance and `COLLIDER_*_*` rejection, visual exclusion of every helper node,
and no LOD-dependent collision. Floor/wall fixtures are physically solid and
expose only correct upward or vertical regions; a cylinder top blocks movement
and accepts a book within its polygonal disk but rejects a pose beyond its rim.
A two-bone procedural asset bends as expected and a locomotion set blends
without changing collision data.

### Step 7: generated model icons and persistent cache

- Implement the bounded on-demand offscreen icon queue, deterministic camera and
  neutral lighting, bgfx capability/readback handling, and runtime texture
  ownership.
- Implement atomic PNG/sidecar writes under `cache/item_icons/` with full model,
  dependency, option, and pipeline hashes. Explicit PNGs bypass this system;
  missing/corrupt entries rebuild. Add `cache/` to `.gitignore`.

**Acceptance:** the first request for a model-only tool/placeable generates a
valid RGBA PNG, the second reuses it without rendering, and changing the model,
an external texture, or the icon pipeline regenerates it. Collider nodes never
appear. Berry icons and every other explicit PNG remain untouched after model
edits, failed readbacks leave no valid-looking partial cache, and a liked cached
PNG can be promoted into `assets/textures/items/`.

**Landed:** `engine/render/item_icon.*` owns the deterministic framing,
cryptographic fingerprint and atomic PNG/sidecar cache;
`render/item_icon_renderer.*` owns the bounded queue, offscreen bgfx target,
readback and runtime textures. Headless CTest covers framing, fingerprint
invalidation, cache reuse/corruption and explicit-source bypass. The actual
GPU capture path needs a display device; `tests/item_icon_smoke` exercises it
when one is available.

### Step 8: item identity, inventory, claims, and base save codec

- Implement stable IDs, stack equivalence, unique properties, weight-limited
  inventories, the separate single cargo slot, equipment references,
  owner/holder/reservation references, transfer validation, and `items.dat`.
  Item instances move atomically between world, inventory/equipment, and cargo;
  they are never duplicated.
- Keep reservations tied to an action ID with explicit release on completion,
  interruption, transfer, removal, drop, or death.

**Acceptance:** stack/unique transfers conserve counts, mass, and owners;
weight capacity rejects overloaded inventories; cargo mode rejects two bulky
items at once; construction state does not change carry eligibility after
completion; two workers cannot reserve one unique tool; reload preserves IDs,
cargo occupancy and claims; malformed and old/missing files follow the codec
rules. Transient EnTT handles never appear in saves.

**Landed:** `items/item_store.*` owns stable `ItemId`/`InventoryId` records,
stack equivalence by definition/state/owner, optional durability/quality/
charges, weight capacity, one cargo slot per holder, anatomy equipment slots,
owner/holder separation and action-ID reservations. Transfers validate fully
before mutating, preserve unique IDs where possible, merge only equivalent
stacks, and release claims exactly once on transfer, removal or holder loss.
`world/save/items_codec.*` writes the world-scope `items.dat` `ITEM` v1
section with next-ID counters, inventory membership, cargo/equipment slots and
claims, preserves unknown sections and content keys, normalizes unsafe
next-ID counters, and rejects duplicate IDs, dangling membership, bad
locations, non-finite values and trailing data. `save_catalog::readItems`
treats a missing file as empty. Headless CTest covers transfers, capacity,
cargo occupancy, two-worker claims, reload and malformed inputs.

### Step 9: placed store and seam-safe spatial index

- Implement canonical snapped/free records, reserved blueprint/site states,
  transformed AABBs, overlap indexes, residency sets, full-cell snapshots,
  revisions, and save/load integration.

**Acceptance:** place one object across a chunk boundary, a region boundary, X
wrap, and Z wrap; repeat with a rotated free object touching more than 2×2×2
chunks. A partial construction site reserves its footprint without activating
collision/capabilities. Every overlap query finds exactly one ID, drawing/
collision residency has no duplicates, legacy bounded Z is respected, and
unload/reload is stable.

**Landed:** `world/placeables/placed_item_store.*` owns canonical snapped/free
poses, `PlacedItemId` records, construction blueprint/building phases,
transformed world AABBs, a three-dimensional wrapped chunk-bucket index with
exact overlap queries, unique presentation/collision residency, sparse full-cell snapshots
and monotonic revisions. Records that cross chunk, region, X or Z seams are
indexed under every covered canonical bucket and queried through the nearest
wrapped image, so one placed ID is found once per query and one record appears
once per residency set. Unknown saved definition keys remain preserved but
unindexed and inert. `world/save/placeables_codec.*` writes the `PLAC` v2
section of `items.dat`; `items_codec` and `save_catalog::writeItems` publish
`ITEM` and `PLAC` in one atomic file. Headless CTest covers chunk/region/X/Z
seams, a rotated free object spanning more than eight chunks, construction
footprint reservation without collision, full-cell revisions, unknown
definitions, reload stability and malformed sections.

### Step 10: placement validation and support graph

- Implement snapped quarter turns, free collider-face placement, unified
  candidate results, collision overlap, terrain and collider-face support,
  direct wall/ceiling attachment, cycle rejection, and attachment persistence.

**Acceptance:** a table's physical `COLLIDER_FLOOR_*` cylinder blocks a
 character and also supports a book without any provider field; the same book
 can rest on terrain. Wall lamps attach only to terrain walls or physical
 `COLLIDER_WALL_*` surfaces where their definition declares wall support;
 ceiling lights require a suitable solid tile above; unsupported
 air/wall/ceiling placement fails; chunk/region/world-seam supports work;
 supporter unload does not invalidate a valid attachment. Preview and commit
 return identical failure reasons for the same world revision.

**Landed:** `world/placeables/placement.*` adds one validated candidate result
for both pose modes. `PlacementTerrain` supplies wrapped solid-cell queries;
`previewPlacement` checks canonical snapped/free poses, terrain and collider
overlap, terrain floors/walls/ceilings, and model/manual floor and wall support
regions (including convex hull/cylinder surfaces) through the nearest wrapped
supporter image. `commitPlacement` revalidates against the captured store and
terrain revisions and stores the supporter ID and collider part on the record.
`alignToSurface` builds free or snapped poses from a picked surface.
`PlacedItemStore::setLinks` and load-time snapshot validation reject support
cycles. Headless CTest covers shipped table-cylinder support for a book, the
same book on terrain, direct wall and ceiling attachment, unsupported air,
gaps and open ceilings, X/Z/region seams, failure-reason parity, cycle
rejection and attachment persistence across restore.

### Step 11: unified picking, placement preview, and Jolt collision

- Return a nearest-hit variant containing either `TileRaycastHit` or a placed
  item ID/revision, collider part, local surface point/normal, and support role.
  Use authored item colliders and preserve tile hit behavior.
- Add static item bodies to the shared active physics context, using the same
  wrapped images as characters. Invalidate by item revision, not mesh/LOD state.

**Acceptance:** nearest tile/item picking works across seams; a character cannot
 walk through a table but can pass partial spaces allowed by its collider;
 streaming and reload do not duplicate bodies; a far LOD never removes collision.

**Landed:** `world/placeables/item_collider.*` converts manual and imported
colliders to convex point sets and clips world rays against their hull planes;
it also identifies the floor/wall support region under a hit.
`world/placeables/picking.*` returns either the existing `TileRaycastHit` or a
placed record's ID, revision, collider part, world/local surface point and
normal, and support role, choosing the nearer hit and keeping the tile on an
exact tie. `castPlacedItemRay` resolves every record's nearest wrapped image
relative to the ray, and `castWorldRay` accepts a null store for the unchanged
tile-only path. `world/placeables/placed_item_collision.*` keeps one static
Jolt compound body per completed placed record and wrapped image in the
caller's active physics world, skips blueprint/building sites, rebuilds only
when the placed revision or image changes, and resolves body user data back to
the record. `GroundedProbe::setPlacedItems` adds those bodies to the probe's
existing world so characters collide with them alongside terrain. Headless
CTest covers nearest tile/item hits, item-local surfaces and support roles,
X/Z/region seams, rotated free poses, convex cylinder hulls and the shipped
round table, a blocking table versus an authored gate opening, revision and
wrapped-image reuse, construction activation, reload without duplicate bodies,
and a shipped hull as a physical body.

### Step 12: weight inventory, cargo carrying, equipment, and construction

- Implement weight-based inventories with no slot-count limit, per-unit item
  mass, total-load validation, and carried/worn equipment contribution. Keep
  `stack_size` as stack grouping only. Implement the one bulky-cargo slot and
  atomic pickup/drop/place transitions for any item whose mass/dimensions fit
  the actor's effective cargo capacity and grip envelope.
- Implement anatomy-driven equipment socket layouts and item compatibility:
  humanoid and nonhumanoid slots, required/conflicting tags, species restrictions,
  hand/back/waist/holster alternatives, and wearables for animal body plans.
- Validate reach, clearance, ownership, reservations, free hands, current load,
  effective lift capacity, grip/body size, injuries, and stamina. Apply
  movement and stamina/energy modifiers while loaded or carrying cargo, and
  block hand/tool/weapon actions while both hands hold cargo. Release cargo
  exactly once on interruption, death, or unloading.
- Implement opt-in construction for items that declare construction data:
  reject direct initial placement from inventory/cargo for those items, reserve
  support/footprint for a saved blueprint, accept required deliveries, execute
  staged work/tool/skill requirements, and activate the completed revision.
  Model size never opts an item in. After completion the instance can be
  carried by any eligible actor. Deconstruction emits declared salvage for
  actors that cannot or choose not to carry it.
- Expose capacity overrides for future strength/telekinesis abilities.
  Strength-based lifting still uses the cargo slot and both hands; telekinesis
  supplies its own hand, range, concentration, speed, and energy requirements.

**Acceptance:** inventory contents fill by weight rather than slot count; adding
one heavy item can exceed capacity while many light items fit. A weak/small
actor fails to lift a stool for a reported mass, grip, or reach reason; a normal
actor carries it in the cargo slot, cannot use a pickaxe meanwhile, moves
slower, and spends stamina. Attempting to create a large workstation directly
from inventory/cargo is rejected until its blueprint and construction complete;
once built, a sufficiently strong fixture can pick it up and carry it with both
hands, while a weaker actor must deconstruct/rebuild. A telekinesis fixture uses
its declared method. Humanoid-only clothing rejects a shoulderless body plan,
while species-specific animal garments equip correctly. Interrupt/reload during
carry preserves one location. Building a large object requires all delivered
materials and work before it collides or supports anything; deconstruction
returns exactly its declared salvage.

**Landed:** `items/carry.*` owns the actor-side carrying rules. `AnatomyProfile`
supplies species, body layout, named sockets, reach, grip, body mass and base
strength; `ActorCondition` adds stamina, health, named injuries and the
telekinesis concentration check; `CarryOverride` raises mass/extent/reach and
can declare telekinesis hand occupancy, movement and stamina terms. Effective
limits and total load (weight inventory plus worn equipment plus cargo) feed
`pickUp`, `drop`, `equip` and `loadEffects`. Pickup validates ownership,
reservations, clearance, free hands, current load, mass, grip, reach, stamina
and cargo occupancy before mutating the store, deducts its stamina cost, and
releases the cargo slot only after the item leaves it. Equipment matching
checks species, declared body layout, conflict groups and occupied sockets,
chooses the first free hand/back/waist/holster alternative, and `handItems`
returns nothing while two-handed cargo blocks both hands. The module keeps
`ItemStore` authoritative and never stores transient handles.

`world/placeables/construction.*` makes construction mandatory only when a
definition provides construction data; item bounds never opt an item in.
`admitInitialPlacement` rejects direct initial creation for constructible items
but allows a completed instance to be put down again. `createBlueprint` commits
an item-less `Blueprint` record through normal placement validation, so it
reserves pose, support, footprint and wrapped index entries without collision,
support surfaces or capabilities. `deliverMaterials` consumes partial
deliveries from a weight inventory and persists them (tag or exact-key
matching) while
`advanceConstruction` enforces full delivery, per-stage skill/tool gates and
bounded work before creating the unique instance and activating the completed
revision. `deconstruct` validates the worker, creates exactly the declared
salvage, then retires the placed record and its original item; salvage that
does not fit the destination inventory stays in the world. `items/item_store.*`
adds equipment/cargo mass queries, reservation-aware `consumeItem`, and
`ItemRegistry::findFirstWithTags` supplies deterministic data-only salvage
resolution. Headless CTest covers weight loading, mass/grip/reach and injury
reasons, cargo hand blocking and load penalties, telekinesis overrides,
anatomy/species/conflict equipment checks, double-release/reload safety,
blueprint reservation, partial delivery, staged work, direct-creation
rejection, completed-item carry and deconstruction salvage.

### Step 13: support loss and loose drops

- Implement stable-order dependent revalidation, `drop`/`break`, local Jolt
  drops, durable distant settled drops, operation IDs, and save/resume.

**Acceptance:** removing a table drops a book once; removing a supporting wall
 or ceiling tile applies the attached item's configured behavior; chained
 support loss cannot cycle or duplicate goods; reload during a fall and during
 a multi-item cascade conserves every item. Magical floating fixtures use
 `support = none`, not a loss exception.

**Landed:** `world/placeables/support_loss.*` builds the support graph from a
snapshot before any record is retired, revalidates dependents with
`checkRecordSupport`, and applies each definition's `drop` or `break` behavior
in a deterministic cascade. `removePlaced` retires already-picked-up roots
without dropping their own items, `loseSupport` applies behavior to explicit
roots, and `terrainChanged` revalidates terrain-supported floor, wall and
ceiling attachments. Operation IDs are allocated once per cascade; a retried
operation or an item that already owns a drop reuses it, so a save taken in the
middle of a fall or a multi-item cascade cannot duplicate goods. Unloaded
terrain leaves an attachment untouched for a later revalidation. Broken
records are removed without remains; dropped records keep the same unique item
and become one `LooseDrop`. `world/placeables/loose_drops.*` owns free drop
poses, Falling/Settled state, motion and revisions. `SupportLoss::settleDrop`
resolves the first resident solid cell below a distant drop, while
`world/placeables/loose_drop_physics.*` owns one local Jolt body per Falling
drop and wrapped image and reports its final pose when it sleeps. `items.dat`
gains a `DROP` v1 section via `world/save/loose_drops_codec.*`, written
atomically with `ITEM` and `PLAC`; missing files load as empty. Headless CTest
covers table removal, wall/ceiling/floor tile loss, support-free fixtures,
break without drops, chained and batched cascades, operation retry, save/reload
during a fall, local Jolt settlement and malformed codecs.

### Step 14: full-cell sky, light, and water obstruction

- Publish immutable full-cell overlays/revisions to sky heightmap, sunlight and
  block-light opacity snapshots, fluid profiles, and relevant room/path queries.
- Reject unaccounted liquid displacement. Keep partial-cell items out of these
  whole-cell barriers.

**Acceptance:** a full opaque item darkens the cells below and closes the fluid
 profile at both chunk and world seams; removal relights/reopens correctly. A
 book, chair, and partial lamp change neither sunlight nor water. No terrain edit
 is fabricated and save/reload produces the same light/fluid result.

**Landed:** `world/placeables/full_cell_overlay.*` projects the placed store's
certified `fullCellSnapshot()` into an immutable, revisioned overlay indexed by
canonical chunk bucket and world column. `ChunkManager::setFullCells` publishes
one overlay, wakes local reservoir cells, invalidates affected meshes/light and
emits `fullCellsChanged`; it never writes chunk storage or marks a chunk
persist-dirty, so save/reload rebuilds the same overlay from `items.dat`.
`applyFullCells` merges opaque cubes into sky columns and chunk tiles without
inventing terrain. `SkyHeightMap` includes the overlay in source builds and
loaded-column scans and invalidates only changed columns; `SunLightPropagator`
and `BlockLightPropagator` include overlay cells in their immutable per-chunk
opacity snapshots, rescan/relight affected buckets, and keep partial-cell items
out. `ChunkManager::fluidProfileAt` returns a closed profile and
`waterAccess` a blocked cell for overlay cells, including X/Z wrapped images,
while ordinary partial solids keep their exact profile. `RoomAir` treats full
cells as walls and ceiling shelter and rescans on publication. Placement gains
`LiquidDisplacement`: a completed full-cell item cannot overwrite existing
liquid without a future accounted displacement operation. Headless CTest covers
store projection and reload, chunk/global seam lookups, sky columns, the real
`SkyHeightMap`, sunlight and block-light obstruction/relighting, sealed fluid
profiles, partial-item non-obstruction, and liquid rejection.

### Step 15: item rendering, LOD, light probes, and emitters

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

#### Testing item placement in gameplay

Build with `DEV_BUILD=ON`. Enter a world, open the developer panel with **F3**,
and choose **Items**. Pick an item from the icon palette and click **Arm
placement**. Press **F4** to pin the panel, or close it with **F3**, then aim
at the world and left-click. The model preview is green for an accepted pose
and red for a rejected one. The panel shows the validator's rejection reason.
Snapped items rotate in quarter turns and center on the selected floor tile.
Full-cell objects use their authored voxel alignment. Free items use a degree slider and can
attach to a picked collider surface, wall, or ceiling as their definition
allows.

- Place `core:table` on a flat voxel floor, then place `core:book` on its
  tabletop. The developer palette supplies completed objects by default.
  Enable **Use blueprint for construction items** to test the normal
  construction admission path and its blue model.
- Put `core:wall_lamp` against a vertical voxel face. Try the same lamp on
  the ground to see its wall-support rejection. At night, use **Show in hand**
  and move to see its light follow the debug attachment. **Clear hand**
  removes that preview emitter.
- Use **Arm removal** and click a placed item, blueprint, or fallen item.
  Reload the world to check that remaining objects, construction sites, and
  loose drops retain their records in `items.dat`.
- The Items tab reports item draws, shadow draws, GPU mesh memory, model load
  and import time, and CPU submission time.

The shipped table and campfire models place their bounds bottoms at local
Y = 0 so their snapped anchors can align with a flat voxel floor. New snapped
floor models should use that same origin convention. Items with authored
`model.light_probes` accept one to eight local XYZ positions within 32 metres
of the origin. One probe supplies uniform lighting and multiple authored
probes blend by inverse squared distance. Without authored positions, meshes
up to one metre sample above their top centre. Larger meshes interpolate eight
bounds-corner probes. Probe voxel samples wrap in X and Z and are invalidated
by chunk readiness, light revisions, and eviction.

The world and shadow passes use the same projected-error LOD selection. Models
at 64 projected pixels and above keep the authored LOD so thin parts remain
visible up close. Models below 0.75 projected pixels are culled. World draws
use eye-relative transforms, including held items at the `hand_right`
socket with the definition's `hand_transform`. The debug actor provides a
static socket until a protagonist rig is available. Animated item instances
of the same model share the first clip's looping presentation pose. Completed
placed items cast far-light shadows. Changes to their pose or residency dirty
the affected atlas faces. The voxel near field uses terrain and authored full
cells for opacity.

Run the opt-in `item_world_smoke` target with a display and Vulkan. It places
objects near both world seams, moves and removes emitters, checks shadow
invalidation and save/reload, and renders an animated mesh and placement ghost.
It writes a TGA and reports draw, memory, import and frame timings.

```bash
cmake --build build --target item_world_smoke --parallel 8
build/tests/item_world_smoke /tmp/anym-item-smoke
```

The 960×540 Debug Vulkan smoke on an RX 6600 recorded 16 peak item draws,
14 peak shadow draws, and 168 KiB of GPU mesh buffers across four models.
Load and import took 1.36 s and peak item submission took 68 ms, including
GPU uploads. Warm frames averaged 0.77 ms of CPU time and 0.04 ms of GPU time
for this small scene. Headless tests were running alongside the capture.

### Step 16: interaction sessions and declarative local UI

- Implement native range/line-of-sight/permission/revision checks, sessions,
  declarative controls/events, native storage/crafting panels, and cancellation.

**Acceptance:** a script can open its allowed panel and request a declared
action, but cannot forge another item/actor, retain a widget, or commit after
moving away/removing the station. Keyboard/pointer, UI scale, and language
switching remain functional.

**Landed:** `actions/interaction.*` owns native interaction sessions. A session
binds one durable actor and completed placed record to its revision, chosen
interaction point, storage inventory, unique action claim and panel revision.
`open`, `update` and `handle` revalidate actor liveness, the placed record and
item instance, the observed revision, interaction range, the caller's
permission (`InteractionEnvironment::canUse`) and voxel line of sight before
anything else happens. Any failure closes the session, so a moved, removed or
overwritten object cannot commit a stale request. Script `on_interact` and
`on_ui` callbacks run on the owner thread through
`ItemScriptRegistry::call` with the same safepoint/time/memory budgets as
loading; the callback receives only opaque numbers for the actor/item/placed
IDs and returns bounded plain data. `items/item_definition.hpp` adds the static
`ui` schema and parses `label`, `button`, `progress`, `item_slot` and
`separator` controls plus the `buttons = {{ id, label }}` shorthand. Script and
static panels can return an action/recipe request, but only one already
declared by the session item; requests naming another actor, placed ID,
definition or owner are rejected, and storage requests must name an instance in
the session's supplied inventory. Every accepted request carries the session's
placed ID, observed revision and action claim so a later executor revalidates
the same target before committing. Script panels replace the previous panel
revision, so a control captured from an old widget tree cannot be replayed.
Native station capabilities append recipe inputs/outputs and declared
craft buttons; native storage capabilities append item slots from the supplied
weight inventory.

`states/gameplay_state.cpp` opens a session with **E** on the picked placed
item, builds the declarative panel through `UIManager`/`Text`/`TextButton` on
open and whenever the panel revision changes, and destroys the tree on close,
**E**, **Escape**, invalidation or removal. Labels, progress bars and item slots
use the existing UI scale and localization wrapper; mouse clicks are consumed
by the widget tree while the session is revalidated every update.
The headless CTest covers range, obstruction, permission, actor/item/revision
forgery, stale panel events, static/`on_interact` replacement, undeclared
actions and native station/storage panels. Device visuals and pointer
behaviour remain manually exercised because the default suite starts no
window.

### Step 17: mine, chop, and cook through the shared action service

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

**Landed:** `actions/action_service.*` owns persistent action IDs, progress,
next deadlines, tool/input/target claims and the three native executors.
`reserve`, `start`, `advance`, `interrupt`, `resume`, `commit` and `cancel`
revalidate the live target, its revision, the tool reservation and every input
claim before changing anything. Mining and chopping do not finish on the first
click: total work is native block data (`1 + hardness` work units), and the
work rate is the tool's `work_rate` and tier multiplied by skill, raw strength,
health, stamina and injury factors. Higher hardness therefore slows progress
toward 100%, while a skilled, strong, healthy actor with a better tool moves
faster. Recipes use the recipe `work` and a skill/condition rate without a
strength term. `actions/world_action.*` is the `WorldEditor` adapter: it reads
the live tile, resolves living wood to its tree species when the column is
ready, and removes the block through the same editor that triggers the existing
tree cut rules. Cooking snapshots the item store, consumes the planned stacks,
creates the declared outputs and moves them into the source inventory in one
commit; any failure restores the snapshot so no food is duplicated or lost.
`ActionWorkSummary` exposes target tags, total/completed work, progress per
second, seconds and next deadline, stamina cost and expected consumes/outputs
for future AI and distant executors.

`world/save/actions_codec.*` writes the versioned `actions.dat` `ACTN` v1
section with next IDs, record revision, stable action/tool/target/station/
recipe keys, progress, deadline, tool tier, resolved input claims and outputs.
`save_catalog::readActions` treats a missing file as empty; `GameplayState`
loads and saves it with `items.dat`, and a restored active action whose item
claims are missing becomes interrupted rather than committing against a
different resource. Headless CTest covers the power/hardness curve, wrong-tool
rejection for rock and wood, non-immediate progress, claim release, exact
once-only cooking, interrupt/save/resume, equal results under different
executor batching, and codec corruption.

### Step 18: independently removable composite parts

- Add optional composite definitions: group key, part definitions/local poses,
  required parts, and group capabilities. Validate group placement atomically;
  index and save each part independently.

**Acceptance:** a multi-region test assembly has one group identity and no seam
 duplicates. Removing/damaging one part removes only that part and disables only
 capabilities whose requirements fail. Reload preserves damaged/incomplete
 groups and all remaining supports/actions.

**Landed:** `items/item_definition.hpp` adds an optional `composite` block with a
stable `group` key, a part list (`id`, `item`, local `offset`, `yaw`, `anchor`,
`required`) and group `capabilities` whose `requires` entries name part ids.
Exactly one part is the anchor, it names the defining item at the zero local
pose, and every part names a normal item definition. `world/placeables/
composites.*` resolves snapped parts on a half-tile lattice (rotating local
offsets with the group yaw) and free parts through the anchor quaternion.
`previewCompositePlacement` validates every part's own support and overlap and
rejects sibling AABB overlap; `commitCompositePlacement` creates one ordinary
placed record per part, links siblings to the anchor record through the saved
`composite`/`composite_part` fields, and rolls the whole group back if any part
fails. Each part therefore has its own spatial index entry, residency, support
link, revision, full cells and save record, so a group can straddle chunk,
region, X and Z seams without duplicate IDs. `CompositeGroupState` derives
presence and completeness from the live store; a group capability is active
only while all of its named parts are present, and an empty requirement list
means every required part is present. Removing a part through the existing
`SupportLoss` path removes only that record and its dependents; remaining parts
and their own support/actions stay intact, while capabilities that name the
missing part deactivate. `PLAC` v2 already round-trips the links; snapshot
validation now rejects a dangling composite link, a missing part name and a
part that is itself used as an anchor. Headless CTest covers definition and
capability parsing, snapped/free local poses, atomic rejection and rollback,
an assembly across chunk/region/X/Z seams without duplicate queries, selective
capability deactivation after part removal, and incomplete-group reload.

### Step 19: integrated sample content and Luau authoring documentation

- Replace developer fixtures with a small coherent built-in set using the same
  schema: one tool per gathering action, one cooking station/recipe, a table,
  book, berries, direct wall lamp, direct ceiling light, and one small
  composite. Every item gets its own model, bounds marker, physical collider,
  positive mass, and placement mode. Demonstrate weight inventory, a two-handed
  table/stool, and a large constructed workstation that ordinary actors cannot
  lift but a strength fixture can. Use a mix of standalone JSON, standalone
  Luau, and JSON-linked behavior.
- Write `docs/modding/items.md` for asset-content authors, covering all three
  authoring forms, explicit/`COLLIDER_BOUNDS` bounds and the 16-tile cap, both
  placement modes, manual/model collision and collider-floor/wall support,
  direct ceiling attachment, full cells, capabilities/actions, weight inventory,
  carry modes, cargo-slot and lift requirements, anatomy equipment slots,
  construction blueprints/materials/salvage, explicit and generated icons,
  model LODs, local UI, save compatibility, and Luau type/bit rules. Document
  the collider naming convention and Blender cube-mesh workflow. Add an
  animation asset guide covering glTF joints/clips, sockets, locomotion,
  root motion, and limits.
- Update asset generation and module guides for the finalized layout. Document
  that separate-folder mods are future work.

**Acceptance:** adding one JSON definition or Luau script under
 `assets/data/items/` and regenerating the manifest adds one placeable and
 recipe without changing C++. Every built-in item visibly drops and places with
 its own model; no definition lacks model, mass, bounds, collision, placement,
 or carry mode. Removing one source preserves existing saves as described above.
 Generated manifests contain only intended changes.

**Landed:** the built-in set now covers the full sample contract. Standalone
Luau ships the pickaxe/axe, campfire and cooking recipe, table, wall lamp,
campfire-kit composite, firewood part, material goods and the 150 kg
constructed workbench; standalone JSON ships the ceiling light; the book keeps
JSON-linked behavior. Every item has its own model with a `COLLIDER_BOUNDS`
marker and at least one physical `COLLIDER_*` helper, positive mass, a carry
mode and a placement mode. The workbench declares construction data, so it
needs a blueprint, staged work and delivered wood/stone/metal before it exists
(it also exceeds one tile on X); an ordinary human fails its lift check while
a strength override carries it in the cargo slot. `core:campfire_kit` is the small composite: the fire pit and a
separate firewood stack are indexed, supported, saved and removed
independently, and the group cooking capability deactivates when the fuel part
is removed. `docs/modding/items.md` documents all three authoring forms,
bounds/colliders and the 16-tile cap, both pose modes, support and full cells,
capabilities/recipes, weight inventory and cargo, anatomy equipment,
construction, composites, icons, local UI, saves and Luau rules.
`docs/modding/animation.md` documents glTF joints/clips, sockets, locomotion,
root motion and import limits. Module guides and the asset generator point at
the finalized layout. Headless CTest resolves every shipped model and proves
the shipped construction tags are satisfiable, the composite graph is valid,
and the workbench needs construction and a strength-capable carrier.

### Step 20: end-to-end hardening and measurements

Run focused tests after every step, then the full suite at integration points:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build --target app world_logic_tests --parallel 8
ctest --test-dir build --output-on-failure -R 'item|placeable|script|model|animation|action'
ctest --test-dir build --output-on-failure
```

Also exercise Release, relevant sanitizer builds, `DEV_BUILD=OFF`, and a clean
configure with CMake 3.30. Add opt-in device scenes rather than registering GPU
tests in default CTest.

The final matrix includes:

- Equivalent standalone JSON, standalone Luau, and JSON-linked behavior;
  `COLLIDER_BOUNDS` resolution plus explicit-bounds override; explicit PNG
  stability plus model/dependency/pipeline icon-cache invalidation.
- Rotated/scaled glTF collider boxes and hulls, excluded from rendering and
  icons, with no collision change across render LODs.
- Both pose modes at chunk/region/X/Z seams, plus legacy bounded Z.
- Save/reload with crossed regions unloaded, pending drops, active work, a
  removed item definition, and a composite missing one part.
- Support loss while terrain and another item are removed in one operation.
- Weight-limited inventory and anatomy-driven equipment slots, including
  incompatible species/garments and worn-load effects.
- Two-handed cargo and construction/deconstruction, including insufficient
  lift/grip capacity, interruption/death while carrying, partial delivery,
  reload, direct carriage of large objects by strong actors, and exceptional
  carry overrides.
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

**Landed:** `tests/benchmarks/items_benchmark.cpp` (target `items_benchmark`,
excluded from the default build) loads the shipped definitions and CPU models,
then reports both scenarios without a device. The room builds 1,024 ordinary
placed records for every valid shipped item, with the production wrapped spatial
index, full-cell projection, residency sets and model LOD selection. The save
builds 100,000 unique items, 8,125 weight inventories, 25,000 placed records,
10,000 pending/settled drops and 20,000 active/reserved actions, then round-trips
`ITEM`/`PLAC`/`DROP` and `ACTN` through the real atomic save catalog. Frame
numbers include the production store query, LOD selection and a 16-actor,
64-joint idle/walk/run sample-and-blend; they exclude GPU submission and draw
time. See [tests/README.md](../../tests/README.md#item-system-benchmark) for the
command.

Release benchmark (GCC 16.2.1, 16 threads; 1,024 room records, 100,000 save
items, 600 frames):

| Measurement | Result |
| --- | --- |
| Dense room | 1,024 placed / 1,024 unique items |
| Room spatial index | 38 buckets, 1,254 entries, 695 B/record (0.68 MiB) |
| Room `ITEM`+`PLAC` encode | 13,681 B, 13 B/record |
| `query` / `residencyFor` / `fullCellSnapshot` | 31.7 / 214.0 / 41.4 µs |
| Visible room instances / active colliders | 535 / 1,024 |
| Room render LODs (0/1/2/3) / culled | 378 / 11 / 27 / 119 / 43 |
| Room frame CPU p50 / p95 / p99 / worst | 0.165 / 0.185 / 0.290 / 0.429 ms |
| Model cache | 100.8 MiB across 15 models, 289 ms import |
| Animation pose per actor (64 joints, sample+blend) | 1.17 µs; 336 KiB pose buffers |
| Large save | 100,000 items, 8,125 inventories, 25,000 placed, 10,000 drops, 20,000 actions |
| Snapshot / placed-index estimate | 47.6 MiB / 16.4 MiB (689 B/record) |
| `items.dat` / `actions.dat` | 735,546 / 267,135 B |
| `items.dat` write / read | 78.6 / 38.6 ms |
| `actions.dat` write / read | 25.4 / 17.6 ms |
| Peak process RSS | 223.4 MiB (3.64% of the 6 GiB ceiling) |

The item foundation therefore fits comfortably inside the NPC plan's memory
budget at these counts; no pagination or instancing complexity is justified by
this measurement. The GPU device scenes remain the place for draw-call and
visual frame measurement.

Hardening fixes found while running the matrix:

- `ModelImport` generated LODs while holding a reference into `asset.lods`
  (the first appended LOD could reallocate it) and passed the `ModelVertex`
  size as the stride of a packed float3 position array. The next ratio pass
  could read freed index data and meshoptimizer could read far past the
  position buffer; Release shipped-model imports crashed and ASan caught the
  second read. The authored ranges are copied and the packed stride is used.
- `FALL` v3 records whether a checkpoint was already settling. A reload
  resumes the deposit at the exact saved pose instead of simulating the body
  again, so a large trunk cannot write a second partial copy of its wood a
  fraction of a tile away. v1 and v2 checkpoints still decode.
- `LocationManager::onPlayerRegionChanged` no longer adds another unload ring
  when the new ring was deferred. Fast travel stays within the documented
  `MaxUnloading` plus one predecessor ring instead of growing one ring past it.
- Three generated-world cases that legitimately exceed the old CTest budget now
  carry explicit 60–150 s timeouts instead of failing the full suite on a
  slower machine.

The full 888-case suite passes in Debug (Clang 22.1.8) and Release
(GCC 16.2.1, `DEV_BUILD=OFF`). A GCC ASan + UBSan logic build passes the item,
scripting, region-deferral and falling-settlement cases (LeakSanitizer is
disabled in this sandbox). A clean CMake 4.4 configure builds `app`,
`world_logic_tests` and `items_benchmark`. Opt-in GPU
scenes (`item_icon_smoke`, `item_world_smoke`, `lod_render_smoke`) remain
`EXCLUDE_FROM_ALL` and are never registered in CTest.

## 8. Final playable checkpoint

The item foundation is ready for NPC stage 3 when all of the following work
without adding NPC-specific item fields later:

1. Carry a pickaxe, axe, and food ingredients in owned inventory/equipment
   slots; every one of them drops and places as its own 3D model.
2. Carry a table or stool in the single two-handed cargo slot with the required
   speed/stamina penalties; a weak actor fails the lift check. Place a snapped
   oven across a region seam and a free-posed book on a table; attach a wall
   lamp directly to a valid wall and a ceiling light to a solid ceiling.
3. Build a large object from its required blueprint and delivered materials,
   then lift it with a capable actor or deconstruct it into declared salvage.
   Reload with partial delivery and while carrying bulky cargo.
4. Walk into item collision, interact through local UI, and observe correct
   model LOD, light, full-cell obstruction, and generated icons.
5. Remove the table and the wall/ceiling support tiles, then reload during the
   resulting drops without losing or duplicating anything.
6. Have a headless fake actor perform the exact future NPC queries and complete
   mine, chop, cook, carry, build, and deconstruct actions with persistent
   claims and one atomic result. Exercise a strength/telekinesis carry override.
7. Remove one composite part and see only its dependent capabilities stop.
8. Play a skinned glTF locomotion set through ozz with a held item attached to a
   named joint; physics/action outcomes remain unchanged at every animation LOD.

At that point NPC work can add perception, decisions, routing, social
permission, and cohort scheduling on top of stable item/action contracts rather
than revisiting basic item behavior.
