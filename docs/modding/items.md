# Making items

This guide explains how to add items, placeable furniture, tools, stations and
recipes with data files only. No C++ changes are needed for normal content. For
the design contract and the completed item foundation, see the handoff
`docs/handoff/items.md`.

Built-in content currently lives in `assets/data/items/`. There is no
separate-folder mod loader, mod manifest, dependency resolver or hot reload in
V1; those are future work. The native item API is deliberately versioned so a
future mod host can load the same definitions from another folder.

## Overview

| You want | You write | Where |
| --- | --- | --- |
| A tool, food, prop, piece of furniture or station | one item definition | `assets/data/items/` |
| Its 3D model | glTF `.glb`/`.gltf` or static `.obj` | `assets/models/items/` |
| An optional hand-drawn icon | a PNG | `assets/textures/items/` |
| A generated icon | nothing; the model supplies it | `cache/item_icons/` at runtime |
| Physics, support and interaction | `COLLIDER_*` nodes in the model, or manual boxes | the model or the definition |

Every item has a world form. A definition without a model, a placeable block,
positive `mass_kg`, a carry mode or physical collision is invalid content.
Every item can therefore be dropped, placed, rendered and inspected.

After adding or renaming any file, run from the repository root:

```bash
python3 generate_assets.py                   # rebuilds assets/definitions.json
cmake --build build --parallel 8             # copies assets beside the game
```

`generate_assets.py` writes two sorted arrays into `assets/definitions.json`:

- `item_definitions` lists every `*.item.json`.
- `item_scripts` lists every `*.lua` that is not linked as a behavior script.

The loader reads static JSON first, then linked behavior scripts, then complete
standalone Lua definitions. Keep both source lists sorted by the generator; do
not edit `assets/definitions.json` by hand.

## The three authoring forms

All three forms compile to the same native schema. Pick the one that fits the
content.

### 1. Standalone JSON

A `*.item.json` file contains one object or an array of objects. Use it for
static content and for data that a game designer should be able to edit without
touching Lua. `assets/data/items/furniture/ceiling_light.item.json` is a
shipped example; `assets/data/items/small/book.item.json` shows an array-free
object that links behavior.

```json
{
    "api_version": 1,
    "id": "core:raw_berries",
    "name": "item.raw_berries.name",
    "icon": "textures/items/raw_berries.png",
    "stack_size": 20,
    "mass_kg": 0.01,
    "carry_mode": "inventory",
    "tags": ["food", "ingredient"],
    "model": { "path": "models/items/raw_berries.glb" },
    "placeable": {
        "placement": "free",
        "collision": "model",
        "support": ["floor"],
        "unsupported": "drop"
    },
    "food": {
        "tags": ["food", "raw", "fruit"],
        "nutrition": 2,
        "hydration": 0.1
    }
}
```

Static JSON starts no Luau state and cannot declare callbacks.

### 2. Standalone Luau

A `*.lua` file returns one complete definition table. It is the most flexible
form for hand-written content because it can build tables with loops and
constants, but it must still return plain data. Shipped tools, the campfire,
the table, the lamps and the material items use this form.

```lua
local item = {
    api_version = 1,
    id = "core:iron_pickaxe",
    name = "item.iron_pickaxe.name",
    stack_size = 1,
    mass_kg = 1.2,
    carry_mode = "inventory",
    tags = { "tool", "metal", "pickaxe" },
    model = { path = "models/items/iron_pickaxe.glb" },
    hand_transform = {
        position = { 0, 0, 0 },
        rotation = { 0, 0, 0, 1 },
        scale = { 1, 1, 1 }
    },
    equipment = {
        slots = { "hand_left", "hand_right" },
        body_layouts = { "humanoid" }
    },
    placeable = {
        placement = "free",
        collision = "model",
        support = { "floor" },
        unsupported = "drop"
    },
    capabilities = {
        {
            kind = "tool",
            action = "core:mine",
            target_tags = { "rock", "ore" },
            tier = 2,
            work_rate = 1.2,
            stamina_cost = 0.2,
            skill = "mining"
        }
    }
}

return item
```

### 3. JSON plus a behavior-only Luau script

