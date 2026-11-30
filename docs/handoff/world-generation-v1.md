# Overworld generation v1 implementation plan

The finish line is a world the player can read from the ground. They can spot a volcano on the horizon, stand beneath a projecting cliff, find palms by desert water, and follow changes in vegetation from open marsh to wooded swamp. Soil has one lasting quality at each horizontal position. Two equally grassy plots can grow plants at different speeds.

Implement the numbered slices in order. Each ends with a check that can be run before starting the next. The maintainer chose a stationary lava pool with a hot vent, marine reefs confined to warm coastal shallows, and permanently sparse burned areas. Dimensions, growth rates and density values suggested below are initial tuning choices. Farming, inspection tools and fertilizer items belong to subsequent gameplay work.

## Start at the existing owners

Paths in this table are relative to `src/game/world/`.

| Follow this path | What matters for implementation |
| --- | --- |
| `generation/world_generator.cpp`, `WorldGenerator::generateFeatures` | The map already assigns the requested bits. It selects oasis from dunes plus aquifer saturation, mangrove from warm humid river/coast regions, and floodplain from humid river plains. Swamp and marsh already select peat through soil data. Reefs currently require a narrow macro height band and a noise cut. |
| `generation/terrain_sampler.{hpp,cpp}` | A worker owns a 5×5 captured region neighborhood. The point sampler and batched `columns()` share inputs, with fast paths for repeated samples. `cliffLift` pulls the high side toward its regional ceiling. Each column currently has one ground height. |
| `generation/location_generator.cpp`, `generation/surface_sampler.cpp`, `chunk/chunk_manager.cpp` | The first fills every tile up to the surface. The second supplies distant and unloaded surface queries. Streaming can skip slabs using regional ceilings before generating a column. A change confined to the fill loop will disagree with these other consumers. |
| `hydrology/generated_hydrology.*`, `generated_rivers.cpp` in the same directory, `hydrology/reservoirs.*` | Generated water has an identity, footprint and level. Runtime edits can lower or drain it. `WaterSurface::surfaceY` is the boundary above its last wet tile. Use its depth/fill methods. |
| `generation/ground_cover_generator.hpp`, `flora/flora_{generator,simulation}.cpp`, `trees/tree_{generator,simulation}.cpp` | Ground-cover density already comes from deterministic noise, quantized to 0–15. Plants and trees have separate candidate and lifecycle paths. `floraSuits` requires soil even for underwater species. Spread checks the cell above the anchor and direct sky. |
| `climate/thermal_source_tracker.*`, `climate/thermal_sources.*`, `save/world_meta.hpp` | Block heat is indexed from loaded tiles. Item heat is persisted separately. The current generation baseline is 31. “v1” in this plan is a milestone name. |

Read the existing [water](water.md), [flora](flora.md), [tree lifecycle](tree-lifecycle.md), [sky light](sky-light.md) and [Ice Grave](ice-grave.md) handoffs when touching those paths. Use the current code for topology and version constants.

## 1. Establish shared sampling and a reproducible control

- Extend the existing terrain fixtures with a small controllable world, explicit flags, a high/low region pair, marine shelf and river reach. Keep an identical unflagged control. For each slice also record a naturally generated seed, settings and coordinates where possible. Count flagged regions **and** qualifying detailed sites on representative seeds. A synthetic flag alone cannot catch an unreachable predicate or a habitat erased later in generation.
- Follow the existing named generator-version gates. Use a new gate for output shipped together. If slices are released independently, give each changed baseline its own gate. Keep old worlds' regenerated chunks, water IDs, plant/tree candidates and edit baselines reproducible. Preserve resource IDs used by existing saves when adding definitions. Verify with an old saved edited chunk adjacent to a never-loaded chunk.
- Derive each landmark's center, orientation and footprint from its canonical owner coordinates, feature seed and a dedicated salt. Evaluate distance in the nearest wrapped image. Look up all owners whose footprint can reach a column, within the captured halo. Bound the radius and break overlaps by stable owner key. Fade outer margins so features cross region edges naturally. Cache per-owner parameters and skip absent feature families in the common path.
- Separate the base landform query used during hydrology construction from queries that require resolved water. Apply broad relief and enclosed basin geometry before water placement, preserve the established river carve/outlet path, then select substrate, cover and occupants from the final local site. Water refinement must never call itself through terrain sampling. Give landmark interiors explicit ownership: vent and rim exclude competing crater or pond cuts, the active river bed stays continuous, banks may host wetlands, and polar ice/snow retains its existing rules. Intersect local footprints before resolving conflicts between flags.
- **Check:** compare exact point and batched samples, including cached/uncached paths, across both wrapped seams and two adjacent chunk owners evaluated in reverse order. Capture baseline terrain/LOD and flora timings with the same build, seed, camera and worker count.

