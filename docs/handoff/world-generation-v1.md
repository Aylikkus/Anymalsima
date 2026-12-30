# Overworld generation v1 implementation plan

This handoff records the original generation work. [Liquid revision v2](liquid-revision-v2.md)
retires floodplains and the mangrove region flag. Mangrove trees continue to use their habitat rules.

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
| OASIS | Cut one sheltered freshwater pocket in a dune footprint, with a closed rim and a narrow moist bank. Reuse `trees.palm` via a local bank placement alternative. Dunes set regional vegetation to NONE and the ordinary palm's humidity/biome filters can reject the desert. Give the bank eligible local soil and tree placement without greening the surrounding dunes. From generator 43 only a sparse deterministic subset of saturated dune regions carries an oasis, so most deserts stay waterless. | Above sea level, center contains water, bank supports palms, desert beyond stays dry. Lowering the pool persists across reload and the near/far waterline agrees. |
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

## Progress: slices 1–8 (volcano, quality, reefs, wetlands, landforms, cliffs, vegetation)

Status: slices 1–8 are implemented, including generated water in partial
surface ramps, the generator-36 wetland/salt revision, the generator-42 river
delta revision, the generator-46 cliff landmark (with the generator-44
floor/roof column model retained for saved worlds), the generator-48
ravine dent-line refinement and generator 49's vegetation flags and
mangrove.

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

### Slices 5–6: oases, wetlands and the remaining landforms

- `WorldMeta::LandformsVersion` (34) gates every surface family and pocket
  water below. `WorldMeta::MarshRimVersion` (35) closes swamp and marsh pocket
  rims above their water level, preventing a natural bank from draining the
  body into an endless local sheet. Worlds saved before 34 keep their old
  terrain, water, flora candidates and edit baselines; hydrology construction
  also keeps its pre-landform sampling baseline for them. The shoreline guard
  applies to older landform worlds too, so an untouched bank no longer starts
  an intake even when its stored terrain predates the closed rim.
- `landforms::LandmarkField` derives one bounded owner per flagged region
  from the canonical region coordinate, the feature seed and a family salt.
  Oasis, swamp, marsh and floodplain win over a dry family when a region has
  both. Owners expose distance, radius, weight, height, salt/frozen markers
  and their pockets. The field is built from the captured 5×5 halo, so point
  and batched sampling, chunks and terrain LOD all see the same owner.
- The field shapes the base landform before hydrology carving. A plateau
  flattens its interior toward a shared bench with a noise-warped, steeper rim.
  A crater lowers a radial floor and raises an annular rim without creating
  water. From generator 41 both may span a 3x3 region square and neither site
  may touch a river inside that square. Badlands use correlated ribs
  and branching grooves; salt flats flatten an arid basin floor; permafrost
  adds subdued hummocks. Salt crust and frozen horizons are material
  changes only and do not alter soil quality, water or edit ownership.
- Oases cut an irregular freshwater pocket with a moist bank inside a dune
  footprint. The bank keeps local topsoil and passes oasis habitat into tree
  and flora placement, while the surrounding dunes stay bare. A real lake
  inside dunes becomes an oasis bank automatically and does not get a second
  artificial pond. Swamps and marshes use one broad, noise-edged hollow with
  hummocks and dry islands instead of a handful of round ponds. Floodplain
  water is a widened reach: it carries the reach id and stage, so the result
  reads as a braided river rather than a detached side pool.
- Pockets are registered with `GeneratedHydrology` itself, so detailed
  chunks, distant patches, unloaded queries and the reservoir ledger share
  one footprint and level. IDs start at `landforms::LandmarkBodyBase`
  (`0x40000000`), below runtime edited-body IDs and away from sea, lake,
  reach and seed-derived IDs. `storageCurve` exposes a constant-area curve
  from the bed to the spill level, `connectedAt` answers drawdown
  connectivity, and `mayContainBody` keeps LOD uniformity honest. Generator
  38 swamp and marsh pools opt out of this model entirely and stay plain tile
  water until an edit or a freeze adopts them.
- Landform rarity is now measured per region rather than left to broad
  terrain noise. Plateaus are a small deterministic tail of hills and craters
  use the same low roll; salt flats and badlands use low per-region province
  rolls. Marsh and swamp use lowered aquifer thresholds, while floodplain is a
  rare gentle lowland reach (see generator 39 below). The
  warm `CORAL_REEF` label is assigned only to water regions, not dry low
  ground beside it.
- The hydrology-owned landmark field indexes pocket owners by canonical
  region. Hydrology carves call `waterAt` for every sampled height; scanning
  the world's whole pocket list there made root terrain-LOD patches take
  70–120 s and kept the LOD queue near 1000. The region index and direct
  body-to-pocket lookup make those calls O(1). The same save's nine root
  patches dropped from 626 s to about 11 s in `lod_save_benchmark`.
- Generated water now occupies partial surface solids. Natural ramps are
  eligible on wet ground from generator 34; `LocationGenerator` fills the
  ramp cell's free volume from the shared waterline using
  `fluid::Profile`. Reservoir reconciliation, generated-baseline comparisons
  and distant query clipping handle the same cell instead of treating it as
  air or as an edit. Older worlds keep the previous whole-cell-wet barrier.
- Reeds and sedges are ordinary freshwater flora with depth bands and
  emergent blade recipes. Wetland beds keep supporting soil beneath the
  shallow pocket water so they can grow; exposed moist margins stay solid.

### Wetland and salt revision (generator 37)

`WorldMeta::LandformWetlandVersion` (37) is the gate for the readable-water
revision of slices 5–6. Worlds saved at 35 keep their macro ponds, tree
candidates and floodplain shape.