Add `"script": "relative/path.lua"` to a `*.item.json` object. The JSON keeps
the complete declarative definition. The linked script supplies only
`api_version`, callbacks and an optional `ui` table. It must not return `id`,
`model`, capabilities or any other field that the JSON already owns; doing so
is an error rather than a merge.

The path is relative to `assets/data/items/`. The generator omits linked
behavior scripts from `item_scripts`, and the loader runs them in behavior
mode. One generic behavior script may be reused by several JSON items. Each
execution still gets a fresh sandboxed environment.

`assets/data/items/small/book_behavior.lua` is the shipped example:

```lua
return {
    api_version = 1,
    on_interact = function(context)
        return {
            title = "item.book.name",
            buttons = {
                { id = "read", label = "ui.read" }
            }
        }
    end
}
```

## Identity and common fields

| Field | Required | Meaning |
| --- | --- | --- |
| `api_version` | yes | Content API version. V1 is `1`. |
| `id` | yes | Stable namespaced key such as `core:iron_axe`. |
| `name` | yes | Localization key for the item name. |
| `stack_size` | no | Maximum grouping count, default 1. Stacking is not a slot count. |
| `mass_kg` | yes | Positive item mass in kilograms. |
| `carry_mode` | yes | `"inventory"` or `"two_handed"`. |
| `tags` | no | Stable lowercase tokens used by recipes, construction and queries. |
| `icon` | no | Explicit texture key or asset-relative PNG path. |
| `model` | yes | Required world model. |
| `hand_transform` | no | Local attachment transform for a held item. |
| `placeable` | yes | Required placement, collision and support data. |
| `equipment` | no | Anatomy sockets and compatibility. |
| `construction` | no | Optional. Its presence makes the item constructible. |
| `composite` | no | Optional multi-part assembly. |
| `capabilities` | no | Tool, station, storage, seat and other declarative abilities. |
| `recipes` | no | Cooking, crafting or station recipes. |
| `food` | no | Food tags, nutrition and hydration. |
| `ui` | no | Static declarative local panel. |

Use a namespaced key (`namespace:name`). `core:` is reserved for built-in
content. **Never rename or reuse a saved key.** A save stores stable item keys,
so removing a definition leaves an inert placeholder that preserves the saved
record, its inventory stack and its unknown state. The placeholder exposes no
capabilities and is not silently rewritten as air or deleted.

## Models, bounds and colliders

### Model file

| Field | Required | Meaning |
| --- | --- | --- |
| `path` | yes | Asset-relative `.glb`, `.gltf` or `.obj` path. |
| `skeleton` | no | Optional stable skeleton token. |
| `animation_set` | no | Optional stable animation-set token. |
| `light_probes` | no | One to eight local XYZ light sample positions within 32 m. |

Models are imported as Y-up metres after one explicit axis/unit conversion.
OBJ is static-only. External buffers and images must stay beneath `assets/`;
network references and escaping paths are rejected. The importer validates
accessors, rejects NaNs and invalid indices, and generates discrete
meshoptimizer LODs. Collision always uses the authored collider geometry, never
a render LOD.

The world and shadow passes use the same projected-error LOD selection. Models
at 64 projected pixels and above keep the authored LOD so thin parts remain
visible up close; models below 0.75 projected pixels are culled. Picking,
collision, support and actions always use authored data, so a far LOD never
removes collision or changes an outcome.

`model.light_probes` optionally lists one to eight local XYZ sample positions
within 32 m of the origin. One probe supplies uniform lighting; several blend
by inverse squared distance. Without authored probes, small meshes sample above
the top centre and larger meshes interpolate eight bounds-corner samples.

Static props do not allocate animation poses. A glTF skin and clips become
shared engine animation assets; see `docs/modding/animation.md` for the
animation workflow.

### The 16-tile local cap

The resolved local gameplay bounds must fit inside **16 × 16 × 16 tiles**.
This is a local-space cap, not a promise that a rotated world AABB covers only
2 × 2 × 2 chunks. Compute the world AABB at runtime.

### Bounds source

`placeable.bounds` is optional:

```json
"placeable": {
    "placement": "snapped",
    "bounds": { "min": [0, 0, 0], "max": [0.8, 0.6, 0.8] }
}
```