## 2. Ship the volcano first

1. In a flagged continental region choose a stable cone footprint with room for a vent. Check the existing continental predicate against actual dry land and river/lake footprints. Resolve unsuitable centers deterministically during site selection. Shape a broad tapering cone, cut a summit bowl, give it a continuous raised rim and expose basalt on steep slopes. Use the same elevation function for silhouettes and detailed terrain. Update the clamp inside `heightsAt`, conservative regional streaming ceilings and per-column bounds so the summit survives culling and remains within the overworld band.
2. Fill a small bounded set of vent cells up to a fixed lava level below the lowest rim. Use `LiquidType::Lava` and a distinct lava surface/material in the detailed mesh. The enum and chunk decoder already exist, but the current fluid mesher explicitly selects water. Keep lava out of water-body accounting, freeze, water tint, submersion and spill/refill paths. Opening the rim leaves the pool stationary. Check exposed top and side faces after an edit.
3. Place one named thermal vent block at the pool bed. Use the fixed-emission schema in `assets/data/blocks/weather.json` and the ordinary block tracker, including registration on streamed generation/load and removal on edit/unload. This gives a heat source an owner and bounds the number of emitters per landmark.
4. **Check:** sample summit, rim, pool, flank and exterior along a transect. Check a warm near-vent reading against an otherwise identical control and a distant reading. Stream the vent twice and verify one source, then remove it and verify its contribution disappears. Breach, save and reload the pool. Inspect the horizon and summit at the detail/LOD transition.

## 3. Make soil quality a property of the column

Implement a pure baseline query of world seed, generation version and canonical tile X/Z, available even when the column is unloaded or contains rock or air. Return integer percent 0–100. Use one spatially correlated field with a quality-specific salt independent of soil type, selected cover, Y and current block. Keep existing soil definitions' fertility and retention for species compatibility. A different soil can suit a different plant at the same quality.

- Give the extremes equal probability by construction. For example, blend two periodic value-noise scales with weights summing to one, then use mirror-image tail cutoffs around 0.5 and round symmetrically to percent. Select cutoffs against a multi-seed histogram so both tails occur but most land lies between them. Test paired inputs on opposite sides of the midpoint, including rounding ties, and report observed endpoint counts. Equal rarity describes the distribution across worlds.
- Convert quality to a **potential** cover density on eligible topsoil. One starting curve is nearest integer to `15 × min(q, 50) / 50`. Hence 0 is bare, 25 is about half covered, and every value from 50 through 100 has the same full-cover potential. Replace the old independent patch lottery for grass. Keep slope, inundation, climate, shade/regrowth rules and Ice Grave suppression effective. A dry flat grassland fixture should reveal the quality pattern below 50. Handle existing cover noise parameters explicitly in the modding guide with the legacy generator gate.
- Feed this same target to generated tiles, far cover texels and `FloraSimulation` cover recovery after edits. During recovery evaluate the **current** supporting soil and exposure, including a replacement at another Y in the column. Sample quality even where the original generated column had no topsoil. Above 50, hold grass density, tint and mature species placement constant with other inputs fixed. Quality only affects elapsed growth in that range.
- Expose one growth-rate query for future crops and today's soil-rooted foliage and trees. Suggested first curve: normal speed through 50, then linear to 1.5× at 100. Apply it once to progress toward maturity and regrowth. Use the same progress for flora stage/harvest calculations and tree wood/crown growth, including offscreen catch-up. Audit `flora_growth::at`, seed-cycle dates, `TreeInstance::growthAge`, cut ages and chunk day stamps. Preserve chronological lifespans, weather/season dates, immortal trees and the meaning of saved cut records. Cover at maturity should look identical at 50 and 100.
- Put effective quality behind a single lookup with room for a sparse, world-owned override keyed by wrapped X/Z. Baseline-only columns need zero save bytes. A future fertilizer action can settle growth to its action date at the old rate, then set a bounded override and invalidate the affected growth/cover caches. Block placement, digging and chunk unload never write or clear quality. Implement the baseline and lookup now. Add override persistence and dated rate changes with the first actual modifier, unless exposing a working setter in this slice, in which case round-trip it now.
- **Check:** fixed columns at 0, 25, 49, 50, 75 and 100, with the same eligible soil, species and light. Verify 50/75/100 mature cover and appearance match, while maturity/regrowth times are ordered. Compare continuous and unload/catch-up growth. Dig, replace with another soil, save, reload, and sample at two heights and across a wrap. Check legacy growth and cut replay.

