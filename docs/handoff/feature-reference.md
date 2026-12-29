# Gate A reference log

The clean starting revision was `fb08e705eb77a304bd26b83462f31be3a093427b`.
Only the plan changed since 9ca028d. The Git tree for assets was
`35820023af7b6c27c8a86185801a5e524d697546`. Local Release build on x86_64
Fedora used Clang 22.1.8, CMake 4.4.0, Ninja, C++20, -O3 -DNDEBUG, DEV_BUILD
and BUILD_TESTING on. Both generators are 92. Torus uses projection 0,
SphereOctahedral uses 1. Keep the original source and assets together.

## Placement inventory for fresh generation

T8 and S8 denote seed 20261212 at 8×8 on Torus and Sphere respectively.
They exercise the pipeline, **not** every positive branch. T64 and S64
denote the same seed at 64×64 for discovery. Rows identify where to look
for coverage, not proof that the feature occurs. Use canonical z then x.
Climate, height, humidity and river strength are float, metre heights,
distance and shared levels are int. Hash rolls use double with the uint32
feature seed XOR the indicated four ASCII bytes unless specified.

| Order | T8, T64 • world_generator.cpp | S8, S64 • sphere_generation.cpp |
|---|---|---|
| 1 | Clear flags during height generation. Classify climate and trace rivers before generateFeatures. Water includes shore. | Clear during atlas construction. Use ocean mask after climate and oriented rivers. |
| 2 | Per region apply climate, dunes, salt, badlands, relief, volcano, clearing, reef, density and aquifer survey in that order. | Climate and forest pass first. Water exits after ice and reef. Then separate salt, badlands, relief, volcano and wetland passes. |
| 3 | Crater fallback, relief volcano veto, rare vegetation, ravines, cliffs, wet veto, glaciers, salt levels. | Same fallback and veto, no rare vegetation rolls. Ravines, clipped cliffs, glaciers, salt levels. |
| 4 | Above 512 on either axis preflight hydrology. Remove wet cliffs and conflicting salt provinces, rebuild until stable, add depression pans. | Refine hydrology then remove wet cliffs. No Torus salt retry loop. |
| 5 | Relabel deltas then classify standing water before final preview. | Same order with aquifer oasis exception. |

### Writers and downstream effects at version 92

Each shared row applies to both fixture pairs above unless qualified.
Read the ordered table first. All flags also feed the map codec, preview
stage and region inspection via region_enum_maps and create_world_state.
The two terrain paths to check are TerrainSampler and SurfaceSampler.

| Feature | Selection, ownership and subsequent reads |
|---|---|
| ICE_GRAVE | Baseline °C < -15 in Torus candidate rows or sphere polar caps. Set vegetation NONE. ice_grave supplies column weight, cooling, deep ice and snow. |
| SEA_ICE | Water below -5°C. Cold surface ice and dry landmark exclusions. |
| ICE_SHEET | Water below -15°C, stacks with SEA_ICE. Ice depth and cliff exclusion. |
| CORAL_REEF | Water above 20°C. Flora still needs suitable ocean columns. Dry depression conversion clears all three water flags above including reef. |
| PERMAFROST | Nonwater below -5°C and humidity < .6f. PERM landmark substrate. |
| BEACH | Plains at water distance 1 above -5°C. Inspect soil and rock feature filters. |
| DESERT_DUNES | Plains/hills ≥18°C, humidity < .3f. Torus tileable float noise at seed offsets 13.37f, 7.91f divided by 320 > .35f. Sphere direction field at 11.5 > .35. Sets vegetation NONE, changes soil threshold and oasis eligibility. |
| CLEARING | Forest with field strictly between .6f and .7f. Torus tileable float noise at scale 80, sphere reuses double dune field. vegetation_flags blends across edges. |
| DENSE_FOREST | Forest above .7f humidity without clearing. Same blend. |
| BURNED_AREA | T only, nonempty vegetation, BURN < .005, clears dense. Ash field. |
| DEAD_ZONE | T only, independent DEAD < .005 with same eligibility and removal. Both rare bits may coexist. Assert both absent on S. |
| SALT_FLATS | SALT five-region cells, .05 chance. Torus centre above 10°C and humidity < .50f, veto badlands centre and wet cell. Record shared landform_level_m on members, lower interior heights. Recheck after water, inspect blocks.salt_crust. |
| BADLANDS | BADL .20 provinces, dry nonriver members. Both dry families block ordinary relief and aquifer competition. Recover cluster by cell, check partial sphere cells. |
| PLATEAU | PLAT < .005, hills with .58f < height < .70f. Owner flag, river square veto, compare footprint overlap. |
| CRATER | CRAT < .005 on relief land, wins simultaneous plateau. Missing-site fallback keeps first lowest eligible roll in canonical order. Check bowl and pool. |
| VOLCANO | Eligible owner above .88 in province or .9995 elsewhere. Torus pre-draws one uniform float per region from mt19937(feature_seed), Sphere hashes VLCS. Remove cones overlapping relief. VOLC geometry feeds vents, basalt, lava owner, chunk_lava and preview summit. |
| OASIS | Survey top 20 m, dune saturation > .20f and OASI < .02. Also added by actual dune lakes. Pond and bank queries. |
| SWAMP | Saturation > .28f with humidity > .40f, cluster strength > .60. SWAP wet core. |
| MARSH | Saturation > .18f or swamp fringe, cluster minimum .05 inclusive. MARS shallow water. |
| RAVINE | RAVS .22 per six-region cell. Store uint16 strip selector on each of 2–5 members. Recover rotated image for terrain. |
| CLIFF | CLIF .010 cell chance, centre owns 3×3 ridge. Check wet and landmark vetoes, roof underside, floor soil and bounds. |
| GLACIER | Interior owner below -5°C, no conflicting feature or river in 3×3. GLSE roll below .025 coast, .002 submerged, otherwise .004 + .014 smooth(relief/85). Earlier owner within ±3 wins. Raised ice geometry. |
| DELTA | Clear then mark actual fans in relabelDeltas. Check hydrology and shoal queries. |
| LAKE | Nonsea coverage ≥ 128²/8 except existing sphere oasis. Preview water uses ≥ 128²/2 or sea. Dry low nonocean with zero coverage becomes depression with vegetation NONE. |

## Replay audit still required

SaveCatalog loads stored regions for formats 4–5. Do not rerun fresh placement
to emulate old worlds. Before 88 GLACIER also gets ICE_SHEET. Hydrology
rebuild starts at T14 or S59. Track branch boundaries in world_meta.hpp,
especially T29–32 ice, wrap and volcano, 34–48 landforms, 49–50 vegetation,
S56–65 projection through wetlands, 68–84 depression through crater pools,
88–90 glacier and polar caps, 91 rock strata and 92 ground cover.

Outstanding inventory work includes legacy fixture IDs per branch, individual
geometry salts, tie and bound calculations, indirect material and preview
readers, and positive site coordinates per family. No extraction is authorized
by this initial inventory alone.