When present, explicit bounds override the model marker. They must still match
the model's `COLLIDER_BOUNDS` marker if one exists; a conflict is an authoring
error.

When omitted, the model must contain exactly one node named
**`COLLIDER_BOUNDS`**. It must be a real axis-aligned box mesh. Its transformed
mesh-local AABB becomes the item's gameplay bounds. The marker is never a
physical collider and never enters rendering, LODs, shadows or icon captures.
Missing, multiple or suffixed markers are errors. Do not scan visible vertices
to infer bounds.

The marker must enclose the selected collision, every support region and every
interaction point.

### Collider naming convention

Collider helper nodes stay as separate named mesh objects in the model. Names
are case-sensitive and must match exactly one of:

```text
COLLIDER_BOUNDS
COLLIDER_<name>
COLLIDER_FLOOR_<name>
COLLIDER_WALL_<name>
```

`<name>` is a non-empty case-sensitive token of ASCII letters, digits or
hyphens. It cannot contain an underscore. Any other `COLLIDER_*_*` form is
rejected.

- `COLLIDER_<name>` is a **physical collider**. The importer infers an oriented
  box when the vertices form a box, otherwise a convex hull. A cylinder becomes
  a rounded polygonal convex collider, not a rectangle. Concave geometry becomes
  its convex approximation; use several helper objects when needed.
- `COLLIDER_FLOOR_<name>` is a physical collider plus a `floor` support role.
  Its upward face supplies an item-support region. It still blocks characters
  and objects.
- `COLLIDER_WALL_<name>` is a physical collider plus a `wall` support role. Its
  vertical surfaces supply wall-support regions. It still blocks movement.

A floor or wall role without a sufficiently upward or vertical region is
rejected. A round table can use `COLLIDER_FLOOR_TOP` for its solid top and
support disk. A book simply requires `floor`; it can rest on terrain or on any
collider marked `floor`. There is no separate provider, table-top or bracket
schema.

Helper nodes never enter render meshes, render bounds, LODs, shadow casters or
icons.

### Collision field

Omit `collision` (or write `"collision": "model"`) to use the model's named
physical collider nodes. Omission auto-detects them. The model must resolve to
at least one physical collider for every item; a bounds marker alone is not
collision.

A manual array is an alternative, never merged with model colliders:

```json
"collision": [
    { "name": "body", "min": [0, 0, 0], "max": [0.8, 0.6, 0.8] },
    { "name": "top", "min": [0, 0.55, 0], "max": [0.8, 0.6, 0.8],
      "support": "floor" }
]
```

Manual entries are identity-transform boxes. `support` may be `"floor"` or
`"wall"`. Every manual part must lie inside the resolved bounds. A non-empty
array is required; an empty array is invalid content.

### Blender workflow

1. Model the item at real scale, Y up, metres.
2. Add a cube for `COLLIDER_BOUNDS` around the whole placeable volume. Do not
   join it into the visible mesh or hide it with an export filter that omits
   helper objects.
3. Add one or more separate cube (or other convex) meshes named
   `COLLIDER_<name>`, `COLLIDER_FLOOR_<name>` or `COLLIDER_WALL_<name>`.
4. Keep helper nodes in the exported glTF scene. Blender may export a helper
   as a sibling of the model root; the importer traverses every root in the
   active scene.
5. Use real boxes for box colliders. Use a cylinder or other convex mesh when
   the physical shape is round; do not rely on a rectangular approximation.
6. Do not include a second `COLLIDER_BOUNDS` marker or a trailing dot in a
   collider name.
7. Export one skin only if the item is animated, and export its clips in the
   same glTF (see the animation guide).

Snapped floor models should place the bottom of their bounds at local
`Y = 0`; the table, campfire and workbench follow that convention so the
placement anchor sits on the floor.

### Full solid cells

`full_cells` is a sparse list of local integer cells that the author certifies
as completely filled. Only these cells block sunlight, sky light and water; a
chair, book or lamp is partial even when its collider stops a character.

```json
"placeable": {
    "placement": "snapped",
    "full_cells": [ { "x": 0, "y": 0, "z": 0 } ]
}
```

