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
- `ocean` accepts boolean `eq` on sphere only, from the sphere ocean mask.

Unknown fields and duplicate keys are errors. Diagnostics identify the
file, ID when available and field path. Array indices start at zero.