- Pocket levels now come from the local base height field, sampled without
  bounded landforms or hydrology carving. Oasis and salt owners sample the
  centre and a ring of their own footprint and use the lowest spill point;
  swamps and marshes use the lowest ground in the region plus one as their
  shared water table. A wetland therefore sits in the terrain instead of on
  the region's macro height; the old floating water discs are gone. Only the
  captured halo's centre-region owner is refined: a neighbouring owner cannot
  reach the chunk, and its wider relief probe plus the sampler's own
  cliff/coast neighbours would leave the five-region halo and throw during
  LOD builds.
- Swamp and marsh owners use the whole region as their footprint. A shared
  world-space noise mask breaks it into many separate pools and grass or
  hummock islands, and the same mask continues into adjacent wetland regions;
  the shared water table makes their surfaces join instead of stepping at the
  region border. The table is the lowest sampled ground in the region plus
  one, so ordinary dry ground stays at or above it. Marsh pools are one metre
  deep, swamps five, and swamps use a lower mask threshold so water covers
  more of the area. If a region cannot support the shared table (for example
  a very steep site), the water still only occupies the low patches rather
  than producing a ringed dent.
- Floodplain water is no longer a fixed round side pond. `hydrology::carve`
  lowers a braided bench around the actual channel, and `riverAt` reports an
  extra wetted half-width supplied by the floodplain owner. The surface
  inherits the reach id and stage, so the result reads as a widened,
  braided river and ends where the flag ends.
- Salt flats only cut down toward a local basin datum. A correlated noise
  warp gives the pan an irregular, lobed edge, and the level floor never
  lifts into a round plateau. Exposed salt crust rejects ordinary plants and
  trees after generator 37; a future `salt_tolerant` placement flag can
  admit halophytes.
- Lake and sea masks admit the shoreline ring whose free volume shares a
  cell with a natural ramp. `TerrainSampler::water` and `SurfaceSampler`
  clear that wet flag for a whole cube at the same level, so only partial
  solids receive water.

### Shallow wetland pools (generator 38)

`WorldMeta::ShallowWetlandVersion` (38) fixes the depth, coverage and fit of
generator-37 swamps and marshes. Worlds saved at 37 keep their generated
surface, so only recreated or unseen chunks use the rules below.

- Wetlands are rare provinces, not a marsh strip on every wet shoreline. A
  region-sized candidate lattice (about sixteen regions between centres)
  activates roughly one in ten of its cells, each a five-to-seven-region bowl
  with a two-region fade. On a 512×300 map that is about a dozen clusters. A small
  map uses a smaller lattice so its fixture still holds one whole province.
  Swamps occupy a province's wet core and marshes its fringe.
- The mosaic is sampled at one-metre scale: a fine noise term leaves single
  water tiles and small groups between grass hummocks, with broader terms
  grouping the wetter and drier ground. A marsh reads as many small puddles
  rather than a few large basins; a swamp gives its broader terms more weight
  so the same blocky edge surrounds wider openings under the trees. The
  tile density follows the province fade, so a cluster thins to bare ground
  before its region boundary and never shows as a rectangle. The world-space
  pattern still joins across adjacent wetland regions.
- Every pool is a local scrape. A wet-mask tile is lowered by one metre
  (marsh) or five (swamp) below its own ground, and its water surface is the
  original tile top. The mosaic therefore climbs and falls with the terrain
  instead of gathering on one region-wide plane: there are no raised water
  pedestals above a downhill neighbour and no dry ground below a foreign
  waterline. The old rule lerped every wet column to a region floor, which
  could slice a hundred metres through a hillside inside a flagged region.
  Swamp beds deepen from one to five metres toward the province core, so the
  depth tint shades across a wetland instead of switching between two flat
  tones. The pool and its one-tile rim keep the local soil: the carve is a
  ledged cut, not a hillside, so the generic slope rule and the exposure noise
  no longer outline every puddle with bare rock. A rim's soil depth also
  covers the adjacent pool wall, so a five-metre swamp does not show rock
  below its first soil tile.
- Swamp and marsh water is plain tile water from generator 38: no reservoir
  body, no region-wide level and no refill. Each puddle is independent and is
  saved in its chunk like legacy water. There is no aquifer or rain input, so
  it does not refill. Breaking a bank adopts the connected puddle into local
  finite-volume cells, so it spills through the opening and its thin films
  evaporate on the usual timer. A puddle larger than the bounded adoption
  budget keeps its untouched remainder as plain tiles.
- Surface ice adopts a freezing puddle into the same local ledger before the
  phase conversion. Seasonal freeze and thaw therefore debit
  and credit exactly the water that was visible, and the underlying tile water
  cannot vanish during the transition. Older saves still carry a wetland body
  store from the previous model; the loader drops those stores and the
  channels that referenced them.
- Pockets rest one eighth of a block below their tile edge like lakes and
  rivers. The surface query fills `topFill` after it assigns the owner, so a
  wetland is no longer rendered flush with the top of its water cell.
- A reach owns its wet bank. Inside the damp bank, and across any floodplain
  bench the reach widens over, both the wetland scrape and its water are
  suppressed; the river carves and fills as it would without the wetland, so
  no one-metre standing columns are left in the channel.
- Pool tiles and a one-tile rim are full cubes, never partial ramps: a ramp's
  visible top sits below the integer water surface, which used to leave an
  unbounded sheet that read as if it should spill. A pool is carved only when
  all four banks stand at its water top; otherwise the scrape is skipped and
  no water is placed over untouched ground. A local pool that still stands
  above an open downhill neighbour is lowered to the spill level or dropped.
  Detailed chunks and the distant LOD apply the same gate and clamp, so their
  surfaces agree.
