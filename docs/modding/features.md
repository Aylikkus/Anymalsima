# Regional feature definitions (work in progress)

Gate B validates content while the existing generator still determines
placement. Changing these rules has no effect on terrain or saves yet.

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
(`torus` or `sphere`). Only the stage and strategy shown above are supported.
Each rule writes its own membership and reads only the candidate region.

All listed tests must pass. Include at least one. Use each test once.

- `land` accepts a nonempty `in` list without repeats. Choose from
  `deep_water`, `water`, `shore`, `plains`, `hills`, `mountains`, `peak` and
  `depression`.
- `water_distance` accepts integer `eq` in regions, 0 through 2147483647.
- `temperature_c` accepts a strict `gt` or `lt` in degrees Celsius, rounded
  to single precision. Use separate tests for lower and upper limits.
- `humidity` accepts a strict `lt` fraction above 0 and at most 1. Use
  `0.6` for 60%. The comparison uses single precision.
- `ocean` accepts boolean `eq` on sphere only, from the sphere ocean mask.

Unknown fields and duplicate keys are errors. Diagnostics identify the
file, ID when available and field path. Array indices start at zero.

## Ordering and dependencies

The optional rule field `priority` is an integer from −32768 through 32767
(default 0). Lower values run first, with ties broken by ascending feature
ID text. To require an earlier membership on the same region, add
`"requires_feature": "example:coast"` alongside `when`. The referenced rule
must exist on that topology and precede this one. Missing writers, forward
reads and cycles fail compilation. Omit the field for an independent rule.
This first subset has no random rolls, fallback, effects or material writes.

## Loading a definition

Save the object under `assets/data/features/<family>/<name>.json`. The
family folder organizes files and has no effect on priority. See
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