Do not allocate a dense 16³ grid. A free-posed item contributes full cells only
when its final transform is grid-aligned within the documented epsilon;
otherwise its cells cannot certify a whole world tile and are ignored. Snapped
full-cell blockers are the normal case. Placement that would overwrite
existing liquid is rejected until an accounted displacement operation exists;
never delete water as a side effect.

## Placement modes and support

| `placement` | Pose |
| --- | --- |
| `"snapped"` | Integer tile anchor, quarter-turn yaw, optional half-tile X/Z lattice steps. |
| `"free"` | Double-precision position and arbitrary normalized quaternion. |

Both modes use metres and Y up. Free poses reject non-finite values and invalid
scales. Snapped quarter turns rotate collision, support and interaction data.

`support` lists the accepted kinds:

| Kind | Accepts |
| --- | --- |
| `"none"` | No support requirement; a genuinely floating/magical object. |
| `"floor"` | Terrain floor or an upward support region of a `floor` collider. |
| `"wall"` | A suitable terrain wall or a vertical support region of a `wall` collider. |
| `"ceiling"` | A suitable solid terrain cell or an active placed full cell above. |

An item may declare several kinds when it can use more than one. A wall lamp
declares `wall`; a ceiling light declares `ceiling`; a book or table declares
`floor`. Placement in unsupported air fails. A supporter cannot move while
dependents remain attached.

`unsupported` is what happens when support is lost:

- `"drop"` retires the placed record once and creates one loose item/drop.
- `"break"` retires it and produces only its declared remains, possibly
  nothing.

There is no `remain` result. A floating fixture declares `support = ["none"]`
from the outset.

`interaction_points` are local positions and radii used by native interaction
sessions; a station capability's `use_point` names one of them.

```json
"interaction_points": [
    { "id": "use", "position": [0, 0.65, 0], "radius": 1.2 }
]
```

## Capabilities, actions and recipes

`capabilities` describe what the item can do. NPC planning reads these native
records; it never calls Luau or inspects a model.

| `kind` | Main fields |
| --- | --- |
| `tool` | Required `action` and `target_tags`; `tier`, `work_rate`, `stamina_cost`, `skill`. |
| `station` | Required `action`; `recipes`, `use_point`. |
| `storage` | Storage roles and item slots. |
| `seat`, `rest`, `support_surface`, `light`, `heat`, `interaction` | Named roles, surfaces or action data. |

A tool example:

```json
"capabilities": [
    {
        "kind": "tool",
        "action": "core:chop",
        "target_tags": ["wood", "tree_wood"],
        "tier": 2,
        "work_rate": 1.0,
        "stamina_cost": 0.2,
        "skill": "woodcutting"
    }
]
```

A station capability names its action and recipe keys, and optionally the
interaction point used to open its panel:

```json
"capabilities": [
    {
        "kind": "station",
        "action": "core:cook",
        "recipes": ["core:campfire.cooked_berries"],
        "use_point": "use"
    }
]
```

Recipes are data:

```json
"recipes": [
    {
        "id": "core:campfire.cooked_berries",
        "action": "core:cook",
        "inputs": [
            { "item": "core:raw_berries", "count": 3, "role": "input" }
        ],
        "outputs": [
            { "item": "core:cooked_berries", "count": 1,
              "tags": ["food", "cooked"] }
        ],
        "work": 4.0,
        "skill": "cooking"
    }
]
```

Recipe ids are globally unique stable keys. Inputs may match an exact item key
or tags, but outputs must name an item key. `work` is the planned effort and
`skill` gates the actor. Cooking consumes the claimed inputs and creates the
outputs in one commit; a failure restores the item store snapshot so food is
never duplicated or lost.

The shared action service owns the native `mine`, `chop` and `cook` executors.
Mining and chopping use native block hardness and the tool's work rate and
tier; a rock rejects an axe-only rule and living wood rejects a pickaxe-only
rule. `actions.dat` persists progress, deadlines and claims. See the handoff
for the exact query and executor seams.

## Weight inventory and carrying

Inventory is **weight-based**, not slot-based. `stack_size` only limits
grouping; total carried mass cannot exceed the actor's capacity. A stack is
split or merged only when definition, unique properties and owner are
equivalent.