## 4. Make aquatic placement work, then populate coral reefs

Broaden the new generator's `CORAL_REEF` candidate classification to cover warm coastal shelves on either side of the warped macro coast. Remove the regional random veto. Use final sea connectivity, local climate and actual depth above the supporting bed for the detailed decision. Start with the existing warm threshold above 20 °C and a tunable shallow band such as 1–6 tiles. Patches should be common throughout suitable shallows, with gaps between colonies. Deep offshore water, freshwater lakes, rivers, ice and dry beaches exclude coral.

Extend `FloraSite` and the species placement rules just enough to express required submersion, water habitat, depth and allowed support. The existing underwater permission alone still admits dry sites and the soil gate excludes bare rock. Permit coral on suitable shelf rock or sediment. Keep existing terrestrial defaults. Give coral a small, recognizable branched or clustered recipe through the existing flora instance/renderer path. Reuse it in candidate validation, loaded saved-tile validation and any spread rule. Check the entire colony fits below the actual waterline. Draw it visibly through shallow water. On drained or mined sites apply support/habitat invalidation; regenerated colonies must pass the same checks.

**Check:** compare equal-depth sea, river and lake fixtures plus dry, deep, frozen and cold controls. Sample a warm shelf spanning a macro land/water boundary. Verify both accepted and empty patches, save/load stability, and a submerged colony seen from shore.

## 5. Give oases and wetlands real water

Use a deterministic pocket bed and spill rim for isolated pools. Register them with generated standing-water queries so terrain generation, detailed fluid cells, reservoir edits, distant water and unloaded queries share one footprint and level. Assign stable noncolliding body identities through the hydrology owner, respecting existing sea/lake/reach and edited-body ID conventions. Provide storage/level queries needed by the reservoir ledger. Select a bounded number of connected pools per footprint to keep wetland cost predictable. Connected floodplain water should inherit its river stage. Restore edits on reload before deciding whether a site is wet.

| Feature | Shape, water and inhabitants | Slice acceptance |
| --- | --- | --- |
| OASIS | Cut one sheltered freshwater pocket in a dune footprint, with a closed rim and a narrow moist bank. Reuse `trees.palm` via a local bank placement alternative. Dunes set regional vegetation to NONE and the ordinary palm's humidity/biome filters can reject the desert. Give the bank eligible local soil and tree placement without greening the surrounding dunes. | Above sea level, center contains water, bank supports palms, desert beyond stays dry. Lowering the pool persists across reload and the near/far waterline agrees. |
| SWAMP | Lower irregular hollows to shallow pools with peat, raised hummocks, wetland plants and woody vegetation on suitable supports. | A walk across one patch passes water, soft ground and wooded hummocks. Dry upland remains outside. |
| MARSH | Make a flatter open mosaic of shallow standing water and saturated margins. Place emergent sedges/reeds on the bed or bank and restrict mature canopy. | A sampled marsh has emergent stems and open water with visibly less canopy than the equivalent swamp. |
| FLOODPLAIN | Use distance to the actual reach, bed and stage to form a broad low bench with moist alluvial soil, grasses and shallow connected side depressions. Leave higher benches dry. | Cross-section shows channel, low wet margin and higher bank. No dam, detached wall of water or change of downstream direction where the flag ends. |