- Adjacent wetland owners are refined inside the captured halo, so a border
  column sees the correct local ground without leaving the five-region
  neighbourhood. Distant sampling asks for the column ground where a local
  pool owns the water, so the LOD surface follows the same scrape.

### Bordered floodplains (generator 39)

`WorldMeta::FloodplainRevisionVersion` (39) turns floodplains into a rare,
bordered lowland landform that joins neighbouring floodplain regions. Worlds
saved at 38 keep their feature flags, floodplain width, independent circular
footprints and previous cross-section.

- Floodplain selection is no longer "every reach". A river region must also
  be plains or hills, only one in five such regions rolls the flag, and the
  valley sides must stay gentle: the largest height step to the neighbouring
  regions perpendicular to the flow is at most `0.04` in normalized map
  height. The downstream and upstream neighbours are excluded from that
  test, because a reach descending at a steady grade is still a floodplain.
- A second probe samples the base terrain across the river at the region
  centre, perpendicular to the flow, at `-40, -20, 0, 20, 40 m`. Its total
  height span must stay at most `3 m`. This rejects a locally hilly site even
  when the neighbouring regions look gentle; otherwise the reach stage would
  stand on a filled pedestal or need a levee against the hillside. The probe
  uses `TerrainNeighborhood::baseCapture(..., false)` so it never reads
  feature flags while `generateFeatures` is still writing them.
- Relief families never share a river region. Craters, plateaus, badlands and
  salt flats are skipped when `river.flow` is set, so the river bed is not cut
  or lifted by a competing landform. From generator 41 a plateau or crater
  also rejects its whole 3x3 region square when any region there carries a
  river, because its footprint may reach across the border. `landmarkKind`
  applies the per-region rule for generator 39 worlds that already carry both
  bits; older saves keep their previous owner choice, including the
  long-standing crater guard.
- A floodplain owner now covers its whole region square instead of a circle.
  `floodplainNeighbors` marks the sides whose neighbouring region also owns a
  floodplain. Shared sides keep the full width, while the other sides fade
  over eight metres. Two adjacent flagged regions therefore read as one
  widened reach that can start in one region and end in the next, instead of
  two separate patches with a dry gap at the border.
- The floodplain owner widens the reach by at most nine metres
  (`radius * .20`) instead of roughly a third of its radius. That width is
  stored as `floodplainWidth`, separate from the region-square footprint used
  for joins and ceilings. `hydrology::carve` cuts the braided bench only up to
  `radius + floodWidth - 1`; the remaining flood half-width is an alluvial
  bank standing at or above the reach stage. One damp-bank width beyond the
  wet bench also stays at the stage, so the first dry column beside the water
  can never sit below its top. The owner's non-shared edge still fades to
  zero, so the bank does not dam the flowing channel.
- The old generator-37/38 cross-section lerps the bench back to the original
  ground and is retained for saved worlds. The new bank is a one-column step
  above the water top, which reads as the bordered channel in the reference
  screenshot rather than a wide sheet spilling down a hillside.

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
- Slice 5–6 cases: `landform_oasis_pocket_water_bank_and_ledger`,
  `landform_swamp_and_marsh_have_open_water`,
  `landform_wetland_mosaic_and_adjacent_regions`,
  `landform_floodplain_inherits_reach_stage`,
  `landform_wetland_version_gate_keeps_legacy_water`,
  `landform_wetland_pools_yield_to_the_river`,
  `landform_lod_natural_seed_halo`,
  `landform_floodplain_widens_the_reach_without_a_pond`,
  `landform_salt_crust_rejects_ordinary_trees`,
  `landform_surface_profiles_and_materials`,
  `landform_version_gate_keeps_legacy_surface`,
  `landform_generated_ramp_shares_cell_with_water`,
  `landform_wet_ground_generates_ramps_with_water`,
  `landform_oasis_bank_supports_palms`,
  `landform_global_water_lookup_matches_halo`,
  `landform_natural_seed_probe`,
  `landform_floodplain_selection_is_rare_and_gentle`,
  `landform_floodplain_joins_adjacent_regions`,
  `landform_wetland_pools_stay_shallow_on_relief`,
  `landform_dune_lake_is_an_oasis_bank`,
  `landform_delta_spreads_distributaries_and_excludes_floodplain`,
  `volcano_overlapping_cones_merge_by_max`,
  `hydrology_partial_lake_edge_generates_liquid` (also checks the partial
  cell reaches the rendered water mesh).
- Natural seed: `90`, 24×24 regions, generator 38. It flags 16 oasis,
  0 swamp, 28 marsh, 6 floodplain, 7 crater, 1 badlands, 2 salt-flat and
  74 permafrost regions; plateau remains the rare tail (0 on this map). The
  small map holds only one or two wetland provinces, which is why the swamp
  count is zero there while a 512×300 map gets a few dozen swamp regions in
  the cores of about a dozen clusters. The first marsh region is `(2,2)`; its
  relocated flat site is a flooded mosaic whose pools stay flush with the
  local ground. `landform_wetland_pools_stay_shallow_on_relief` samples eight
  wetland regions on real relief, bounds the carve at eight metres and checks
  that no pool raises its ground; generator 37 cut more than a hundred metres
  through hills and generator 38's first pass built water pedestals over low
  neighbours. Under generator 39 this seed's six reaches all run through
  steep valleys, so the same probe reports no floodplain there;
  `landform_floodplain_selection_is_rare_and_gentle` instead uses seed 2 on a
  64×64 map, where one of 170 river regions gets an inland floodplain flag.
  The same map also carries 33 delta flags and at least one sea-mouth fan, so
  the test checks the coastal/inland split directly.
