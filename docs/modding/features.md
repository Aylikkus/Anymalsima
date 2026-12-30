# Regional feature definitions (work in progress)

New namespaced features can add regional membership, change vegetation
and clear earlier memberships. The shipped definitions now control Beach,
Coral Reef, Permafrost, Desert Dunes, Clearing and Dense Forest on both
maps, plus Burned Area and Dead Zone on Torus. Edit an existing definition
to change its placement. Duplicate keys are rejected. Sea Ice and Ice Sheet
still use native placement. Leave the other native keys reserved.

Regional rules run after baseline vegetation and before dry landmarks and
the aquifer survey. Dunes can suppress vegetation before forest tests.
Later hydrology can remove marine flags on dry depressions.

Rock and soil placement, including climate rules shared by ground cover,
plants and trees, accepts namespaced keys in `required_features` and
`forbidden_features`. Existing names like `"Dense Forest"` still work.
All required entries must be present and any forbidden match blocks the
placement. An absent namespaced key fails a requirement and passes an
exclusion. The creation screen shows the key for a feature without a label.

Format 6 worlds keep their own generation definitions. Changing or removing
a feature affects new worlds. Existing worlds recompile the saved rules,
including when generating an unexplored chunk. Keep block, rock, soil,
ground cover, flora and tree definitions in their original ID order.
Changes to those dependencies can prevent loading. Restore the original
data if the loader reports a mismatch. Texture images and translations can
change independently.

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
strategy described below. The `regional` stage is the first barrier.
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
`"kind":"feature"`. Material bindings do not affect generation yet.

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
fraction from 0 inclusive to 1 exclusive. The fields `op`, `block` and `weight_gt` are required.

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
thermal sources or simulate freezing. See [permafrost](../../assets/data/features/regional/permafrost.json).
The current generator still applies its original effects. Feature material
role slots and the shared world material definition are already validated;
native readers will switch to them in Gate E.

## Loading a definition

Save the object under `assets/data/features/<family>/<name>.json`. The
family folder organizes files and has no effect on priority. Keep the one
world material definition under `assets/data/features/materials/`. See
[the shipped beach rules](../../assets/data/features/regional/beach.json)
for both topologies. The sphere rule excludes ocean regions because the
sphere generator exits the regional pass early there.

After adding, moving or deleting files, run `python3 generate_assets.py`
from the repository root with the built shader compiler available. Check
the `features` group in `assets/definitions.json` and rebuild the app to
refresh its copied assets. Keep at least one definition in the group.

The loader validates the complete group before publishing it. For example,
`shore.json [example:coast] $.placement[0].requires_feature: unknown feature example:bay`
means the first rule reads an ID missing from the manifest's definitions.
Check spelling and regenerate the manifest after adding the missing file.

If a feature file is missing or fails validation, Generate displays the
loading error. Load World remains available for worlds whose saved rules
and required dependencies are intact. Fix the source and manifest, rebuild
and restart to enable creation again.