Use the aquatic site rules for emergent species with their own depth/height limits. Keep exposed moist soil solid and put water in the spaces above lower bed cells. Check swamp/floodplain overlaps, chunk seams, bank breaches and edits to supports. Seasonal floods and aquifer simulation can follow the gameplay milestone.

## 6. Shape the five remaining landforms

Extend the bounded relief and soil/material stages used above. Retain the base height for sediment and slope comparisons. Compare a transect inside each footprint to the same landscape with the feature disabled.

| Feature | Implementation | Observable result |
| --- | --- | --- |
| PLATEAU | Blend a broad interior toward a shared local elevation with small residual relief and a steeper tapering rim. | Interior grade falls below the surrounding hill grade. The bench and rim read from a distance. |
| CRATER | Lower the center with a radial profile and raise an annular rim. Protect existing waterways when choosing the footprint. | Opposite rim peaks bracket a lower floor in two transects. A dry crater stays dry unless a real water body reaches it. |
| BADLANDS | Use spatially correlated ridges and branching erosion grooves in dry hills, with thin soil and exposed bands from available rock strata. | Multiple narrow gullies and intervening ribs appear in adjacent transects and continue across chunk edges. |
| SALT_FLATS | Flatten an arid basin floor with a thin pale salt crust on exposed ground, grading into the surrounding terrain. Add a named material/block if needed. | The interior is level and pale with sparse vegetation. Submerged tiles keep their proper water surface. |
| PERMAFROST | Add subdued hummocks and a persistent frozen soil horizon below a thin active surface layer. Preserve the separate seasonal snow and surface-water ice rules. | A cut face reveals frozen ground during a snow-free interval. Adjacent unfrozen control soil and polar pack remain distinguishable. |

## 7. Rework CLIFF into an attached rock overhang

The reference shows a tree-bearing rim extending beyond the foot of a near-vertical face, with open space beneath its tip. Use the existing high-side canonical edge and along-edge segment mask. On sufficiently tall CLIFF segments, vary projection along the edge, taper both ends, and thicken the rock toward its attachment. Preserve the current RAVINE treatment when the cliff flag is absent.

1. Keep the lower-side ground or seabed as a floor and add one optional solid interval with inclusive underside and roof heights over a few columns. A cross-section under the projecting lip must contain **floor → traversable gap → solid rock roof → sky**. A neighboring column toward the high side joins the roof to solid terrain. Keep the attached top walkable. Resolve soil, cover and trees on its exposed top, with bare rock on the underside.
2. Give callers explicit access to floor, highest support and actual occupied spans. Feed spans to voxel fill, sky-column opacity (including unloaded slabs), collision/raycast paths that synthesize terrain, edit baselines and slab bounds. Water fills valid gaps above the bed up to its real level. Preserve air between the water and the roof. Check full-solid/full-air shortcuts. Apply existing voxel meshing and collision to the actual rock.
3. Use highest exposed terrain for the far silhouette. A height-field LOD can approximate the face far away. At the playable transition, retain detailed underside geometry or emit a bounded cliff side/underside mesh where the height-field proxy would close the recess. Check from below and from across the water. Opening or mining the roof must invalidate direct sky down the column.
4. **Check:** fixture spanning horizontal and vertical chunk seams. Stand or raycast inside the recess, hit the roof upward, and find direct sunlight blocked beneath it with sky available beside the lip. Allow lateral light in the opening. Repeat with the roof slab unloaded, reload in reversed order, remove the whole roof over the probe and verify direct sky returns. Record a side-on image with a lit rim, recessed wall and visible underside.

## 8. Populate mangroves and apply vegetation flags over time