- The synthetic step 5/6 fixture is regions `(2,2)` in a 5×5 world with a
  465 m base, feature seed 5678, height/humidity/temperature seeds
  1234/1235/1236. The oasis fixture keeps the same dune without the flag as
  control; plateau comparisons use a matching varied-hill control. On its
  flat site both swamp and marsh produce open water and dry islands; the
  marsh pan is shallower than the swamp.
- `landform_generated_ramp_shares_cell_with_water` feeds a ramp surface with
  a waterline two metres above its floor. The surface cell holds both the
  solid and 255-level liquid, the cell above is full water, and a cube
  surface control holds no liquid. `landform_wet_ground_generates_ramps_with_water`
  checks the same combination from the natural shape rule over a wet shelf.

### Clustered badlands and salt flats (generator 40)

`WorldMeta::ClusteredLandformVersion` (40) replaces the scattered per-region
dry-landform rolls with connected provinces. The canonical region grid is
partitioned into cells: badlands may fill a twenty-region square, salt flats
fill a five-region square. Each cell has one deterministic candidate
(activation roll, size, jitter and summit lift from the feature seed). A
candidate must fit inside the world and its reference region must be dry
plains or hills; once admitted, every dry land region near its footprint
takes the flag, including grass or higher ground at the rim. Clipping
members by local humidity or land type used to end the shaped surface at a
region border and leave a wall.

- Badlands use one world-space superellipse per province. The centre rises by
  20–30 m and the existing ribs and branching grooves are cut deeper toward
  the middle, so the province reads as an eroded dome with canyons. The dome
  returns to the local terrain over the outer fifth of its radius, and the
  last part of the province cell is also faded: the noisy footprint can
  otherwise sit just inside a cell whose neighbour is unflagged and end the
  dome on a straight region border. Lift and erosion also fade toward water
  and rivers using an interpolated water-distance grid (river regions and
  their immediate neighbours count as water), so a coastal or river-crossed
  badlands does not end in a region-sized cliff.
- Salt flats are radial flat discs and a true dent in the terrain. All
  members share one pan level, resolved from the lowest region height in the
  province cell and then lowered by four metres. Internal regions of the disc
  take that level as their region height, so region metadata and terrain
  agree; rim regions keep their original height, which describes their high
  outer ground and permits a cliff. Every column inside the disc is set to
  the plane: no ripple and no local-terrain blend. The crust marker follows
  the same circular footprint. A salt cell is rejected when any region inside
  it is water, shore or carries a river, so the disc is never split by a
  channel.
- Terrain shape is still resolved by `landforms::LandmarkField` from each
  region's owner list. Owners in a province carry the shared cluster
  geometry, so chunk halos, LOD patches, flora placement and unloaded queries
  see the same surface without needing the whole province in one halo.
  Legacy worlds and explicit single-region fixtures keep the generator-39
  shape because the owner only adopts a cluster when the recorded generator
  is 40 or newer.
- `landform_badlands_clusters_raise_and_join` checks the twenty-region bound,
  summit lift, continuity across a region border and that a stale wetland flag
  cannot punch a hole in the province.
  `landform_badlands_cluster_meets_its_shore_smoothly` generates a natural
  seed and verifies badlands/non-badlands borders do not become region-sized
  walls. `landform_salt_clusters_share_one_pan_level` checks the five-region
  radial footprint, one shared level, abrupt rim and salt marker, and
  `landform_salt_clusters_form_a_flat_dent` checks the stored level, interior
  region heights, dry river-free cell and lower-than-rim datum.

### Wide plateaus and craters (generator 41)

`WorldMeta::PlateauCraterRevisionVersion` (41) gives plateaus and craters the
same broad footprint as volcanoes while keeping them distinct features.

- A plateau or crater now spans up to a 3x3 region square. Plateaus range from
  roughly one region across to three; craters range from a small bowl to the
  full 3x3 footprint. Craters are as rare as plateaus (0.6% per eligible
  region) instead of the former 2.8%.
- A site is rejected when any region in its 3x3 square carries a river, so the
  raised bench or rim never cuts a reach bed or dams a valley. The former
  per-region river guard was not enough once the footprint crossed region
  borders.
- Plateau outlines are noise-warped instead of drawn circles: a level interior
  ends at 65% of the footprint radius, and two noise scales carve bays and
  lobes into the rim. The warp only pulls the rim inward, so the owner radius
  remains a valid upper bound for halos and ceiling queries.
- Crater rims stand about four metres above the generated ground instead of
  seven. The floor profile is unchanged.
- Overlapping plateau and crater sites are resolved deterministically. Each
  region rolls its own candidate; a candidate that overlaps a lower-key
  candidate in the surrounding three regions is rejected. The rule depends
  only on the generated region grid and the feature seed, so parallel rows
  produce the same result. A crater wins over a plateau when both rolls pass,
  matching the former flag ordering.
- `landform_wide_relief_profiles` checks the footprint ranges, warped plateau
  outline and four-metre crater rim. `landform_wide_relief_sites_do_not_overlap`
  generates a natural seed and verifies both families appear, no site touches a
  river in its 3x3 square and no two footprints overlap.

### River deltas (generator 42)

`WorldMeta::DeltaVersion` (42) gives a sea-bound river a branching mouth
instead of one straight outlet. Worlds saved at 41 keep their single channel,
floodplain flags and saved river profiles.

- The existing `FeatureMask::DELTA` label is now the delta's site marker. A
  coastal river region (`water_distance == 1`) with any traced flow above the
  source threshold gets a strength-weighted deterministic roll; stronger
  trunks are more likely to build a fan. The former fixed 20-unit strength
  gate remains the pre-42 rule.