`carry_mode` selects how the item travels:

- `"inventory"` items enter an owned weight-limited inventory. Hand equipment
  can be worn in an anatomy socket instead.
- `"two_handed"` items occupy the actor's one bulky-cargo slot and both hands.
  The item stays one unique instance; it becomes a held model rather than a
  stack of goods.

Any item can use the cargo slot if the actor's effective capacity permits it.
A normal human baseline is about 57.5 kg and about 1.9 m of maximum extent
before condition modifiers; the exact values come from strength, body mass,
reach, grip, injuries, health, stamina, worn equipment, current load and any
ability override. A large workstation can therefore be impossible for an
ordinary actor and possible for a strength fixture. The failure result reports
the limiting requirement.

While carrying cargo:

- Movement speed and stamina/energy drain use actor, load and item modifiers.
- Both hands are blocked from tools, weapons, climbing and other two-handed
  actions.
- Dropping or placing releases the slot only after the world record commits.
- Death, incapacitation or interruption drops or safely releases the instance
  exactly once.

Pickup validates ownership, reservations, clearance, free hands, reach/grip,
current load, mass, dimensions and stamina before mutating the store. Cancel,
unload or failed placement must leave the item in exactly one valid location.

The shipped material items (`core:wood_log`, `core:stone`, `core:iron_ingot`)
demonstrate stackable weight inventory and feed the construction tags.

## Equipment sockets

Equipment is anatomy-driven, never a generic inventory slot index. A definition
declares accepted sockets, conflict groups, species and body layouts:

```json
"equipment": {
    "slots": ["hand_left", "hand_right"],
    "conflicts": ["main_hand"],
    "species": ["human", "wolf"],
    "body_layouts": ["humanoid"]
}
```

Slots come from the body layout:

- `humanoid`: head, face, neck, torso, back, waist, holster, shoulders, hands,
  wrists, legs and feet.
- `quadruped`: head, face, neck, back, waist, tail, legs and paws.
- `avian`: head, face, neck, back, tail, wings, legs and feet.
- `dragon`: head, face, neck, torso, back, tail, wings, legs and feet.

A species without the declared layout or socket rejects the item. Clothing can
conflict with other garments through shared conflict groups. Equipment and worn
mass count toward physical load. Cargo that occupies both hands blocks hand
equipment and tools.

## Construction

Construction is **opt-in**. An item that declares a `construction` block must
be built from a blueprint before its first instance exists. An item without
that block is an ordinary item that can be created directly, even when its
model is large. Model size never enables or requires construction; the author
decides. Tools such as the iron pickaxe and axe are ordinary items in the
shipped set, while the workbench opts into construction.

```json
"construction": {
    "footprint": { "x": 2.0, "z": 0.9 },
    "materials": [
        { "tags": ["wood"], "count": 10, "role": "frame" },
        { "tags": ["stone"], "count": 4, "role": "ballast" },
        { "tags": ["metal"], "count": 2, "role": "fittings" }
    ],
    "stages": [
        { "id": "frame", "work": 12.0, "skill": "carpentry",
          "tools": ["hammer"] },
        { "id": "fittings", "work": 6.0, "skill": "carpentry",
          "tools": ["hammer"] }
    ],
    "salvage": [
        { "tags": ["wood"], "count": 5, "role": "salvage" },
        { "tags": ["metal"], "count": 1, "role": "salvage" }
    ]
}
```

- `footprint` reserves local X/Z space for the blueprint.
- `materials` may use an exact `item` key or matching tags. Deliveries are
  consumed from a weight inventory and persisted.
- `stages` define work, skill and tool gates; `work` / `skills` / `tools` at
  the top level are shorthand for a single stage.
- `permissions` and deconstruction salvage are optional data.
- A blueprint reserves pose, support and footprint without collision, support
  surfaces or capabilities.
- Only the completed revision activates collision, supports, light, rendering
  and station capabilities.
- After completion the object is ordinary: a capable actor may lift it into
  cargo. Actors that fail the capacity check must deconstruct and rebuild it.
- Deconstruction validates the worker and emits exactly the declared salvage.
  Salvage that does not fit the destination inventory stays in the world.