Add a coastal mangrove tree species with a low spreading crown and visible supporting roots. Reuse broadleaf skeleton and wood/foliage generation where possible. Add a bounded root form if needed for arching or stilt roots to reach the bed. Place trees on tropical wet coastal margins and in shallow water at flagged estuaries. Use the resolved habitat, actual bed support and water depth. Extend tree site checks and regeneration to permit this species in water while preserving existing dry-tree rules. Keep the water around the roots. Verify at a coast/river junction, deep channel, inland swamp, cross-chunk footprint and after a saved cut.

For the four density flags, compute one local modifier per candidate site, with coherent margins. Apply it to ordinary tree placement and recruitment, flora generation, germination and background regeneration. Keep deterministic spacing and competition. At saturated placement probability, increase actual candidate opportunities or adjust species spacing deliberately and measure the resulting count. Preserve elder landmark ownership and existing player cuts/removals.

| Flag | Rule for initial generation and later recruitment |
| --- | --- |
| DENSE_FOREST | More ordinary trees and understory in suitable gaps. Keep canopy shade and trunk exclusion effective. |
| CLEARING | Strongly suppress tree recruitment in an irregular interior, retain grasses and low plants, and blend to neighboring forest. |
| BURNED_AREA | Keep tree and foliage recruitment permanently sparse. The few survivors can grow normally. Apply the same low density on epoch regeneration and seed spread. |
| DEAD_ZONE | Suppress ordinary tree, understory and grass establishment in the core. Fade at the perimeter. Retain the underlying soil quality when habitat suppresses cover. |

Resolve overlap locally: dead core takes precedence, then burned scarcity, then clearing restrictions, then dense forest. An eligible oasis bank uses its local wet habitat within otherwise barren dunes. **Check:** compare candidate and established counts on identical seeded sites, then advance multiple recruitment cycles and reload after absence. Clearing stays open, burned stays sparse, dead cores stay bare and the dense stand still permits competition.

## Verification and handoff to gameplay

- Extend the existing registered cases in `tests/unit/game/world/` for terrain, ground cover, flora, trees, hydrology, thermal sources, sky, LOD and codecs. Use `tests/integration/sunlight_boundary_tests.cpp` for the streamed roof scenario. Register new cases in `tests/CMakeLists.txt` with the existing driver. Build with `cmake --build build --target world_logic_tests app --parallel 4`, list cases with `ctest --test-dir build -N`, run a focused filter during each slice, then run `ctest --test-dir build --output-on-failure`.
- For changed schemas, update the corresponding [plant](../modding/plants.md), [tree](../modding/trees.md) and [temperature](../modding/temperature.md) guides. For resource additions check the configured shader compiler before running `python3 generate_assets.py`; inspect the manifest and rebuild copied runtime assets. Verify old asset references still resolve. Update the relevant system handoff as each slice lands.
- Record each feature's seed, coordinates, generator version and one observation from a natural world. Use repeatable fixtures for rare combinations. Capture the volcano and cliff both near and far, a submerged reef, and an oasis/wetland at bank height. Record unverified visual checks if a display is unavailable. Compare feature-heavy and unflagged timing against the starting baseline using the existing terrain/LOD, tree and flora benchmarks. Profile any regression before widening halos or adding a per-voxel field.
- Close v1 once every named feature has a visible or excavatable result, streaming and saved edits agree with unloaded queries, and quality passes the persistence, distribution and growth checks. Future crop and fertilizer implementations should be able to call the quality API without changing terrain generation.

## Progress: slices 1–2 (volcano)

Status: slices 1–4 are implemented; slices 5–8 are untouched.

- `src/game/world/generation/landforms.{hpp,cpp}` derives landmark owners from
  the canonical region coordinate, the world feature seed and a family salt.
  Owners are cached per captured halo, footprints are bounded inside their
  region, distance uses the nearest wrapped image, and overlaps break by the
  stable `(regionX, regionZ)` key. Absent families cost one version check.
- `WorldMeta::VolcanoVersion` (32) is the new generator gate. Worlds saved
  before 32 keep their old surface, water and chunk baselines; no VOLCANO flag
  is interpreted as a landform for them.