- A floodplain is now strictly inland from a delta: the floodplain roll skips
  regions at `water_distance <= 1`, and `landmarkKind` also refuses a
  floodplain owner when a region carries both bits. The two widened-water
  features therefore never share a coast or stack their surfaces on one reach.
- After hydrology exists, `landforms::relabelDeltas` removes the trace-time
  DELTA bits from ordinary coast cells and puts the label on the regions that
  actually carry a fan. A marked region also loses a competing FLOODPLAIN bit.
  Generation and load both call it, so a map label always promises a branching
  mouth and the two features cannot overlap even when a fan reaches inland.
- In `GeneratedHydrology::buildReaches`, each reach ending in the sea forks
  once. The last land region gives the shoreline; the fork sits one fan length
  inland of it, and the fan grows back toward the mouth. Four to seven shallow
  distributary spans spread over a 24–40 m half-width, with radii widening
  from about 2.5–4.5 m at the fork to at least 1.6 m at the mouth. Their
  seaward ends sit past the first wet station and are nudged further out when
  a coast bend would leave an end on dry land.
- A branch's water level is projected from its seaward distance from the
  fork, not from progress along that branch. Every distributary at one
  cross-section therefore shares a surface with the trunk and reaches sea
  level exactly at the shoreline. `riverAt` clamps the trunk to the same fan
  surface inside the delta, and the clamp continues through the fan's seaward
  mouth margin: the reach may run several tiles past the first wet station,
  and ending the clamp at a fixed four-tile edge lifted that tail back to the
  old river level, showing a vertical water wall offshore. The alluvial bank
  between branches stands at least one whole block above that integer surface,
  so a delta cannot leave a sheet of water flush with its plain or a vertical
  wall at the coast.
- Every channel in a region that owns a fan uses the one-metre distributary
  depth, including the trunk just inland of the fork. Delta channels are
  depositional: `carve` raises a low natural pocket under the bed to the
  shallow channel profile and fills dry ground between branches up to the
  bank. A deep inherited trunk slot or natural pit would otherwise fill to the
  local waterline and appear as a tall standing water column beside the plain.
- The branches are ordinary spans of the parent reach, so detailed water,
  unloaded queries, `riverAt`, carving and the reservoir ledger need no new
  path. They inherit the reach id and stage, and surface ice or edits treat
  them as part of that river.
- A `DeltaFan` record stores the fork, seaward direction, length, half-width,
  fork stage, reach and seed. `carve` lowers the land between branches to the
  fan bank, producing one low alluvial plain instead of isolated strips. A
  16-tile bucketed index keeps the fan lookup O(1) on the common path. The fan
  records are appended to the saved river-profile cache, so a reload replaying
  `RCHS` rebuilds the same channels and plain without rebuilding reaches.
- `landform_delta_spreads_distributaries_and_excludes_floodplain` uses a
  six-region synthetic coast with a DELTA mouth. It checks separate wet strips
  with dry gaps through the fan, channel depth at most two blocks, the lowered
  plain, a profile-cache replay, the 41 gate and that deliberately overlapping
  flags produce no floodplain owner. A probe over the saved world reported
  here found every river column in the delta region at depth 2 or less and no
  adjacent river surfaces differing by more than one block (a 12-block column
  and a five-block wall before these two changes).
  `landform_floodplain_selection_is_rare_and_gentle` now uses seed `2` on a
  64×64 map: 170 river regions, 29 relabelled delta regions, at least one fan,
  one inland floodplain and zero overlap.

### Cliff landmarks (generators 44–47)

`WorldMeta::CliffVersion` (44) introduced the floor/roof column model and a
first per-edge roof. `WorldMeta::CliffLandmarkVersion` (45) replaces that
shape with one cliff landmark per 3×3 region cell: a rotated ridge that rises
gradually from low ground to an overhanging tip instead of lifting a whole
region edge into a box. Worlds saved at 43 keep the old cliff lift; worlds
saved at 44 keep the per-edge roof and their generated chunks. Generator 46
reshapes the cell landmark. Worlds saved at 45 keep their original cliff
spans and use the updated distant mesh.

- Cliff sites are chosen one per 3×3 region cell. The cell's centre region
  carries `FeatureMask::CLIFF`; a 22% deterministic roll activates a cell. A
  cell is skipped when its centre is water, shore, river, swamp, marsh, oasis,
  floodplain, lake or delta, or when any region in the cell is badlands, salt
  flat, plateau, crater, volcano, ice sheet or glacier. A ravine inside the
  cell keeps its macro shape but its old edge lift is suppressed there. Edge water is
  allowed: the ridge fades before the cell boundary, so it can stand beside a
  coast or lake without damming it.
- `TerrainSampler::cliffOwner` derives one owner from the cell's canonical
  start: a jittered centre, a rotated axis, a half-length of about 0.45–1.25
  regions, a half-width of about 0.40–0.47 of the cell span, and a rise of
  75–225 m in hills, 110–256 m in mountains and 45–135 m in plains, capped by
  the world band and a 256 m limit. The owner is cached per cell.
- `TerrainSampler::cliffLandmarkAt` builds a wide grounded ridge that rises
  and tapers along its axis inside the 3×3 cell. In generator 46 the axis is
  about 1.8–2.4 regions long. The underside rises away from the floor around
  the middle, and the shoulders end wherever they meet that underside.
  The resulting overhang tapers to a narrow elevated point with ordinary
  ground beneath it. Generator 45 uses its original 12-tile lip.
- Stepped LOD draws the exposed faces of the same floor and roof intervals
  as the chunks. Coarser patches share a four-tile grid around the cliff
  footprint for the floor, roof and sides, with joins to the surrounding smooth
  terrain. Comparing occupied intervals on both sides of each face keeps
  the recess open from the front and below. LOD samples the floor's own
  substrate beneath the lip. From generator 47, ground next to a suspended
  roof uses the slope of the ground beneath it for soil retention, so a
  roof edge does not strip a border of soil from the surrounding terrain.