- Direct initial placement from inventory or cargo is rejected for a
  constructible item.

The shipped `core:workbench` is the large constructed example: 150 kg,
two-handed, 2 m wide, with staged work and salvage.

## Composites

A composite is an optional assembly made of independently persistent,
collidable, removable and destructible parts. Add a `composite` block to the
anchor item; the anchor must be one of its own parts at zero offset and yaw.

```json
"composite": {
    "group": "core:campfire_kit_group",
    "parts": [
        { "id": "fire", "item": "core:campfire_kit", "anchor": true },
        { "id": "fuel", "item": "core:firewood_stack",
          "offset": [1, 0, 0] }
    ],
    "capabilities": [
        {
            "kind": "station",
            "action": "core:cook",
            "recipes": ["core:campfire.cooked_berries"],
            "requires": ["fuel"],
            "use_point": "use"
        }
    ]
}
```

- `group` is a stable group key.
- Each part names a normal item definition and a local `offset` in tiles plus
  an optional quarter-turn `yaw`.
- Snapped parts land on a half-tile lattice; free parts follow the anchor
  quaternion.
- Exactly one part is the anchor. Every part is placed, indexed, saved and
  removed as its own record.
- Group capabilities activate only while the parts named by `requires` are
  present. Omitting `requires` requires every `required` part.
- A placement commits all parts or none. Removing one part does not delete the
  rest; only capabilities whose requirements fail deactivate.
- Parts are validated independently for support and overlap, so they cannot
  rely on a sibling as support. Place an assembly on terrain or an existing
  supporter.
- Save data links parts to the anchor record, never to a load-order index.

The shipped `core:campfire_kit` pairs the fire pit with `core:firewood_stack`;
removing the fuel disables the group cooking capability while the fire pit
stays placed.

## Food, light and heat

`food` is ordinary item data, not a future NPC-only side table:

```json
"food": { "tags": ["food", "cooked", "fruit"],
          "nutrition": 6, "hydration": 0.05 }
```

`light` and `thermal` make placed or held emitters:

```json
"light": {
    "radius": 10,
    "falloff": 1.0,
    "intensity": 0.9,
    "color": [1, 0.82, 0.55]
},
"thermal": {
    "delta_c": 25,
    "radius": 4,
    "falloff": 1.5
}
```

Light radius is in metres/blocks, intensity is `(0, 1]`, and color components
are linear `[0, 1]`. A radius above 15 m uses the far-light path. Thermal
`delta_c` is a signed offset and supports fixed or thermostat (`target`)
modes. Placed emitters register as world light/thermal sources and update on
movement, removal and save/restore. Full solid cells additionally feed the sky
and fluid obstruction; partial items do not.

## Local UI and behavior events

A static UI is plain data:

```json
"ui": {
    "title": "item.book.name",
    "subtitle": "ui.book_subtitle",
    "controls": [
        { "type": "label", "text": "ui.book_blurb" },
        { "type": "separator" },
        { "type": "progress", "id": "read", "label": "ui.reading",
          "value": 0.4 },
        { "type": "item_slot", "id": "page", "item": "core:book",
          "count": 1 },
        { "type": "button", "id": "read_more", "label": "ui.read" }
    ]
}
```

The `buttons = {{ id, label }}` shorthand is also accepted. Control types are
`label`, `button`, `progress`, `item_slot` and `separator`. Buttons need a
stable `id`; item slots name an item key and count; progress is `0..1`.

V1 events are `on_placed`, `on_removed`, `on_interact` and `on_ui`. They run
only after native range, line-of-sight, permission and revision validation.
Callbacks receive bounded plain data and may return a declarative UI or a
request. Request shape:

```lua
return {
    kind = "action",          -- "action", "craft" or "storage_item"
    action = "core:cook",
    recipe = "core:campfire.cooked_berries",
    item = 0                  -- a unique instance id for storage_item
}
```

Context keys for interaction callbacks include `event`, `actor`, `placed`,
`item`, `definition`, `revision`, `point`, `ui_revision`, and for UI events
`control`, `value` and `event_data = { id, ui_revision, value }`. Requests may
not address another actor, placed item, definition or owner. A session accepts
only actions and recipes the item already declares and storage instances in
the supplied inventory. Native station and storage capabilities append recipe
inputs/outputs and item slots automatically.

