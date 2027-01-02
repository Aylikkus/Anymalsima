# Regional feature definitions

New namespaced features can add regional membership, change vegetation,
clear earlier memberships and supply ordered vegetation, ground-cover, soil
and flora effects. The shipped definitions control Beach, Coral Reef,
Permafrost, Desert Dunes, Clearing and Dense Forest on both maps, plus
Burned Area and Dead Zone on Torus. Their effects reproduce the native
regional blending, fertility, density, ash surface patches and pile bumps.
[Landform definitions](#landform-operations) control relief, dry
provinces, volcanoes, ravines, cliffs, glaciers, region-local compositions
and aquifer wetlands. Edit an existing
definition to change its placement, effects or materials. Duplicate keys
are rejected. The [water and climate operations](#aquifer-wetlands) cover
lakes, deltas, permanent ice and polar caps.

Regional rules run after baseline vegetation and before dry landmarks and
the aquifer survey. Dunes can suppress vegetation before forest tests.
Later hydrology can remove marine flags on dry depressions.

Rock and soil placement, including climate rules shared by ground cover,
plants and trees, accepts namespaced keys in `required_features` and
`forbidden_features`. Use `"base:dense_forest"` instead of a translated display name.
All required entries must be present and any forbidden match blocks the
placement. An absent namespaced key fails a requirement and passes an
exclusion. The creation screen shows the key for a feature without a label.

Format 6 worlds keep their own generation definitions. Changing or removing
a feature affects new worlds. Existing worlds recompile the saved rules,
including when generating an unexplored chunk. Feature operation suite 6
uses the saved catalog as the entire membership dictionary. Older operation snapshots are rejected
before loading or writing instead of silently regenerating differently. Keep
block, rock, soil, ground cover, flora and tree definitions in their original
ID order.
Changes to those dependencies can prevent loading. Restore the original
data if the loader reports a mismatch. Texture images and translations can
change independently.

## Identity and terrain roles

The namespaced `id` identifies the feature in rules, filters and saves.
Renaming an ID requires updating every reference to it. Reusing a shipped
ID gives a new definition no special behavior.

The optional `label` is a gettext message used by the region inspector.
Without a label the inspector shows the ID. Lower `display_order` values
come first (0 through 32767, default 32767), with ties sorted by ID.
Run `bash update_i18n.sh` to extract labels for translation.

Most regional features only need placement and effects. When a regional
feature also supplies one of the following terrain behaviors, give it the
corresponding top-level `terrain_role`. Each role accepts one owner.
A `landform` already supplies its operation and cannot also claim a role.

| Role | Used for |
| --- | --- |
| `dunes` | Dune relief, outcrop suppression, oasis eligibility and sandy preview |
| `reef` | Marine membership cleared when a depression dries |
| `frozen_ground` | Frozen ground landforms and exclusions |
| `forest_canopy` | Dense canopy decoration on the map |
| `sandy_coast` | Beach refinement on the map |

The engine implements these operations. You can change the owner, placement
and effects in JSON. A new algorithm still requires engine support.

## Regional placement

Each file contains one object. For example, this marks temperate or warm
plains one region from water on Torus.

```json
{
  "schema_version": 1,
  "id": "example:coast",
  "placement": [{
    "topology": "torus",
    "stage": "regional",
    "strategy": "per_region",
    "when": {"all": [
      {"field": "land", "in": ["plains"]},
      {"field": "water_distance", "eq": 1},
      {"field": "temperature_c", "gt": -5}
    ]}
  }]
}
```

Use a unique namespace and name separated by one colon, up to 128
characters total. Each part accepts lowercase ASCII letters, digits and
underscores. Supply one or two rules, at most one per topology
(`torus` or `sphere`). Each rule uses the `per_region`, `cell` or `site`
strategy described below. A complete definition can combine placement,
composite relief, effects, an alternate material and both icon orientations;
[the test-only example](../../tests/fixtures/features/test_only_mod.json)
does exactly that without touching C++ or adding an asset bit:

```json
{
  "schema_version": 1,
  "id": "mod:terraced_ash",
  "tags": ["vegetation", "disturbance"],
  "materials": {"ash": "blocks.sand"},
  "effects": [
    {"op": "region_weight", "priority": 4, "channel": "mod:terraced_ash",
     "fade": 30, "warp": 7, "salt": 20261230},
    {"op": "quality_cap", "priority": 4, "channel": "mod:terraced_ash",
     "cap": 35},
    {"op": "surface_patch", "priority": 4, "channel": "mod:terraced_ash",
     "role": "ash", "min_weight": 0.0,
     "noise": {"scale": 9, "salt": 77123, "weight": 0.7},
     "detail": {"salt": 88123, "weight": 0.3},
     "threshold": {"base": 0.0, "span": 0.0}}
  ],
  "landform": {"op": "local_relief", "layers": [
    {"op": "bench", "radius_m": 48, "salt": 401, "offset_m": -4,
     "core": 0.72, "warp": 0.16},
    {"op": "bowl", "radius_m": 28, "salt": 402, "min_depth_m": 10,
     "max_depth_m": 10, "rim_m": 4, "floor_fraction": 0.46,
     "rim_start": 0.58, "rim_end": 0.72}
  ]},
  "atlas": {
    "anchor": "region", "priority": 5, "layer": 1,
    "top_down": {"texture": "features.mod_top", "pivot": [0.25, 0.75],
                 "min_px": 6, "max_px": 24},
    "side": {"texture": "features.mod_side", "pivot": [0.5, 0.9],
             "min_px": 8, "max_px": 28}
  },
  "placement": [
    {"topology": "torus", "stage": "regional", "strategy": "per_region",
     "priority": 3, "when": {"all": [
       {"field": "land", "in": ["plains", "hills"]},
       {"field": "temperature_c", "gt": 0}]}},
    {"topology": "sphere", "stage": "regional", "strategy": "per_region",
     "priority": 3, "when": {"all": [
       {"field": "ocean", "eq": false},
       {"field": "land", "in": ["plains", "hills"]},
       {"field": "temperature_c", "gt": 0}]}}
  ]
}
```

The `regional` stage is the first barrier.
The `rare_vegetation` stage runs after `regional`, after crater fallback and
volcano exclusions, and is currently Torus only.
Each rule writes its own membership and defaults to local reads.
Add `"set_vegetation":"none"` alongside `when` to write vegetation on a match.
The value may be `none`, `grass`, `shrub`, `forest` or `rainforest`. Later
rules see the change. When any rule in a stage writes vegetation, every rule
in that stage that tests `vegetation` must run after all of those writers by
the stage priority/ID ordering; a forward vegetation read is rejected. A rule
may read and update vegetation itself. Omit the field to preserve vegetation.

## Footprint and halo bounds

A placement rule may declare the spatial extent reserved for its effects in
regions (128 tiles per side):

```json
"footprint": {"radius_regions": 1, "halo_regions": 1}
```

Both fields are optional integers and default to `0`. `radius_regions` is the
half-extent of the footprint around its owner and may be 0 through 10 (at most
a 21×21-region area). `halo_regions` is the extra neighbourhood read around
that footprint and may be 0 through 2 (at most a 5×5-region halo, matching the
captured terrain neighborhood). The compiler rejects values outside those
limits before narrowing them. `per_region` still places one region at a time.
`cell` and `site` use the footprint for candidate reservations and member
writes.

## Spatial placement

`cell` and `site` select candidates before writing their members. They accept
an optional `shape` (`square` by default or `disc`), `write` (`members` by
default or `owner`), `fallback` (`none` by default or `lowest_roll`), and the
optional `exclude_if` and `remove_when` conditions described below. These
fields are rejected on `per_region`.

```json
{
  "strategy": "cell",
  "cell_regions": 4,
  "footprint": {"radius_regions": 1, "halo_regions": 1},
  "when": {"all": [{"field": "land", "in": ["plains"]}]},
  "roll": {"distribution": "uniform", "salt": 12345, "lt": 0.05},
  "shape": "disc",
  "write": "members",
  "fallback": "lowest_roll",
  "exclude_if": {"field": "flow_strength", "gt": 0}
}
```

`cell` requires `cell_regions` from 1 through 64. The canonical map is
partitioned into cells of that size, clipped at the right and bottom edges,
and each cell accepts at most one candidate whose footprint is available.
Lower rolls win inside a cell; exact ties prefer the lower canonical row
(z then x). Without `roll`, the first eligible candidate in canonical scan
order wins. `site` omits `cell_regions` and scans every canonical region in
row order, accepting each eligible candidate whose footprint does not overlap
a previously accepted candidate of the same rule.

`footprint.radius_regions` is the square or disc half-extent around a
candidate owner. Footprint offsets use the signed topology images, including
wrapping and Sphere rotations, and candidate cells still clip at the canonical
map bounds. A full footprint is reserved even with `"write":"owner"`, which
writes only the owner's membership while `members` writes every footprint
region.

`roll` applies to the candidate owner. A candidate passes when its hash is
strictly below `lt`. With `"fallback":"lowest_roll"`, if no candidate passes
anywhere, the lowest eligible roll still writes; `fallback` requires `roll`.
`exclude_if` is evaluated on every image of the candidate's footprint; if any
image matches, the candidate is rejected. `remove_when` runs after all rules
in the stage complete. All removals evaluate against the same completed
memberships before any are cleared, remove only this rule's membership, and
leave vegetation and earlier clears unchanged. A `remove_when` condition may
refer to another feature written earlier or later in the same stage.
`exclude_if` follows the normal ordering rules and may read an earlier rule's
membership. Both conditions use the declared halo for neighbor tests.

## Conditions

A `when` can be one test or a tree of `all`, `any` and `not`. Each group
takes 1–32 children, except `not` which takes one object. Use at most
128 nodes. For example, this selects low ground near flowing water.
Set `footprint.halo_regions` to at least 1.

```json
{"all":[
  {"field":"elevation_m","gte":-4,"lt":2},
  {"any":[
    {"field":"flow_strength","gt":0},
    {"neighbor":{"dx":-1,"dz":0,"when":{"not":{"field":"flow","eq":"none"}}}}
  ]}
]}
```

Numeric tests take `eq`, a lower bound (`gt` or `gte`), an upper bound
(`lt` or `lte`), or both bounds. Use signed 32-bit integers for
`elevation_m` relative to sea level and nonnegative integers for
`water_distance` in regions. Other fields use single precision.
Use `temperature_c` in degrees Celsius, `humidity` and `height` in [0, 1],
and `flow_strength` for the river generator's strength value.

Use `eq` for one name or `in` for a nonempty list of distinct names.

- `land` accepts deep_water, water, shore, plains, hills, mountains, peak or depression.
- `biome` accepts polar, tundra, temperate, subtropical, tropical or scorching.
- `crust` accepts continental, oceanic or transitional.
- `vegetation` accepts none, grass, shrub, forest or rainforest.
- `flow` accepts none, nw, n, ne, e, se, s, sw or w.

Use boolean `eq` for the Sphere-only `ocean` mask. Use string `eq` for
`feature` (a namespaced key) or `tag` (any matching membership). All
participating writers must precede the reader. A neighbor uses a nonzero
signed region offset within the declared halo. Its fields come from the
start of the stage, including vegetation. Membership reads there require
an earlier stage. Sphere folds rotate flow into the reader's frame.
Neighbors cannot nest.

Unknown fields and duplicate keys are errors. Diagnostics identify the
file, ID when available and field path. Array indices start at zero.

## Ordering and dependencies

Stages run in fixed order: `regional`, then `rare_vegetation`. Within one
stage the optional rule field `priority` is an integer from −32768 through
32767 (default 0). Lower values run first, with ties broken by ascending
feature ID text. To require an earlier membership on the same region, add
`"requires_feature": "example:coast"` alongside `when`. The referenced rule
must exist on that topology and precede this one (an earlier stage, or an
earlier rule in the same stage). Use `excludes_feature` instead to require
absence. These two shorthand fields are mutually exclusive. Missing writers, forward
reads and cycles fail compilation. Omit the field for an independent rule.

A later rule can clear earlier features on a match with an ordered array:

```json
"clears_features": ["example:dense", "example:sparse"]
```

Supply 1 to 8 unique keys. Every target must have a placement rule on the same
topology in a strictly earlier stage, and a rule cannot clear itself. A rule
may read and clear the same earlier feature. Another rule in the clearing
stage may not read that feature because the result would depend on same-stage
ordering. The clearing rule's own membership still follows its eligibility.
This is how the rare vegetation pass removes dense forest from burned or dead
regions.

## Seeded rolls

Add an optional `roll` alongside `when` for an independent uniform hash roll:

```json
"roll": {"distribution": "uniform", "salt": 1112887886, "lt": 0.005}
```

`distribution` must be `uniform`. `salt` is an explicit unsigned 32-bit
integer; the roll hashes the region coordinate with the feature seed XOR the
salt, so moving a file or renaming an ID never changes it. `lt` is a strict
probability threshold in (0, 1]. A region matches only when the hash is
strictly below it. A rule may combine `roll` with conditions, noise or a
membership read; all must match. The roll is stateless, so rule order does
not change the result.

[Burned areas](../../assets/data/features/vegetation/burned_area.json) and
[dead zones](../../assets/data/features/vegetation/dead_zone.json) use this
stage and roll with their original salts. Both clear dense forest.

## Tags

Add an optional top-level `tags` array with 1 to 16 unique identifiers.
Each tag is lowercase ASCII, starts with a letter, and contains at most 32
letters, digits or underscores:

```json
"tags": ["vegetation", "disturbance"]
```

Tags compile into immutable catalog queries for consumers that group features
by role, such as vegetation modifiers or water exclusion. On both maps,
`standing_water` marks a feature as wet for cliff and salt-pan exclusion.
It creates no liquid. Duplicate or malformed tags are errors. The shipped
definitions tag burned and dead regions with `disturbance`, dense forest,
clearing and the rare vegetation features with `vegetation`, and marine
features with `water`.

## Shared noise

Declare 1 to 16 fields in the optional top-level `noise_fields` array.
Field IDs follow the feature naming rules and must be unique across files.
Any placement can reference a field for its topology, even from another file.

```json
"noise_fields": [
  {"id":"example:patches", "sampler":"tileable_fbm", "scale_regions":80},
  {"id":"example:detail", "sampler":"tileable_value",
   "scale_regions":17, "seed_salt":305419896},
  {"id":"example:globe", "sampler":"sphere_fbm", "frequency":11.5},
  {"id":"example:globe_detail", "sampler":"sphere_value",
   "frequency":23.25, "seed_salt":305419896}
]
```

Torus samplers (`tileable_fbm` and single-octave `tileable_value`) use a scale
in regions; the fBm accepts a single-precision scale from 1 to 1,000,000 and
the value sampler an integer scale in the same range. Optional
`"seed_offset":{"x":13.37,"z":7.91}` multiplies the signed feature seed by
each coefficient before adding it to the respective coordinate and dividing
by the scale. Both coefficients default to zero and must lie between
−1,000,000 and 1,000,000. Sphere samplers (`sphere_fbm` and single-octave
`sphere_value`) sample the region centre direction at a double-precision
frequency from 0.000001 to 1,000,000. `sphere_fbm` sums five octaves;
`sphere_value` evaluates one octave of the same 3D value noise.

Any field accepts an optional `"seed_salt"` unsigned 32-bit integer (default
0), XORed with the feature seed before sampling. This is how a rule selects a
specific native noise field with the original salt instead of deriving one
from names or file order.

Add an optional condition alongside `when`, for example
`"noise":{"id":"example:globe","precision":"float","gt":0.6,"lt":0.7}`.
Limits are strict fractions in [0, 1]. Supply `gt` and optionally `lt`.
An empty interval is invalid. Set `precision` to `float` for single-precision
limits or, on sphere only, `double`. The sphere sample stays double in
either case.

[Desert dunes](../../assets/data/features/regional/desert_dunes.json)
declares `base:sphere_climate`. Both dunes and
[clearings](../../assets/data/features/regional/clearing.json) sample it,
with different threshold precision. Keep the declaration if you remove
the dune rules, or move it to another feature file. On Torus the two
features have separate fields.
[Dense forest](../../assets/data/features/regional/dense_forest.json)
excludes clearings on both maps.

## Feature effects

The optional top-level `effects` array holds ordered operations for a
feature. Each operation has an `op` name, an optional `priority` integer
(-32768 through 32767, default 0) and an optional namespaced `channel`
(default: the owning feature ID). Lower priorities run first; ties use the
feature ID text and then the authored array order. Operations from different
features may reference a channel declared by one shared `region_weight`.
A definition may have up to 32 operations and the catalog up to 32 weight
channels and 8 surface patches. Unknown fields, duplicate weight channels,
missing channels, non-finite values and out-of-range parameters are errors.

`region_weight` turns the feature's regional membership into the smooth local
weight used by the other operations:

```json
{"op":"region_weight","fade":40,"warp":11,"salt":1454578289}
```

`fade` is the border blend half-width in tiles (positive, stored as a float),
`warp` is the noise amplitude in tiles (nonnegative, stored as a float) and
`salt` is an explicit unsigned 32-bit integer. Each channel is sampled from
the 3x3 region neighbourhood and the shared tileable column noise, so it
blends across region borders instead of stepping at them.

The remaining operations consume one channel and apply only while its weight
is positive:

- `quality_floor` (`floor`, `fraction`, optional `ceiling`) raises soil
  quality toward `floor + round(quality * fraction)`, capped at `ceiling`
  (default 100).
- `quality_cap` (`cap`) lowers quality toward `min(quality, cap)`.
- `quality_sparse` (`salt`, `survivor_gt`, optional `divisor` default 2,
  optional `minimum` default 1) collapses quality to zero except for an
  independent per-tile draw strictly above `survivor_gt`, which keeps
  `max(minimum, quality / divisor)`.
- `tree_density` and `cover_density` (`value`) multiply tree or ground-cover
  density by `1 + (value - 1) * weight`. `flora_density` (`woody`,
  `herbaceous`) does the same with a separate value for large/woody and small
  plants. The final multipliers are clamped to 0..4 for trees and flora and
  0..2 for cover.
- `surface_patch` replaces the exposed topsoil material and can raise one
  block of pile height. It selects a material with exactly one of `role` (a
  role bound in this feature's `materials`) or `block`; the block must be an
  inert opaque Terrain Soil or a rock-tagged Terrain Rock. `min_weight` is in
  `[0, 1)`. `noise` (`scale` in metres, `salt`, `weight`) and `detail`
  (`salt`, `weight`) combine a shared column field with an independent
  per-tile hash roll; weights are fractions in `[0, 1]` summing to at most 1.
  `threshold` (`base`, `span` in `[0, 1]`) gives
  `base - span * clamp((weight - min_weight) / (1 - min_weight), 0, 1)`.
  Optional `bump` (`scale`, `salt`, `gt`) raises a matching column by one
  block when the pile field is strictly above `gt` (the bump roll keeps the
  original Torus lattice for compatibility). Patches apply only on dry,
  non-salt ground outside floor columns; their noise weights remain double
  precision.

For example, the shipped clearing uses a flat cap and woody suppression:

```json
"effects": [
  {"op":"region_weight","priority":1,"channel":"base:clearing",
   "fade":38,"warp":10,"salt":748572435},
  {"op":"quality_cap","priority":1,"channel":"base:clearing","cap":50},
  {"op":"tree_density","priority":1,"channel":"base:clearing","value":0.10},
  {"op":"flora_density","priority":1,"channel":"base:clearing",
   "woody":0.18,"herbaceous":1.0}
]
```

Effect and material definitions are captured in the world generation
snapshot. A change affects new worlds only; existing worlds keep the saved
operations.

## Material roles

A feature can bind reusable material slots with a top-level `materials`
object. Keys are role names and values are block keys from the loaded block
registry. For example, burned areas bind their ash surface to `blocks.ash`,
and permafrost binds its frozen layer:

```json
"materials": {"ash": "blocks.ash"}
```

Allowed feature roles are `ash`, `basalt`, `volcanic_vent`, `salt_crust`,
`permafrost` and `glacier`. Bindings are resolved once with the block and
material registries during catalog load. Capabilities are checked before
publication:

- `ash` needs an inert opaque Terrain Soil block.
- `basalt`, `salt_crust` and `permafrost` need an inert opaque Terrain Rock
  block tagged `rock`. Inert means no living wood, flammable flag, thermal or
  light emission, or ice strength.
- `glacier` needs an opaque Terrain Rock block with `ice_strength` and no
  thermal/light emission or living/flammable flags.
- `volcanic_vent` needs an opaque Terrain Rock block carrying an active thermal
  emission and no light, ice strength or living/flammable flags.

Inert roles reject heat or light sources so selecting a new visual block cannot
silently create a thermal source; the vent role is the explicit thermal
contract. A selected block's material must exist. Unknown blocks, missing
materials and incompatible capabilities fail with the file, ID, role path and
reason.

Shared world roles live in a separate world material definition,
`assets/data/features/materials/world_materials.json`:

```json
{
  "schema_version": 1,
  "kind": "world_materials",
  "id": "base:world_materials",
  "materials": {
    "frozen_water": "blocks.ice",
    "snow_deposit": "blocks.snow"
  }
}
```

Both `frozen_water` (opaque ice with `ice_strength`) and `snow_deposit` (inert
opaque terrain solid) are required. The manifest must contain exactly one
`world_materials` definition; feature files omit `kind` or use
`"kind":"feature"`.

Bindings resolve once against the loaded block and material registries when
the catalog is built. Generation, chunk filling, distant terrain/LOD,
collision, edit baselines, snow cover and surface ice use the resolved roles:
`ash` for surface patches, `basalt` for lava cooling and volcano rock,
`volcanic_vent` for the crater vent tile (its block must carry the thermal
emission contract), `salt_crust` and `permafrost` for landmark layers,
`glacier` for glacier columns, and the shared `frozen_water`/`snow_deposit`
roles for frozen surfaces, weather snow and snow caps. Inert roles cannot
select a thermal or light source, so changing a visual layer never creates a
heat source. The Volcano, Salt Flats and Glacier files under
`assets/data/features/landforms/` bind roles alongside their landform
operations. A material-only file by itself does not select sites.

## Soil effects

The optional top-level `soil_effects` array binds inert mineral layers. For
example, the following combination uses two existing blocks.

```json
"soil_effects": [
  {"op": "replace_substrate", "block": "blocks.basalt", "weight_gt": 0.35},
  {"op": "replace_dry_surface", "block": "blocks.salt_crust", "weight_gt": 0.5}
]
```

Each operation may appear once per topology. The array runs in the order
written. By default an effect applies wherever the feature is placed.
An optional `topology` field limits it to `torus` or `sphere`, which must
also have a placement rule. For example, permafrost has a regional label
on both maps but replaces the substrate only on Torus.
The landmark weight must strictly exceed `weight_gt`, a double-precision
fraction from 0 inclusive to 1 exclusive. The fields `op`, `weight_gt` and
exactly one of `block` or `role` are required. `role` names a material slot
bound by the same feature, for example
`{"op":"replace_substrate","role":"permafrost","weight_gt":0.35}`. A direct
`block` is also accepted.

- `replace_substrate` preserves the surface layer and replaces the layers
  below it. A single layer thicker than one metre splits after one metre.
- `replace_dry_surface` replaces the first layer on exposed ground and
  clears its topsoil flag. Submerged ground keeps its original surface.
- `replace_surface` replaces the first layer on exposed or submerged ground
  and clears its topsoil flag.

`replace_dry_surface` and `replace_surface` both write the surface layer, so
overlapping topologies may not use both. Operations scoped to disjoint
topologies do not overlap. `replace_substrate` writes only the layers below
and may be combined with either surface operation; operations still run in
array order.

Choose a registered Terrain Rock block tagged `rock` with a known material
and opacity 15. Living wood, flammable blocks, emitters of light or heat,
and blocks with ice strength are incompatible. These effects do not create
thermal sources or simulate freezing. See [permafrost](../../assets/data/features/regional/permafrost.json)
and [salt flats](../../assets/data/features/landforms/salt_flats.json).
The compiled operations run in array order after soil clipping and before
ground cover, using the owning landmark's weight; surface patch operations
replace exposed topsoil and apply their pile bumps through the shared height
field.

## Loading a definition

Save the object under `assets/data/features/<family>/<name>.json`. The
family folder organizes files and has no effect on priority. Keep the one
world material definition under `assets/data/features/materials/`. See
[the shipped beach rules](../../assets/data/features/regional/beach.json)
for both topologies. The sphere rule excludes ocean regions because the
sphere generator exits the regional pass early there. Definitions with only
`materials`, `effects` or `soil_effects` may omit `placement`; they bind
data for another pass. Landform operations whose membership comes from their
own fixed profile (for example `basin`, `cone` or `mosaic`) may also omit
placement; `frozen_cover` definitions must supply placement. A definition
with no placement, landform or bound data is rejected.

After adding, moving or deleting files, run `python3 generate_assets.py`
from the repository root with the built shader compiler available. It
recompiles shaders and refreshes `assets/definitions.json`; check the
`features` group there, including block file ordering, then rebuild the app
to refresh its copied assets. Directory copying does not delete stale files,
so check for obsolete copies after renames or deletions. Keep at least one
definition in the group and the one world material file under
`assets/data/features/materials/`.

## Validation and diagnostics

The loader parses every file, checks schema version, unknown and duplicate
keys, numeric ranges and types before narrowing, then resolves references
between files, topology support, stage ordering, noise fields, tags, material
roles and landform ownership. A definition is never partially published. Every
diagnostic names the file, stable ID when available, JSON field path and
reason. For example,
`shore.json [example:coast] $.placement[0].requires_feature: unknown feature example:bay`
means the first rule reads an ID missing from the manifest's definitions.
Check spelling and regenerate the manifest after adding the missing file.
Unknown fields, duplicate JSON keys, non-finite numbers, out-of-range
integers, illegal forward feature reads, dependency cycles, unknown blocks or
materials and incompatible block capabilities are all rejected rather than
silently ignored.

If a feature file is missing or fails validation, Generate displays the
loading error. Load World remains available for worlds whose saved rules and
required dependencies are intact. Fix the source and manifest, rebuild and
restart to enable creation again.

## Saves and content changes

Format 6 worlds snapshot their resolved generation definitions at creation.
The snapshot stores normalized schema-1 definitions (including explicit
defaults, operation versions, salts and material-role bindings) plus ordered
dependency fingerprints for blocks, rocks, soils, ground covers, flora and
trees. The current feature operation suite is 4. Feature memberships use the
stable key dictionary (`FSET` v1, `RGNS` v4) and sparse instance data uses
`FINS` v1; pointers, native layouts and
process-specific IDs never enter the file. New worlds always create a
snapshot. Loading recompiles that saved snapshot, including for unexplored
chunks, so changing or removing an installed feature file affects new worlds
only. A saved world with a complete snapshot and intact dependencies remains
loadable after a feature file is removed or reordered.

If an operation version, topology/projection, required dependency fingerprint
or category binding cannot be restored exactly, loading stops before any
write with an actionable compatibility diagnostic and leaves the original
save intact. Older operation suites and unsupported save layouts are rejected
explicitly instead of being silently regenerated with different rules.
Texture images, atlas metadata, translations and UI styling are cosmetic and
are excluded from the generation snapshot: swapping artwork changes new
previews without changing terrain or saved map bytes, and a missing cosmetic
asset falls back to no icon (or the readable key) instead of invalidating
terrain. The saved definition includes its label and display order.

## Atlas icons

Every feature may declare an optional top-level `atlas` object with one or
both map presentations. Icons are cosmetic: they never alter placement,
terrain, saved memberships or dependency fingerprints, and adding a symbol
does not change the surface palette, ice cracks, wetland decoration,
refinement or symbol suppression. Base definitions without an `atlas` object
have no icon.

```json
"atlas": {
  "anchor": "owner",
  "priority": 20,
  "layer": 0,
  "top_down": {
    "texture": "features.frozen_crater_top",
    "pivot": [0.5, 0.5],
    "min_px": 6,
    "max_px": 30
  },
  "side": {
    "style": "mountain_profile",
    "pivot": [0.5, 0.66],
    "min_px": 11,
    "max_px": 30
  }
}
```

`top_down` draws overhead and on the planet composition; `side` draws the
illustrated regional/profile map. Omitted views draw nothing there and never
substitute the other orientation. At least one view is required.

- `anchor` is `owner` (default) or `region`. `owner` uses the real generated
  owner where one exists: volcano summit (`peakY`), three-by-three cliff cell,
  badlands or salt-flat cluster, or glacier site. Features without a typed
  owner anchor at the canonical region centre. `region` always uses the
  canonical region centre. A multi-region feature or attribute of one owner
  contributes one mark per canonical instance.
- `priority` and `layer` are signed 16-bit integers (default 0). Marks sort by
  ascending `layer`, descending `priority`, descending relief peak, ascending
  world X and Z, ascending stable feature key, then ascending owner key.
  Earlier marks claim occupied pixels. Base volcano icons therefore keep
  descending peak then ascending X/Z order.
- `pivot` is an array of two finite normalized coordinates from the upper
  left (`0..1`, default `[0.5, 0.5]`). For textures it is the point in the
  image placed on the world anchor. Procedural styles keep their intrinsic
  anchor (caldera `[0.5, 0.5]`, mountain profile `[0.5, 0.66]`); another pivot
  shifts the art relative to the anchor.
- `min_px` and `max_px` are required integers from 1 through 256 with
  `min_px <= max_px`. They clamp the projected icon width in pixels. Texture
  icons preserve the source image's aspect ratio; procedural side profiles
  also use the owner relief in metres.

A view has exactly one source. `texture` names a PNG key from
`assets/definitions.json` (place transparent images under
`assets/textures/features/`; the manifest key drops the `textures.` prefix,
for example `features.my_icon`). Textures are decoded once from the manifest,
limited to 512 pixels per side, copied into immutable catalog-owned RGBA
pixels and sampled without disk or GPU access per symbol. `style` selects a
reusable procedural operation:

- `caldera` is a `top_down`-only overhead caldera with the existing palette,
  snow patch, dimensions, occlusion and planetary-zoom sizing.
- `mountain_profile` is a `side`-only illustrated mountain profile with the
  existing palette, snowline, dimensions and base-footprint rule. In the
  non-illustrated side pass it keeps the existing simple ridge silhouette.

The shipped [volcano definition](../../assets/data/features/landforms/volcano.json)
selects both procedural styles. Any feature ID can select either style or a
texture.

Catalog validation rejects unknown fields, duplicate keys, missing views,
both or neither source, wrong orientation styles, malformed texture keys,
pivots outside `[0,1]`, unordered or out-of-range widths, unknown or
oversized textures and truncated pixels, with the file, stable ID and field
path. `assets/definitions.json` must list every new texture: run
`python3 generate_assets.py` after adding or moving one, then rebuild the app
to refresh copied assets.

Atlas metadata and pixels are deliberately outside the canonical generation
snapshot (`FGEN`). Changing or removing an icon affects new previews only;
existing worlds keep their saved placement and terrain rules. Loading a save
uses the currently installed presentation catalog when available and falls
back to no icon when a cosmetic asset or feature presentation is missing, so
a missing icon never invalidates usable terrain.

## Landform operations

**Global exclusion rule.** Distinct terrain landforms never spawn on one
another or intersect. Every terrain landform instance is mapped to its real
surface footprint, including seam-aware Torus/Sphere images and conservative
bounds for noise-warped provinces. Instances are admitted in this fixed order:
badlands, salt flats, plateau, crater, volcano, region-local compositions,
oasis, swamp, marsh, ravine, cliff, glacier. A later instance whose footprint
touches an admitted one, or that would share a flagged region with it, is
removed as a whole: every member region of a rejected cluster or ravine is
cleared and its shared salt level is reset. A `local_relief` composition is
cleared from any region whose local footprint intersects an admitted landform
(or another local composition in the same region). The bounded pocket and
wetland operations are part of this rule because they carve terrain. Large
hydrology and climate covers (lake basins, deltas, polar caps, ice sheets and
sea ice) keep their existing water and climate rules and are outside this
terrain-footprint list.

Most landforms supply their own placement. Copy a
[shipped definition](../../assets/data/features/landforms/) and retain all
fields. Each operation has one owner across both shapes. Replace its file to
use a different namespaced ID. Two definitions cannot claim the same
operation. Its regional membership also drives the existing terrain, habitat
and map consumers. The operation runs at its fixed generation stage. You
can add tags, materials and ordered effects. Salts are unsigned 32-bit
integers. Chances are fractions from zero to one.

- `bench` selects hills strictly between two normalized height limits.
  Radius is 0.61–1.5 regions, rise is 0–6 metres, core is at most 90% of
  the radius and the edge warp factor is at most 0.25.
- `bowl` selects plains and hills. Radius is 0.1–1.5 regions, depth is
  1–16 metres and rim height is 0–4 metres. Floor, rim start and rim end
  are increasing fractions below one. Higher `priority` wins where
  candidates overlap (−32768 to 32767). At equal priority a bowl wins a
  same-site tie and distinct sites use the lower canonical key. With `fallback`
  enabled, the lowest eligible original roll supplies a missing bowl even
  when chance is zero. Molten pools belong to volcanic summits.

The `pan` and `dome` operations use five and twenty region cells. The
humidity cutoffs are strict fractions. A pan needs a warmer centre than
`temperature_gt_c`. Its level is the cell minimum minus `drop_m` (0–16),
clamped to at least one metre. Torus uses regional heights and Sphere
samples the underlying terrain. Torus depressions roll separately.
The shipped depression chance preserves the exact double value of three
times 0.05.
The dome half axes span 3–10 regions, clipped at sphere edges. Lift is
0–30 metres. Ribs and erosion are amplitudes up to 3.2 and 4.8 metres.
Shore fade spans 0.1–7 regions. Edge fade is a radius fraction from 0.05
to 1. Warp is capped at 0.06 for pans and 0.14 for domes.

A `cone` uses a six-region province roll and separate strict greater-than
thresholds inside and outside active provinces. Torus consumes its ordered
random stream. Sphere hashes the canonical site with `site_salt`. Radius
is 32–190 tiles and the vent radius is 2–8. Low, medium and high rises
stay within 45–75, 130–190 and 240–320 metres. Overlap takes the higher
surface. Flank power is 2.2–6. The summit depth fraction (0.01–0.3) gives
a bowl 8–26 metres deep. Lava is 1–7 metres deep, with `fill_bowl`
extending it beyond the vent. Turning off `vent_heat` omits the thermal
vent block. Lava retains its own heat. Supply basalt and volcanic vent
material roles. `basalt_fraction` is the relative rise above which bare
rock replaces flank soil.

A `strip` selects one directed downhill layout per six-region cell.
Choose 2–5 members, a minimum end-to-end drop of 1–256 metres and a depth
of 1–20 metres. `prefer_plains` gives plains outlets first choice. The
choice salt selects among eligible layouts. Bend, floor half-width and
wall width each add a seeded fraction of the corresponding span in tiles.
Their maxima are 26, 5 and 7 tiles respectively. The selector is stored on
every member, including in clipped Sphere cells.

A `ridge` rolls once per clipped 3×3 cell. `exclude_snowfields` adds ice
sheets and glaciers to cell conflicts. Wet cells are rejected after the
water survey. Jitter and half-length are in regions. Width is a fraction
of the smaller cell dimension. The taper exponent also controls the LOD
intersection test. Rise is capped at 24–256 metres. The underside starts
lifting at `overhang_start` along the ridge. Zero clearance gives a solid
ridge and the maximum clearance fraction is 0.93.

An `ice_mass` needs a glacier material. It selects sites strictly below
`temperature_lt_c`. Coast, sea and land use the same roll. Inland relief
adds up to `relief_bonus` over `relief_m` metres of elevation change.
Extent is 32–192 tiles and rise is 5–30 metres. Mound and pointed crest
rolls are independent, with pointed crests restricted to rises of at least
10 metres. `ground_to_sea` fills offshore columns from the bed up to sea
level before adding the rise. Dry depressions always start at the bed.

### Region-local composition

A `local_relief` definition needs a new key and placement rules, and may
declare up to eight ordered layers. Each layer is a `bench` or `bowl` with an
explicit `radius_m` from 12 to 56 metres and an unsigned 32-bit `salt`. The
radius stays below half a region, so placement and membership belong to the
enclosing feature and no compatibility slot or extra halo is needed. On
Sphere the tile is canonicalized before measuring from its region centre.
The catalog accepts at most 32 such profiles.

- A local `bench` uses `offset_m` from −32 to 0, `core` up to 0.9 and `warp`
  up to 0.25. It blends toward the owning region's land height plus the
  offset and a small noise detail.
- A local `bowl` uses `min_depth_m` and `max_depth_m` from 1 to 16 with the
  minimum no greater than the maximum, `rim_m` from 0 to 4, and increasing
  fractions below one for `floor_fraction`, `rim_start` and `rim_end`.

Layers run top to bottom in a continuous profile. Each blend is clamped
between zero and the greater of the current terrain and the owning region's
land height, so local compositions cannot widen conservative height bounds.
[Test fixtures](../../tests/fixtures/features/) compose a bench with a bowl
and reuse the bowl under a new namespace without adding a native feature
case. These files live outside `assets/` and are loaded directly by tests.

### Aquifer wetlands

Copy the [water definitions](../../assets/data/features/water/) with all
fields intact. Both shapes survey the upper 20 metres. Saturation and
humidity use strict float comparisons. A dune above the pocket threshold
gets one roll, even if a mosaic would also qualify. A failed pocket roll
leaves the dune dry.

- `pocket` uses `salt` and `chance` for selection. Radius spans 1–10 metres,
  depth spans 1–9 metres, and `bank_m` extends 0–11 metres past the noisy
  pond edge. Keep each minimum at or below its maximum. The local spill
  rim determines the waterline. With `lake_bank` enabled, a real lake in
  the dunes also gets a bank without digging a second pond.
- `mosaic` has one `core` and one `fringe` slot. The core gets first choice.
  Both require province strength at least `strength_min` (0.01–1) and
  strictly above `strength_gt`. Use −1 for an unrestricted lower humidity
  or strength test. A pool needs noise above `pool_gt` plus `edge_penalty`
  times the missing province strength. Both parameters are fractions.
  Depth increases from one metre to `max_depth_m` (1–5 in the core, 1 in
  the fringe). Torus uses the owner's seed for the mosaic. Sphere shares
  one continuous field across owners. Editing a shallow pool still hands
  it to local flow.

### Basins and distributaries

The `basin` operation labels non-sea regions with at least `coverage_min`
surveyed lake tiles (1–16384). The preview still uses half a region.
`keep_sphere_pocket` preserves an existing aquifer pond during Sphere
replay. On dry land, temperatures at or above `desert_temperature_gte_c`
(−100 to 100) and humidity below `desert_humidity_lt` identify arid ground.
`desert_chance` and `desert_salt` govern admission to the flood fill.
An admitted region still needs a physical basin to hold water.

The `distributary` operation reads actual river mouths. Strength limits
are inclusive (0–512). The wide route uses `wide_min` and bypasses the
chance roll at `guaranteed_min`. The narrow route uses `strength_min`.
The certified route checks `half_width_min` (6–128 metres) and keeps the
native slope, clearance and branch checks. `salt` seeds the mouth and
branch rolls. After routing, `outlets_min` (0–5) filters labels only.
Enable at least one of `mark_fork`, `mark_inlets` and `mark_mouths`.
Older unsplit fans use the midpoint for the inlet. Torus reload repeats
the labeling pass against reconstructed fans.

### Permanent ice and polar snow

The two `frozen_cover` layers each need regional placement rules. They can
overlap. The `sheet` wins over `thin`. Both use `depth_m` (1–16 metres)
after interpolation, so a depth edit preserves the shelf footprint. On
Sphere the sheet also forms where the continuous temperature field over
water falls below `sphere_temperature_lt_c`. This can include a bay whose
region centre lies on land. Dry depressions lose both marine labels.

The [Ice Grave definition](../../assets/data/features/regional/ice_grave.json)
uses `polar_cap`. It selects regions before vegetation placement and keeps
their underlying biome. The operation takes the following required fields.

| Field | Range | Meaning |
| --- | --- | --- |
| `temperature_lt_c` | −100 to 100 | The baseline annual mean must be strictly below this temperature in °C. |
| `torus_rows_per_100` | 1–50 | Rows per 100 rows of map height at each pole, rounded down. |
| `min_torus_rows` | 1–50 | Minimum candidate rows at each pole. |
| `sphere_width_per_512` | 1–512 | Width of each square cap in a 512-region atlas, scaled to the world size and rounded to the nearest region. |
| `min_sphere_width` | 1–512 | Minimum requested width before rounding up to an even width around the pole vertices. |
| `fade_regions` | 0–1 | Distance outside selected regions over which the effects fade linearly. Zero gives a sharp boundary. |
| `cooling_fraction` | 0–1 | How far the final outdoor temperature moves toward the world minimum at full strength. |
| `suppress_vegetation` | boolean | Suppress baseline vegetation in the core and fade tree, flora and cover density near its edge. Ordinary climate limits still apply when false. |
| `freeze_to_bed` | boolean | Freeze the water column and support polar snow on it. When false, ordinary ice rules remain active and the cap adds snow only on dry ground. |
| `snow_m` | 1–16 | Snow depth in metres at full strength. |

For example, setting `fade_regions` to 0.5 and `cooling_fraction` to 0.25
moves the core temperature one quarter of the way toward the world minimum.
A quarter of a region beyond the core edge, that cooling is halved.
Removing the definition disables the operation for new worlds.

## Cave entrances

Each file in `assets/data/features/caves/` defines one possible mouth. Copy
one, give it a new namespaced ID and rerun `python3 generate_assets.py`.
The planner rolls once per region near a cave network. It excludes wet or
protected sites and picks among eligible profiles by relative weight. These
are individual sites, so they do not mark the whole region for climate or
vegetation filters. Leave out regional placement rules.

| Field inside `cave_entrance` | Meaning |
| --- | --- |
| `shape` | `steps` descends on a narrow grade, `fissure` cuts an open winding trench, and `hillside` faces into rising ground. |
| `weight` | Integer from 1 to 1000. Twice the weight gives twice the chance among eligible profiles. |
| `half_width` | 1.25–5 tiles from the centre to the opening edge, tapering into the passage. |
| `height` | 4–12 tiles of nominal headroom. The fissure opens to the sky along its run. |
| `length` | 6–28 tiles before the passage winds towards its underground junction. |

A hillside must rise at least three tiles at one of the eight uphill probes.
All profiles use the same stepped traversal and need no placed ladder item.
The finished creation atlas uses the mouth's tile position. Use the shared
`"style": "cave"` in both atlas views, or supply custom textures. Atlas art
can change independently of the world's saved shape and dimensions.