- Generators 86 (torus) and 87 (sphere) retain the grass overlay on eligible
  dry topsoil under the lip. Both meshes sample the floor's soil, slope and
  waterline independently of the cap. At the edge of the overhang, grass
  density follows the neighbouring floor. Regenerated terrain gets the
  correction in existing worlds too. Saved tiles keep their recorded cover.
  The underside stays bare rock. This does not change plant growth rules.
- Ordinary trees stay off the cantilevered cap: their roots need solid
  substrate and would otherwise hang through the thin roof. Trees still grow
  on the solid first half and the neighbouring ground.
- The column model from generator 44 is unchanged:
  `ColumnGenerationInput::surface_y` is the highest walkable ground,
  `floor_y` the ordinary ground/seabed, `roofUnderY` the inclusive underside
  and `waterBedY()` the single water/soil bed. `LocationGenerator` fills the
  floor and solid support, leaves the tip recess open, fills water above the
  floor to its real level and keeps air between that water and the roof.
  `LocationGenerator::columnBlock` and `ColumnGenerationInput::solidAt` feed
  chunk fill, edit baselines, meshing, collision and synthetic neighbours.
- `TerrainSampler::heightsAt` reports the top surface, so `SurfaceSampler`,
  terrain LOD and the far silhouette see the ridge. LOD water uses
  `SurfaceSampler::groundBed`; the sky heightmap records the top as opaque, so
  direct light is blocked under the tip and available beside it. A mined roof
  lowers the edited ground and restores direct sky on reload.
- `ChunkManager` adds `TerrainTuning::CliffMaxRise` to the slab bound of a
  region whose 3×3 neighbourhood carries the new centre flag, so the tip
  survives culling. Generator-45 worlds no longer apply the old CLIFF
  `cliffLift`; worlds saved before generator 48 keep the old `RAVINE` lift
  outside active cliff cells.
- Automated cases: `terrain_cliff_landmark_ridge` (a 6×6 cell rises gradually,
  has a solid support and a roof cap, and an unflagged control cell stays
  flat), `terrain_cliff_overhang_recess` (point versus chunk columns across an
  X seam and the vertical roof/floor seam),
  `terrain_cliff_overhang_water_gap` (floor → water → air → roof → sky),
  `terrain_cliff_version_gate_keeps_legacy_surface`,
  `sky_cliff_roof_blocks_direct_below` and
  `sunlight_cliff_roof_removal_restores_sky` (streamed roof removal with
  lateral light from the opening). `landform_cliff_natural_seed_probe` checks
  a natural seed. `terrain_cliff_arrow_attached` checks the new tip's taper
  and face connectivity. `lod_cliff_cap_has_underside` checks floor, roof,
  underside and an unobstructed front at spacings 1, 2, 16 and 64. It also
  checks that the cliff foot keeps its soil in point and chunk generation
  and that the LOD floor uses its own soil material.
- Natural fixture: seed `90`, 24×24 regions, flags six CLIFF regions. The
  first is `(1,7)`. Generator 45 gives it 145 overhang columns. In generator
  46, all 7,078 overhang columns in that cell connect by faces to grounded
  rock. Vulkan captures at the tip near `(149, 448, 827)` show the narrow
  crest and exposed underside from 170 m in front and 175 m off to the side,
  after the LOD queue drains. The synthetic ridge fixture is the 6×6 world
  with the centre region `(1,1)` flagged. The floor/roof water fixture uses a
  manual column with floor 400, roof underside 500, roof top 520 and waterline
  420.

### Ravine landmarks (generator 48)

`WorldMeta::RavineLandmarkVersion` (48) replaces the old RAVINE edge lift with
a bounded dent line. Worlds saved at 47 keep their raised region border and
generated chunks; generator 48 ignores that lift and never adds the old
`RavineDrop` step.

- One six-region cell is a ravine candidate with a 22% deterministic roll. The
  candidate crosses two to five regions in a single row, along X or Z, in
  either direction. The centreline curves by up to 26 tiles but stays inside
  that row, so one captured halo always contains the whole strip.
- A site is chosen only when its first region is hills, mountains or peak and
  its last region is plains (preferred) or lower hills at least 24 m below the
  start. Every member must be continental dry land above sea level, away from
  the coast, rivers, lakes, deltas, wetlands, oases, dune fields, relief
  landmarks, volcanoes, permafrost and ice. These checks scan every possible
  row, direction and length in the cell, so a real upland-to-lowland
  transition is not missed by a single random layout roll.
- The chosen layout is stored as a compact selector in the new `Region::ravine`
  field on every member region, next to `FeatureMask::RAVINE`. The sampler
  decodes the same selector from any member in its halo; no world-wide owner
  list is needed. [Format 6](feature-sets.md) stores one selector and its
  member indices in `FINS` and restores them before terrain sampling.
  The old `RGNS` v3 layout is retired.
- The dent is 20 m deep below the *local* ground, so it keeps roughly the same
  depth while the strip descends from upland into the plains. A cross-section
  is a flat floor (3–5 tiles half-width), a steep wall band (4–7 tiles) and an
  untouched rim. Both ends ramp back to grade: the head fades
  in over 28–44 tiles and the plains mouth out over 48–72 tiles, so the mouth
  exits cleanly instead of ending in a wall. Low noise breaks up the wall and
  floor without moving the line.