- `TerrainSampler` applies the same cone/elevation function to point samples,
  `columns()` and therefore `SurfaceSampler`/terrain LOD. The summit ceiling is
  raised in `heightsAt`, `ChunkManager` slab bounds and per-column air tests, so
  the rim survives culling and stays below `HeightProfile::PeakY`.
- The cone is a broad stratovolcano spanning its centre region and the
  surrounding ring: a 170–190 tile base radius, a small summit, a flat vent
  bed, a short inner bowl and a narrow raised rim. Heights vary by class:
  low (45–75 m), medium (130–190 m) and high (240–320 m); only high reaches
  the former mountain-sized profile. The profile is concave with a nearly
  level lower apron
  (`pow(t, 2.2)`) rising into a steeper upper cone. The outer 15% of the
  radius fades into the surrounding height field over roughly 25–30 tiles, so
  the mountain grows out of the terrain instead of ending in a rock pedestal.
- The footprint covers the owner region and its surrounding ring. Chunk
  ceilings, water exclusion and terrain LOD scan neighbouring regions for the
  owner, so an unflagged ring region receives the same shaped ground and slab
  bound. Outside the rim the elevation transitions from the owner's absolute
  datum to the local terrain plus the same rise, removing the regional
  pedestal at the foot.
- Only the upper half of the edifice and the crater expose a six-metre basalt
  substrate. The lower apron keeps the regional soil, ground cover and tree
  placement, with a volcano-specific slope allowance so forest can climb the
  foot of the mountain; the bare rock reads as the summit zone. A volcano
  suppresses competing crater, dune, salt, badlands, plateau and ravine flags
  at site selection.
- The distant material map uses that basalt for both the surface and the
  exposed-rock channel on the upper cone, so an LOD summit no longer shows the
  regional rhyolite strata that only the detailed mesh's underground layers
  contain; the lower LOD apron keeps its normal soil material.
- Volcano sites are grouped into 6×6-region provinces. About 1.2% of provinces
  are active and place a site in roughly 12% of their regions; the rest of the
  world uses a 0.05% background roll. Across the default map this is about
  0.18% of all regions before the dry-land/river filter, producing local
  clusters instead of a volcano in almost every second region.
- In an active province the central 2×2 regions are high volcanoes, the next
  ring is medium and the outer sites are low, so a cluster has one dominant
  centre. A standalone background site rolls its class at random.
- Vent cells above the bed hold `LiquidType::Lava` up to one fixed level four
  metres above the bed. The pool is shallow and stays inside the crater, well
  below the lowest rim; there is no modelled pipe or deep magma chamber. Lava
  is independent of hydrology, reservoirs, ice and water tint; the fluid
  mesher emits its top and sides with layer `-5`, and `block.frag` draws the
  distinct molten surface.
- One `blocks.volcanic_vent` block sits at the pool bed of each volcano. It is
  a normal fixed-emission thermal block (`+45 °C`, 8 m, falloff 1.5) and is
  registered/removed by the ordinary block tracker on streamed load, edit and
  unload. Generated lava and the vent block are treated as baseline terrain in
  `ChunkManager::isEdited` and `generatedTerrainBlock`.

### Slices 3–4: soil quality and reefs

- `WorldMeta::SoilQualityVersion` (33) gates the column-quality baseline and
  reef placement. Worlds saved before 33 keep their generated cover density,
  growth timing and plant candidates.
- `world/generation/soil_quality.*` blends two periodic value-noise scales
  (`43 m`, `109 m`, weights 0.62/0.38) around 0.5 and mirrors the distance to
  the midpoint. The outer 0.30 tail rounds to 0 or 100; the rest map to
  1–99, so endpoints are equal by construction and about 95% of columns sit
  between them. `World::soilQualityAt` is the one lookup; it wraps both axes,
  works for rock/air/unloaded columns and returns the neutral 50 before 33.