Scripts cannot mutate the world directly, retain a widget, or commit after the
actor moves away or the station is removed. NPCs use the same actions without a
UI.

## Icons

An explicit `icon` always wins and bypasses generation. It may be an existing
texture key (such as `"items.raw_berries"`) or an asset-relative PNG path
(such as `"textures/items/raw_berries.png"`).

If `icon` is absent, the model's LOD0 is rendered on first inventory/UI use into
a small deterministic offscreen target and cached under `cache/item_icons/`.
The cache key covers the model and external dependencies by content, import
options, camera/resolution and pipeline version. A changed model, texture,
import option or icon pipeline regenerates the entry. Corrupt or partial
entries are ignored and rebuilt. Collider helpers and world lighting are
excluded.

To promote a liked generated icon, copy its PNG into
`assets/textures/items/`, set the item's explicit `icon`, and regenerate the
asset manifest. `cache/` is ignored by version control and never lives inside
`assets/` or a save.

## Luau rules

The V1 loader owns one sandboxed Luau state for built-in content. Each script
gets a fresh environment table. Only base, `table`, `string`, `math`, `bit32`
and `utf8` are available; `os`, `io`, `debug`, `buffer`, `vector`,
`coroutine`, `package`, FFI, unrestricted `require`, bytecode loading and
native modules are not exposed.

Language surface:

- Luau type annotations are accepted and erased at compile time.
- `//` performs floor division.
- Bit operations use `bit32`, for example `bit32.band(a, b)` and
  `bit32.bor(a, b)`.
- Luau does not provide Lua 5.4 features or native FFI access.

Execution is bounded by source/bytecode size, safepoints, wall-clock time,
memory, output and state size/depth. A script error or budget violation
disables that script with a diagnostic naming its asset path and item, without
crashing the process. Persisted script state is a bounded
nil/boolean/number/string/table data model with deterministic key ordering;
functions, userdata, coroutines and bytecode are not save data. Never expect
scripts to receive EnTT, Jolt, bgfx, filesystem or memory pointers.

## Save compatibility

- Saves store stable content keys and the item API version, never Luau
  registry references or definition load-order ids.
- Unique item and placed-object ids are 64-bit stable values. Inventories,
  cargo slots, equipment, owner/holder/reservation references, construction
  state, composite links and drops all survive reload.
- A removed or failed definition becomes an inert placeholder. Its saved
  record and inventory stack are preserved and expose no capability.
- Unknown saved content keys and unknown sections are preserved.
- Never rewrite an unknown item as air, and never delete an inventory stack
  because its script was removed.
- Item actions live in the shared `actions.dat` (`ACTN` v1) store; item
  reservations live in `items.dat`. A restored action whose claimed item is
  missing becomes interrupted rather than committing against another resource.
- Hot reloading a definition into a running save is not a runtime feature.

## Adding content without C++

To verify the content-only workflow:

1. Add one `.item.json` or `.lua` file under `assets/data/items/`.
2. Add its model, collider helpers and optional PNG under `assets/`.
3. Run `python3 generate_assets.py`.
4. Rebuild `app` so the copied assets are refreshed.
5. Launch a DEV_BUILD world, open the developer panel with **F3**, choose
   **Items**, and place, carry, drop and reload the new content.
6. Run the headless item tests:

```bash
ctest --test-dir build --output-on-failure -R 'game.items.item_registry'
```

The generated manifest should contain only the intended new entry and sorted
neighbors. Adding a recipe to an existing station definition also needs no
C++ change; adding a new action executor is engine work.

See the developer placement notes in
`docs/handoff/items.md#testing-item-placement-in-gameplay` for the in-game
palette, blueprint toggle and removal controls.

## Separate-folder mods are future work

V1 ships only built-in content beneath `assets/`. There is no `mods/`
directory, mod manifest, dependency resolver, enabled-mod list or external
content permission UI. The native API and stable-key boundary are designed to
accept such a host later, but do not add one by pointing the loader at an
untrusted folder: a separate host should use its own sandboxed state and
resource budgets.