- The shape is applied in `TerrainSampler::normalHeightsAt` after volcanoes and
  the bounded landforms but before hydrology carving. Point samples,
  `columns()`, terrain LOD, collision and distant silhouette therefore agree.
  A new world no longer excludes a whole RAVINE region from natural surface
  ramps; the existing slope rule still keeps ramps off the steep walls.
- The layout search runs once per six-region cell while the map is generated.
  Sampling uses two bounded noise lookups only inside a strip and adds no
  per-voxel field; unflagged worlds pay one version check.
- Natural fixture: seed `90`, 48×48 regions, generator 48. It flags 13 ravine
  regions. The first strip is `(19,14)` through `(22,14)`, four regions long.
- Automated cases: `ravine_candidates_are_bounded_regions`,
  `terrain_ravine_dent_line_and_grade_exit`,
  `landform_ravine_natural_seed_probe` and the extended
  `world_map_roundtrip` selector check.

### Slice 8: vegetation flags and mangroves (generator 49)

`WorldMeta::VegetationFlagsVersion` (49) is the gate for the four density
flags and the coastal mangrove. Worlds saved at 48 keep their generated
cover, plant/tree candidates, growth and surface.

- Generator 50 gives each region with vegetation an independent 0.1% roll
  for a burned area and for a dead-zone start. Dead zones form 1×1 to 3×3
  squares of regions, wrapping across map seams. A square shrinks to fit
  vegetated land and keep a one-region gap from other dead zones. A start
  is skipped when even a 1×1 square cannot fit. Saved maps keep their flags.
- `world/generation/vegetation_flags.hpp` turns `DENSE_FOREST`, `CLEARING`,
  `BURNED_AREA` and `DEAD_ZONE` into continuous local weights. A flag is
  still a region label, but its signed distance to the flagged set uses the
  nearest wrapped image of the surrounding 3×3 regions, a 34–46-tile border
  blend and a noise-warped edge. This is the same "one local modifier per
  candidate site" rule for generated trees, ground cover, flora, germination,
  background regrowth and effective soil quality.
- `World::vegetationAt` and `TerrainNeighborhood::vegetationAt` are the
  shared lookups. The effective column quality is the baseline field with:
  dense forest raising it toward 100 (75 minimum); clearing capping it at 50;
  a dead core collapsing almost every column to 0 with sparse high-frequency
  survivors and a perimeter fade. Burned areas keep their natural quality:
  ash is a surface change, not a fertility change.
- Density modifiers are local and strongest by precedence: dead core, then
  burned scarcity, then clearing restrictions, then dense forest. Dense
  forest raises tree density and deliberately tightens spacing when the
  candidate probability is already saturated. Clearing keeps grass and low
  plants but strongly suppresses trees and woody flora. Burned areas keep
  trees and foliage permanently sparse. Dead cores establish no ordinary
  trees, understory or grass, while the stored quality baseline survives
  underneath the suppressed cover.
- Burned ground gets sparse ash patches (`blocks.ash`, a new data file
  appended to the block manifest so existing ids stay put). Ash replaces the
  exposed topsoil block; a subset of ash patches raises the ground by one
  block. The bump is part of `heightsAt`, so chunks, distant LOD, collision
  and generated edit baselines agree. Ash patches force a minimum one-metre
  soil layer so their own one-block relief does not strip the burned ground
  to rock.
- `trees.mangrove` uses a new `mangrove` form: a low broadleaf crown on the
  shared decurrent skeleton plus arching stilt roots that reach the bed. It
  places on warm, humid coastal margins and shallow water (depth 0–3 tiles,
  salt or fresh), with `water.required` and `allow_underwater` placement.
  The tree anchor is the bed, water stays in the cells around the roots and
  ordinary dry-tree rules are unchanged. The species is gated to generator
  49, so older worlds do not grow mangroves in recreated chunks.
- New assets: `foliage.mangrove_leaf`, `foliage.bark_mangrove`,
  `materials.mangrove_wood`, `blocks.mangrove_wood` and `materials.ash`.
  Their textures were generated once with a temporary Python script
  (`mangrove_leaf*`, `mangrove_bark*`, `ash*`); the maintainer can replace
  the images without touching definitions.
- Automated cases: `vegetation_flags_quality_cap_floor_and_dead_core`,
  `vegetation_flags_mangrove_water_habitat_and_roots`,
  `vegetation_flags_burned_area_places_sparse_ash_and_bumps`,
  `vegetation_flags_change_tree_candidate_counts` and
  `vegetation_flags_natural_seed_mangrove`. The natural fixture is seed `90`
  on a 24×24 map: it flags one mangrove region, `(7,12)`, which generates
  27 mangrove trees. That region is hot and humid (`40.8 °C`, humidity
  `0.78`) and is classed as Scorching, so the species accepts Scorching as
  well as Tropical and Subtropical coasts.
- Still to be done when the corresponding systems land: tree regeneration
  and recruitment must call `vegetation::treeFactor` at the candidate site;
  flora spread/germination already does. Canopy shade must keep the dense
  forest's extra understory in suitable gaps and must not re-enable plants
  in dead cores. The current code deliberately leaves both hooks visible
  rather than inventing a second density rule.

### Still manual due to headless environment

A display is unavailable here, so the horizon silhouette, summit detail/LOD
hand-over, benchmark and wetland visuals were not inspected. At runtime,
frame a flagged site from outside the cone and from inside the bowl after
breaching the rim; walk a marsh from open water to a wooded hummock; follow a
floodplain reach across two flagged regions; and stand on a wet ramp at a
shoreline to check the clipped water top and sides. Stand on the low plain of
a delta and look over several branch mouths from both sides to confirm the fan
reads as one branching river mouth and that the delta immediately hands over
to the inland floodplain. Also inspect a salt pan from its rim to confirm it
reads as a lowered, irregular crust rather than a round plateau, and that no
tree stands on the crust. For a cliff, view it side-on from the low ground and
across water to confirm the ridge rises gradually from the low start to the
high tip, that the tip cap overhangs a visible support wall and underside, and
that trees stand on the walkable crest; stand under the tip and look up, then
mine the roof over the probe and confirm direct sky returns. The generator-45
visual check and a side-on screenshot are still unverified.