- Eligible topsoil cover density is now `round(15 * min(q, 50) / 50)`,
  reduced by the existing slope curve. 0 is bare, 25 is about half cover and
  50–100 are indistinguishable in density and tint. Generated chunks, terrain
  LOD cover texels and edit regrowth all use that target. Regrowth scans the
  current supporting topsoil at any Y, not the original generated column.
- Growth toward maturity and regrowth use `soil_quality::growthRate`: 1.0
  through 50, linear to 1.5 at 100. Plant stages/harvest use the compressed
  juvenile age; seed cycles convert progress back to chronological days;
  tree wood, roots, crowns and billboards use `TreeInstance::growthAge`.
  Death/lifespan timers, saved birth days and cut dates stay chronological.
  Cut ages are stored in growth-age units and converted back with the
  anchor's rate, so legacy records (rate 1) replay unchanged.
- `FeatureMask::CORAL_REEF` is now a broad warm-coast candidate (water or a
  region next to water) with no regional noise veto. `flora.coral` decides
  from final water: salt water only, depth 1–6 tiles above the supporting
  bed, temperature above 20 °C, not frozen, and the whole colony below the
  waterline. Bare shelf rock or sediment is accepted through the new
  `support` placement field; `water` adds required submersion, `sea` /
  `freshwater` and a depth band. Live anchors are invalidated after draining,
  filling or freezing, and regeneration uses the same checks.
- The coral recipe is a cluster of small stems and cards using
  `foliage.coral`/`foliage.coral_branch` with new coral albedo and normal
  textures. It draws through shallow water through the ordinary flora path.

### Recorded fixtures

- Synthetic control: regions `(2,2)` in a 5×5, 128-tile-per-region world,
  base height 460, seed sub-values 1234/1235/1236/5681 (a high site). Centre
  tile is `(320,320)`. This fixture reaches about Y 763 (rise 303 m) with a
  rim about 26 m above the lava basin. Tests sample summit, rim, pool, flank
  and exterior against an identical unflagged world; a neighbouring region
  without the VOLCANO flag must receive the raised ceiling and shaped ground.
  The smooth LOD flank must report the same basalt material as its surface.
- Natural seed: `90` with `WorldGenSettings::fromSeed`, 6×6 regions and the
  shipped content set. Generator version 32 flagged one eligible volcano, with
  an active site in region `(0,2)` (centre tile about `(64,320)`).
- Coral natural seed: the same seed and settings at generator version 33
  flag two warm coastal regions; region `(0,2)` generates two coral colonies
  in its 4×4 chunks. `coral_natural_seed_probe` checks this.
- Automated cases: `game.world.volcano_shape_and_control`,
  `volcano_natural_seed_sites`, `volcano_wrapped_columns_match`,
  `volcano_version_gate_keeps_legacy_surface`,
  `volcano_lava_pool_and_vent_column`,
  `volcano_lava_mesh_exposes_top_and_sides`,
  `volcano_vent_heat_is_local`,
  `volcano_vent_registers_and_removes_thermal_source`.
- Slice 3–4 cases: `soil_quality_baseline_distribution`,
  `soil_quality_cover_curve`, `soil_quality_world_lookup_and_wrap`,
  `soil_quality_growth_preserves_lifespan`, `soil_quality_regrowth_rate`,
  `coral_aquatic_site_rules`, `coral_mesh_recipe`,
  `coral_generation_accepts_shallow_sea_and_rejects_controls`,
  `coral_natural_seed_probe`.

### Still manual due to headless environment

A display is unavailable here, so the horizon silhouette, summit detail/LOD
hand-over and the lit recession under the rim were not visually inspected.
At runtime, frame a flagged site from outside the cone and from inside the
bowl after breaching the rim.

### Timing note

With this build on the development machine (4 workers for world jobs), the
unflagged control scenes measured `lod_benchmark` at 244 patches,
56.6 MiB actual, `build_seconds=3.714`; `flora_benchmark` with 1024 ready
chunks and 16 layers reported `p95=0.138 ms`, `max=0.164 ms`,
`flora_update_us_per_layer=0.9`. These are the same synthetic control scenes,
so they do not include volcano geometry; the volcano path only runs in
flagged regions.