The ravine visual check is also unverified: on natural seed `90` (48×48) walk
the strip from `(19,14)` to `(22,14)`, look along it from the high end, and
confirm the floor stays a narrow line at a similar depth below the rim before
it rises cleanly to grade at the plains mouth.

The generator-49 vegetation visuals are unverified headlessly. On a new
world, walk through a dense stand, a clearing, a burned patch and a dead
core; confirm the dense understory is visibly thicker, the clearing stays
open to grass, ash patches replace the burned topsoil with occasional
one-block piles, and the dead core is bare while its perimeter thins out.
At a warm coast or river mouth, check a mangrove from the bank and from
shallow water: the low crown should sit above the waterline, the stilt roots
should meet the bed, and the water should remain around them. Replace the
temporary mangrove and ash textures with the maintainer's art when ready.

### Timing note

With this build on the development machine (4 workers for world jobs), the
unflagged control scenes measured `lod_benchmark` at 244 patches,
56.6 MiB actual, `build_seconds=3.714`; `flora_benchmark` with 1024 ready
chunks and 16 layers reported `p95=0.138 ms`, `max=0.164 ms`,
`flora_update_us_per_layer=0.9`. A re-run of the same control on this working
tree measured `build_seconds` 5.27 for generator 37 and 3.23 for `--legacy`;
the scene has no landform flags, so the wetland owner path only pays a version
check there and the difference is the natural-shape baseline, not pocket
refinement. These are the same synthetic control scenes,
so they do not include volcano geometry; the volcano path only runs in
flagged regions. The synthetic `lod_benchmark` scene still flags CLIFF every
eleven regions; under generator 45 only cell-centre flags activate the new
landmark. Repeated runs measured `build_seconds` around 5.1–6.6 and 57.3 MiB
actual, against about 3.0 s for the same scene forced through `--legacy`.
Variance between runs was high, and the scene is not a natural cliff
distribution; the difference is the per-column ridge/roof/floor sampling and
the bounded LOD underside grid.

### Dry lowlands and landmark clearance (generator 51)

After hydrology, a region whose elevation is below sea level becomes a
`Depression` if it contains no ocean, refined lake or river water. It loses
its coral reef flag and appears sandy brown in the map preview. Save loading
recovers the original elevation class for hydrology and bedrock placement.

Salt pans and cliffs require their entire generation cell to be clear of
mapped water, wetland features, refined lake footprints and channels. The
water check extends 16 tiles past the cell and wraps across both map seams.
A rejected pan loses all its member flags and restores their elevations
before hydrology is rebuilt.

### Crater frequency (generator 52)

Eligible regions roll a crater at 0.5%, the same rate as plateaus. If a
world rolls no viable crater, the lowest seeded roll among eligible unused
sites supplies one. The fallback keeps the river and overlap checks.

### Barren depressions and marine bedrock (generator 53)

A dry former seabed exposes its rock and has no generated ground cover,
plants or tree anchors. Eligible dry regions roll a 15% chance for a small
salt pan, three times the ordinary salt-pan roll. The pan cuts a flat floor
into the basin and caps it with one block of salt crust. Its rim fits inside
the region. Generation checks for ocean, lakes and channels before selecting
a pan and again after rebuilding hydrology. The saved floor level is shared
by terrain and hydrology when the world reloads.

The map adds refined river coverage on low land and where the coarse route
has no direction. A blue preview square contains at least one tile of actual
river water. Hovering a region reached only by refined water shows the River
label. A region carrying river water cannot become a depression.

Marine rock contacts use periodic terrain noise to wind between regions,
including across both map seams. The same neighboring strata determine
exposed and buried rock, distant terrain materials and aquifer lookup.
Worlds saved with earlier generator versions keep their original terrain.

### Shared rock strata and general contacts (generator 91)

`WorldMeta::RockStrataVersion` (91) replaces independent per-region random
rock stacks with one persistent stratigraphy. Global bands are generated from
absolute world Y with the same deterministic thickness sequence everywhere.
Each band picks its rock from the world-space geology fields at the region
centre, so nearby regions select the same rock at the same Y and a rock such
as limestone forms broad noise-regulated clusters instead of changing across
every region border. Metamorphic transforms also use the absolute Y datum,
and contiguous equal bands are merged to keep the stored stack compact.

Dry land keeps its captured rock column too, and `TerrainNeighborhood::rockAt`
now blends every region contact. Within a 32-tile band the owner and adjacent
region columns are weighted like soil blending. A rotated value-noise field at
scale 21, with wrap seam blending and sphere direction sampling, selects one
contributing column per tile, so contacts interlock in organic noise-shaped
patches instead of square cells. Selecting a whole contributor stack keeps the
blend cheap and preserves each region's absolute strata. Volcano, salt-pan,
crater and ordinary bedrock contacts therefore mix both stacks underground
instead of meeting at a straight region wall. `SurfaceSampler::material` caches
the selected stack per tile.

Older saves are not given a compatibility path for this geology revision.
Automated cases: `layers_shared_absolute_strata_agree_across_regions` checks
same-Y agreement between neighboring regions and
`terrain_rock_contacts_blend_general_underground` checks dry-land underground
mixing across a volcano contact; the existing marine contact and seam cases
also cover the blended lookup.
