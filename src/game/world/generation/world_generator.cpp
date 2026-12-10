#include "world/generation/world_generator.hpp"

#include <bit>
#include <deque>
#include <iostream>
#include <span>
#include <stdexcept>
#include <tuple>

#include "core/geometry.hpp"
#include "core/measurement.hpp"
#include "core/profiling.hpp"
#include "generation/perlin_noise.hpp"
#include "serialization/data_storage_api.hpp"
#include "world/generation/height_profile.hpp"
#include "world/generation/ice_grave.hpp"
#include "world/generation/landforms.hpp"
#include "world/generation/layers_generator.hpp"
#include "world/generation/soil_generator.hpp"
#include "world/generation/terrain_sampler.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/preview/preview_river_clip.hpp"
#include "world/save/world_meta.hpp"

namespace {
double featureRoll(int x, int z, uint32_t seed, uint32_t salt) {
    return SoilGenerator::unit(x, z, seed ^ salt);
}

// A floodplain is a low alluvial bench, not a river terrace. Keep it on
// lowland reaches whose neighbouring regions do not climb or drop sharply.
constexpr float FloodplainNeighborHeightLimit = .04f;
constexpr double FloodplainChance = .20;
constexpr uint32_t FloodplainSalt = 0x464c4f44u;  // "FLOD"
// A floodplain must fit across its valley. If the local cross-section already
// rises or falls by more than this, the river stage would sit on a pedestal
// or need a levee against the hillside.
constexpr double FloodplainCrossSectionLimit = 3.0;
// Plateaus and craters are rare broad landmarks. Their footprint may
// span a 3x3 region square, so a site is rejected when any region in that
// square carries a river.
constexpr double PlateauChance = .005;
constexpr double CraterChance = .005;
constexpr uint32_t CraterSalt = 0x43524154u;
// Cliffs are one landmark per 3x3-region cell, not a hairline on every steep
// region border. A cell may be empty; the selected ridge fades before its
// edges. The old normalized 0.25 height test (roughly 400 m) almost never
// passed.
constexpr double CliffCellChance = .010;
constexpr uint32_t CliffSalt = 0x434c4946u;  // "CLIF"
// One ravine strip is chosen per active six-region cell from the layouts that
// actually start in upland and end lower. This salt picks among valid layouts.
constexpr uint32_t RavineSelectSalt = 0x52415653u;  // "RAVS"
// A dune region with a saturated aquifer is not automatically an oasis. Only
// about one in fifty carries one, so a desert usually has no water and its few
// oases read as landmarks rather than scattered ponds.
constexpr double OasisChance = .02;
constexpr uint32_t OasisSalt = 0x4f415349u;       // "OASI"
constexpr uint32_t DepressionSalt = 0x4453414cu;  // DSAL
constexpr double BurnedAreaChance = .005;
constexpr double DeadZoneChance = .005;
constexpr uint32_t BurnedAreaSalt = 0x4255524eu;  // "BURN"
constexpr uint32_t DeadZoneSalt = 0x44454144u;    // "DEAD"

Vec2i flowDelta(RiverFlowDirection flow) {
    switch (flow) {
        case RiverFlowDirection::NW:
            return {-1, -1};
        case RiverFlowDirection::N:
            return {0, -1};
        case RiverFlowDirection::NE:
            return {1, -1};
        case RiverFlowDirection::E:
            return {1, 0};
        case RiverFlowDirection::SE:
            return {1, 1};
        case RiverFlowDirection::S:
            return {0, 1};
        case RiverFlowDirection::SW:
            return {-1, 1};
        case RiverFlowDirection::W:
            return {-1, 0};
        case RiverFlowDirection::NO:
            break;
    }
    return {0, 0};
}

// Height span across the river at a region centre, perpendicular to its flow.
// The river route visits region centres, so this sees the valley the flood
// bench would be cut into without letting the reach's own downhill grade
// disqualify an otherwise flat site. Features are excluded because they are
// still being selected while this probe runs.
double floodplainCrossSectionRelief(const World &world, const Region &region) {
    const Vec2i along = flowDelta(region.river.flow);
    if (!along.x && !along.y) return 0;
    const Vec2i across{-along.y, along.x};
    const double length = std::hypot(double(across.x), double(across.y));
    const double ux = across.x / length, uz = across.y / length;
    const auto data =
        TerrainNeighborhood::baseCapture(world, region.coord, false);
    TerrainSampler base(data, false, true);
    const double cx = (region.coord.x + .5) * TerrainTuning::RegionX;
    const double cz = (region.coord.y + .5) * TerrainTuning::RegionZ;
    int low = std::numeric_limits<int>::max();
    int high = std::numeric_limits<int>::min();
    for (int step : {-2, -1, 0, 1, 2}) {
        const double x = cx + ux * step * 20.0;
        const double z = cz + uz * step * 20.0;
        const int y = int(std::floor(base.baseHeight(x, z)));
        low = std::min(low, y);
        high = std::max(high, y);
    }
    return double(high - low);
}
// A small pan stays inside its depression region. Keep mapped water and
// even the dry banks of refined channels out of that footprint.
bool depressionPanIsDry(const World &world,
                        std::span<const uint16_t> lakeCoverage, int x, int z) {
    constexpr int Side = WorldWrap::RegionSize;
    const auto &hydro = *world.hydrology;
    const int i = z * world.width + x;
    const int tx = x * Side, tz = z * Side;
    return hydro.candidateBody(i) != GeneratedHydrology::Sea &&
           lakeCoverage[i] == 0 && !hydro.regionHasOcean(i) &&
           !hydro.hasChannel(tx, tz, tx + Side, tz + Side);
}

// A landmark may shape several regions. Keep its full cell dry and
// leave a tile buffer around it, including across both wrapped map seams.
bool removeWetLandmarks(World &world, std::span<const uint16_t> lakeCoverage,
                        const std::function<bool()> &shouldCancel) {
    const auto wrap = world.wrap();
    const int w = world.width, h = world.height;
    const auto index = [&](int x, int z) {
        return size_t(wrap.wrapRegionZ(z)) * w + wrap.wrapRegion(x);
    };
    const auto pocketFeatures = FeatureMask::FLOODPLAIN | FeatureMask::SWAMP |
                                FeatureMask::MARSH | FeatureMask::OASIS;
    const auto wetFeatures =
        pocketFeatures | FeatureMask::LAKE | FeatureMask::DELTA;
    constexpr int Side = WorldWrap::RegionSize;
    constexpr int Clearance = 16;
    std::vector<int8_t> wet(world.regions.size(), -1);
    const bool continental =
        world.generatorVersion >= WorldMeta::WideRiverVersion &&
        std::max(w, h) > 512;
    const auto wetAt = [&](int x, int z) {
        const size_t i = index(x, z);
        auto &cached = wet[i];
        if (cached >= 0) return cached != 0;

        const auto &region = world.regions[i];
        const int tx = x * Side, tz = z * Side;
        cached = region.land_height_m < SEA_LEVEL_Y ||
                 region.river.flow != RiverFlowDirection::NO ||
                 region.hasFeature(wetFeatures) ||
                 (continental && world.hydrology &&
                  world.hydrology->mayHaveStandingWater(int(i))) ||
                 (!continental && !lakeCoverage.empty() &&
                  (lakeCoverage[i] != 0 ||
                   world.hydrology->hasChannel(tx, tz, tx + Side, tz + Side) ||
                   world.hydrology->regionHasOcean(int(i))));
        return cached != 0;
    };
    const auto nearWater = [&](int x0, int z0, int x1, int z1) {
        const int halo = continental ? 1 : 0;
        for (int z = z0 - halo; z < z1 + halo; ++z)
            for (int x = x0 - halo; x < x1 + halo; ++x)
                if (wetAt(x, z)) return true;
        if (continental || lakeCoverage.empty()) return false;
        for (int z = z0 - 1; z <= z1; ++z)
            for (int x = x0 - 1; x <= x1; ++x) {
                if (x >= x0 && x < x1 && z >= z0 && z < z1) continue;
                const auto &region = world.regions[index(x, z)];
                // Clip the buffer to this region and query its canonical
                // tile coordinates, even when the buffer crosses a seam.
                const int tx = int(region.coord.x) * Side;
                const int tz = int(region.coord.y) * Side;
                const int left = tx + std::max(0, (x0 - x) * Side - Clearance);
                const int top = tz + std::max(0, (z0 - z) * Side - Clearance);
                const int right =
                    tx + std::min(Side, (x1 - x) * Side + Clearance);
                const int bottom =
                    tz + std::min(Side, (z1 - z) * Side + Clearance);
                if (!world.hydrology->uniformWater(left, top, right, bottom,
                                                   0) ||
                    world.hydrology->hasChannel(left, top, right, bottom) ||
                    (region.hasFeature(pocketFeatures) &&
                     world.hydrology->hasLandmarkWater(left, top, right,
                                                       bottom)))
                    return true;
            }
        return false;
    };

    bool removed = false;
    for (auto &region : world.regions) {
        if (shouldCancel()) break;
        const int x = int(region.coord.x), z = int(region.coord.y);
        if (region.hasFeature(FeatureMask::CLIFF)) {
            const auto cell = landforms::cliffCellAt(x, z, w, h);
            if (nearWater(cell.startX, cell.startZ, cell.endX, cell.endZ)) {
                region.removeFeature(FeatureMask::CLIFF);
                removed = true;
            }
        }
        if (!region.hasFeature(FeatureMask::SALT_FLATS)) continue;
        if (region.land == LandType::DEPRESSION) {
            if (!depressionPanIsDry(world, lakeCoverage, x, z)) {
                region.removeFeature(FeatureMask::SALT_FLATS);
                region.landform_level_m = INT_MIN;
                removed = true;
            }
            continue;
        }
        const auto cluster =
            landforms::clusterAt(landforms::ClusterFamily::SaltFlats, x, z,
                                 uint32_t(world.genSettings.feature_seed));
        const int x0 = cluster.cellStartX, z0 = cluster.cellStartZ;
        const int x1 = std::min(x0 + cluster.cellSize, w);
        const int z1 = std::min(z0 + cluster.cellSize, h);
        if (!nearWater(x0, z0, x1, z1)) continue;
        for (int rz = z0; rz < z1; ++rz)
            for (int rx = x0; rx < x1; ++rx) {
                auto &member = world.regions[index(rx, rz)];
                if (!member.hasFeature(FeatureMask::SALT_FLATS)) continue;
                member.removeFeature(FeatureMask::SALT_FLATS);
                member.landform_level_m = INT_MIN;
                member.land_height_m = HeightProfile::heightToY(member.height);
                member.land_height_sea_m = member.land_height_m - SEA_LEVEL_Y;
            }
        removed = true;
    }
    return removed;
}

void addDepressionSaltPans(World &world, std::span<const uint16_t> lakeCoverage,
                           const std::function<bool()> &shouldCancel) {
    for (auto &region : world.regions) {
        if (shouldCancel()) return;
        if (region.land_height_m >= SEA_LEVEL_Y ||
            region.hasFeature(FeatureMask::ICE_GRAVE | FeatureMask::SEA_ICE |
                              FeatureMask::ICE_SHEET | FeatureMask::GLACIER) ||
            featureRoll(region.coord.x, region.coord.y,
                        world.genSettings.feature_seed,
                        DepressionSalt) >= 3 * landforms::SaltFlatsChance)
            continue;
        if (!depressionPanIsDry(world, lakeCoverage, region.coord.x,
                                region.coord.y))
            continue;

        // A salt crust follows the existing dry ground. The final lake
        // surveys and channel stages stay valid when this material is added.
        region.land = LandType::DEPRESSION;
        region.addFeature(FeatureMask::SALT_FLATS);
        region.landform_level_m = std::max(1, region.land_height_m);
    }
}

}  // namespace

World WorldGenerator::generate(const WorldGenSettings &settings,
                               IAssets *assets,
                               std::function<bool()> shouldCancel,
                               PreviewStageSink progress) {
    ANYM_PROFILE_ZONE_NAMED("World generation/Generate");
    World &world = tempWorld;
    world.hydrology.reset();
    // The topology and generator version must be known before any pass runs:
    // terrain sampling, hydrology and feature selection all read wrap().
    // Shape invariants are applied once here; a sphere atlas is square and
    // records its projection convention independently of the generator.
    WorldGenSettings resolved = settings;
    resolved.applyShape();
    if (!validWorldDimensions(resolved.shape, resolved.width, resolved.height))
        throw std::runtime_error("invalid world dimensions for its shape");
    world.width = resolved.width;
    world.height = resolved.height;
    world.genSettings = resolved;
    world.setShape(resolved.shape);
    world.generatorVersion = WorldMeta::GeneratorVersion;
    // Sphere generation belongs to the topology-aware generation step. Until
    // then the mode stays hidden behind fixtures rather than producing a
    // half-supported Torus-shaped map.
    if (world.isSphere())
        throw std::runtime_error(
            "SphereOctahedral world generation is not implemented yet");
    workers = std::make_unique<BS::thread_pool<>>(
        std::clamp(std::thread::hardware_concurrency(), 1u, 12u));
    anym::measure::noteScalar("generation workers",
                              workers->get_thread_count());
    anym::measure::snapshot("generate start", world.memoryUsage().total());
    anym::measure::count("generation requested regions",
                         size_t(settings.width) * size_t(settings.height));

    if (progress)
        progress(preview_stage::waterFrame(settings.width, settings.height));

    {
        anym::measure::ScopedPhase phase("World generation/height",
                                         world.regions.size());
        generateHeight(settings, shouldCancel);
    }
    anym::measure::count("generation regions", world.regions.size());
    if (shouldCancel()) return {};
    {
        anym::measure::ScopedPhase phase("World generation/stage capture");
        if (progress)
            progress(preview_stage::capture(world, PreviewStageKind::Relief,
                                            progress.maxCellsX,
                                            progress.maxCellsY));
    }
    anym::measure::snapshot("after height", world.memoryUsage().total());
    {
        anym::measure::ScopedPhase phase("World generation/humidity",
                                         world.regions.size());
        generateHumidity(settings, shouldCancel);
    }
    if (shouldCancel()) return {};
    {
        anym::measure::ScopedPhase phase("World generation/temperature",
                                         world.regions.size());
        generateTemperature(settings, shouldCancel);
    }
    if (shouldCancel()) return {};
    {
        anym::measure::ScopedPhase phase("World generation/stage capture");
        if (progress)
            progress(preview_stage::capture(world, PreviewStageKind::Climate,
                                            progress.maxCellsX,
                                            progress.maxCellsY));
    }
    anym::measure::snapshot("after climate", world.memoryUsage().total());
    preview_river_clip::Inputs clips;
    clips.generation = progress.generationId;
    clips.cancel = progress.riverClipCancel;
    {
        anym::measure::ScopedPhase phase("World generation/rivers",
                                         world.regions.size());
        generateRivers(shouldCancel,
                       progress.publishRiverClips ? &clips : nullptr,
                       progress.maxCellsX, progress.maxCellsY);
    }
    if (shouldCancel()) return {};
    {
        anym::measure::ScopedPhase phase("World generation/stage capture");
        if (progress)
            progress(preview_stage::capture(world, PreviewStageKind::Waterways,
                                            progress.maxCellsX,
                                            progress.maxCellsY));
    }
    {
        anym::measure::ScopedPhase phase("World generation/features",
                                         world.regions.size());
        generateFeatures(settings, assets, shouldCancel);
    }

    if (shouldCancel()) return {};
    {
        anym::measure::ScopedPhase phase("World generation/stage capture");
        if (progress)
            progress(preview_stage::capture(world, PreviewStageKind::Biomes,
                                            progress.maxCellsX,
                                            progress.maxCellsY));
    }
    anym::measure::snapshot("after features", world.memoryUsage().total());
    // Keep the last coherent map visible while the long refinement pass runs;
    // this stage carries only its label.
    if (progress)
        progress(preview_stage::milestone(PreviewStageKind::Hydrology));
    if (progress.publishRiverClips && assets && !clips.crops.empty() &&
        !clips.stopped() && !shouldCancel()) {
        try {
            preview_river_clip::captureTerrain(clips, world, *assets);
            if (!clips.stopped() && !shouldCancel()) {
                anym::measure::noteScalar("river clip input bytes",
                                          double(clips.byteSize()));
                progress.publishRiverClips(std::move(clips));
            }
        } catch (...) {
            // Preview allocation or delivery can fail independently of
            // generation.
        }
    }
    std::vector<uint16_t> lakeCoverage;
    {
        anym::measure::ScopedPhase phase("World generation/hydrology total",
                                         world.regions.size());
        ANYM_PROFILE_ZONE_NAMED("World generation/Hydrology");
        if (std::max(world.width, world.height) > 512) {
            anym::measure::ScopedPhase preflight(
                "Hydrology/landmark screening");
            // Protect coarse shore and river corridors before paying for
            // their fine surveys. Keep terrain relief in the dry interior.
            world.hydrology = GeneratedHydrology::build(
                world, shouldCancel, false, true, true, true, true, true, true);
            if (!world.hydrology || shouldCancel()) return {};
            removeWetLandmarks(world, {}, shouldCancel);
            if (shouldCancel()) return {};
        }
        // Restoring a salt pan's original heights can move a shoreline or
        // change a spill saddle. Rebuild until the surviving flags and the
        // water geometry agree. Each retry removes at least one landmark.
        int rebuilds = 0;
        for (;;) {
            anym::measure::ScopedPhase build("World generation/hydrology build",
                                             world.regions.size());
            ++rebuilds;
            world.hydrology.reset();
            world.hydrology = GeneratedHydrology::build(
                world, shouldCancel, true, true, true, true, true, true, true,
                &lakeCoverage);
            if (!world.hydrology || lakeCoverage.empty() || shouldCancel())
                return {};
            if (!removeWetLandmarks(world, lakeCoverage, shouldCancel)) break;
            if (shouldCancel()) return {};
            anym::measure::count("hydrology rebuilds");
        }
        anym::measure::count("hydrology rebuilds total", rebuilds);
        addDepressionSaltPans(world, lakeCoverage, shouldCancel);
    }
    if (shouldCancel()) return {};
    anym::measure::snapshot(
        "after hydrology",
        world.memoryUsage().total() +
            (world.hydrology ? world.hydrology->memoryUsage().total() : 0));
    {
        anym::measure::ScopedPhase phase("World generation/relabel water",
                                         world.regions.size());
        // The river trace can touch the coast in several regions. Only a
        // region with a real fan may carry the Delta label on the map.
        landforms::relabelDeltas(world);
        // Candidate basins often refine to a smaller lake or none at all.
        // Label the regions holding a meaningful part of an actual lake.
        constexpr int RegionArea =
            WorldWrap::RegionSize * WorldWrap::RegionSize;
        world.previewWater.resize(world.regions.size());
        parallelRows(0, world.height, shouldCancel, [&](int z) {
            for (int x = 0; x < world.width; ++x) {
                const int i = z * world.width + x;
                const bool sea = world.hydrology->candidateBody(i) ==
                                 GeneratedHydrology::Sea;
                auto &region = world.regions[i];
                const bool low = region.land_height_m < SEA_LEVEL_Y;
                // A refined reach still owns water even when the coarse graph
                // has no direction for this region; keep it out of the
                // dry-basin label.
                const bool river = low && !sea && lakeCoverage[i] == 0 &&
                                   world.hydrology->regionHasRiverWater(i);
                if (low && !sea && lakeCoverage[i] == 0 && !river &&
                    !world.hydrology->regionHasOcean(i)) {
                    region.land = LandType::DEPRESSION;
                    region.vegetation = VegetationType::NONE;
                    region.removeFeature(FeatureMask::CORAL_REEF |
                                         FeatureMask::SEA_ICE |
                                         FeatureMask::ICE_SHEET);
                } else if (region.land == LandType::DEPRESSION) {
                    region.land = elevationLandType(region.height);
                }
                if (!sea && lakeCoverage[i] >= RegionArea / 8) {
                    region.addFeature(FeatureMask::LAKE);
                    // A real lake inside desert dunes is an oasis even when
                    // the regional dune mask would have hidden its bank
                    // vegetation.
                    if (region.hasFeature(FeatureMask::DESERT_DUNES) &&
                        !region.hasFeature(FeatureMask::OASIS))
                        region.addFeature(FeatureMask::OASIS);
                }
                world.previewWater[i] =
                    sea || lakeCoverage[i] >= RegionArea / 2;
            }
        });
    }
    if (shouldCancel()) return {};
    {
        anym::measure::ScopedPhase phase("World generation/stage capture");
        if (progress)
            progress(preview_stage::capture(world, PreviewStageKind::Final,
                                            progress.maxCellsX,
                                            progress.maxCellsY));
    }
    anym::measure::snapshot(
        "generate complete",
        world.memoryUsage().total() +
            (world.hydrology ? world.hydrology->memoryUsage().total() : 0));
    return std::move(world);
}

void WorldGenerator::generateHeight(const WorldGenSettings &settings,
                                    std::function<bool()> shouldCancel) {
    ANYM_PROFILE_ZONE_NAMED("World generation/Height");
    World &world = tempWorld;
    world.width = settings.width;
    world.height = settings.height;

    world.regions.resize(size_t(settings.width) * size_t(settings.height));

    const PerlinNoise noise(settings.height_seed);

    parallelRows(0, settings.height, shouldCancel, [&](int y) {
        for (int x = 0; x < settings.width; ++x) {
            Region &r = world.regions[y * settings.width + x];
            r.coord = {unsigned(x), unsigned(y)};

            float h = noise.getHeight(x, y, settings.width, settings.height);

            r.height = h;

            if (h < 0.5f) r.water_distance = 0;

            float waterLevel = 0.5f;
            float gap = 0.005f;

            if (r.height < waterLevel) {
                float t = r.height / waterLevel;  // 0..1
                r.height = t * (waterLevel - gap);
            } else {
                float t =
                    (r.height - waterLevel) / (1.0f - waterLevel);  // 0..1
                r.height = (waterLevel + gap) + t * (1.0f - (waterLevel + gap));
            }

            r.land = elevationLandType(r.height);

            if (r.height < 0.45f) {
                r.crust = CrustType::OCEANIC;
            } else if (r.height > 0.55f) {
                r.crust = CrustType::CONTINENTAL;
            } else {
                r.crust = CrustType::TRANSITIONAL;
            }

            r.land_height_m = HeightProfile::heightToY(r.height);
            r.land_height_sea_m = r.land_height_m - SEA_LEVEL_Y;
            r.energy = 0.0f;

            r.features = FeatureMask::None;
        }
    });
    if (shouldCancel()) return;

    std::queue<int> waterQ;
    for (int i = 0; i < int(world.regions.size()); ++i)
        if (world.regions[i].water_distance == 0) waterQ.push(i);
    computeDistanceToWater(world, waterQ, shouldCancel);
}

void WorldGenerator::computeDistanceToWater(
    World &world, std::queue<int> &waterQ,
    const std::function<bool()> &shouldCancel) {
    ANYM_PROFILE_ZONE_NAMED("World generation/Distance to water");
    int w = world.width;
    int h = world.height;

    // 2. BFS
    const int dx[4] = {1, -1, 0, 0};
    const int dy[4] = {0, 0, 1, -1};

    while (!waterQ.empty() && !shouldCancel()) {
        int cur = waterQ.front();
        waterQ.pop();

        int cx = cur % w;
        int cy = cur / w;

        for (int i = 0; i < 4; ++i) {
            int nx = (cx + dx[i] + w) % w;  // wrap X
            int ny = (cy + dy[i] + h) % h;  // wrap Z

            int ni = ny * w + nx;

            Region &ni_reg = world.regions[ni];
            Region &cur_reg = world.regions[cur];

            if (ni_reg.water_distance > cur_reg.water_distance + 1) {
                ni_reg.water_distance = cur_reg.water_distance + 1;
                waterQ.push(ni);
            }
        }
    }
}

void WorldGenerator::generateHumidity(const WorldGenSettings &settings,
                                      std::function<bool()> shouldCancel) {
    ANYM_PROFILE_ZONE_NAMED("World generation/Humidity");
    World &world = tempWorld;
    const int w = world.width;
    const int h = world.height;

    if (w <= 0 || h <= 0 || world.regions.size() != static_cast<size_t>(w * h))
        return;

    const PerlinNoise noise(settings.humidity_seed);

    auto wrapX = [w](int x) -> int {
        x %= w;
        if (x < 0) x += w;
        return x;
    };
    auto wrapY = [h](int y) -> int {
        y %= h;
        if (y < 0) y += h;
        return y;
    };

    auto heightToWaterMoisture = [](float height) -> float {
        if (height < 0.33f) return 1.00f;  // deep ocean
        if (height < 0.45f) return 0.95f;  // ocean
        if (height < 0.50f) return 0.85f;  // shallow water / coast water
        if (height < 0.51f) return 0.75f;  // beach
        return 0.0f;
    };

    // Диагональный ветер; можно потом менять сезонно или по широте.
    Vec2 windDir = {10.0f, -5.0f};
    const float windLen =
        std::sqrt(windDir.x * windDir.x + windDir.y * windDir.y);
    windDir.x /= windLen;
    windDir.y /= windLen;

    const float maxDist = 256.0f;

    // 1) Базовая влажность: шум + близость к воде
    parallelRows(0, h, shouldCancel, [&](int y) {
        for (int x = 0; x < w; ++x) {
            Region &r = world.regions[y * w + x];

            const float nx = static_cast<float>(x) / 120.0f;
            const float ny = static_cast<float>(y) / 120.0f;

            const float baseNoise =
                noise.fbmTileable(nx, ny, w / 120.0f, h / 120.0f);

            if (r.height < 0.5f) r.water_distance = 0.0f;

            const float d = static_cast<float>(r.water_distance);
            const float moistureFromWater = std::exp(-d / maxDist);

            // База: рядом с водой влажно, дальше суше, плюс мелкая
            // вариативность.
            r.humidity = moistureFromWater * 120.0f + baseNoise * 0.15f;

            // Если клетка сама вода — она всегда влажная.
            r.humidity = std::max(r.humidity, heightToWaterMoisture(r.height));
        }
    });
    if (shouldCancel()) return;

    // 2) Перенос влаги по ветру
    // Идём против ветра, ищем источник влаги, и постепенно ослабляем поток.
    const int MAX_STEPS = 128;

    parallelRows(0, h, shouldCancel, [&](int y) {
        for (int x = 0; x < w; ++x) {
            float moisture = 0.0f;
            float shadow = 1.0f;

            float fx = static_cast<float>(x);
            float fy = static_cast<float>(y);

            for (int step = 0; step < MAX_STEPS; ++step) {
                fx -= windDir.x;
                fy -= windDir.y;

                // wrap X and Z
                fx = std::fmod(fx, static_cast<float>(w));
                if (fx < 0.0f) fx += w;
                fy = std::fmod(fy, static_cast<float>(h));
                if (fy < 0.0f) fy += h;

                int sx = static_cast<int>(std::round(fx));
                int sy = static_cast<int>(std::round(fy));

                sx = wrapX(sx);
                sy = wrapY(sy);

                const Region &src = world.regions[sy * w + sx];

                // Источник влаги
                const float srcWater = heightToWaterMoisture(src.height);
                if (srcWater > 0.0f) moisture = std::max(moisture, srcWater);

                // Горы создают влажностную тень и постепенно выжигают поток
                if (src.height > 0.70f)
                    shadow *= 0.72f;
                else if (src.height > 0.65f)
                    shadow *= 0.86f;
                else
                    shadow *= 0.97f;

                if (moisture == 0.0f) continue;

                // dot product: насколько направление луча совпадает с ветром
                float dx = static_cast<float>(x) - fx;
                if (dx > w * 0.5f) dx -= w;
                if (dx < -w * 0.5f) dx += w;

                float dy = static_cast<float>(y) - fy;
                if (dy > h * 0.5f) dy -= h;
                if (dy < -h * 0.5f) dy += h;

                float len = std::sqrt(dx * dx + dy * dy);
                if (len > 0.0f) {
                    dx /= len;
                    dy /= len;
                }

                float influence = dx * windDir.x + dy * windDir.y;
                influence = std::max(0.0f, influence);

                moisture *= 0.985f;
                moisture *= shadow;

                world.regions[y * w + x].humidity +=
                    moisture * influence * 0.55f;
            }
        }
    });
    if (shouldCancel()) return;

    // 3) Диффузия от воды во все стороны
    // Это делает прибрежные зоны влажными даже если ветер туда не дует.
    for (int pass = 0; pass < 10; ++pass) {
        std::vector<float> temp(w * h, 0.0f);

        parallelRows(0, h, shouldCancel, [&](int y) {
            for (int x = 0; x < w; ++x) {
                const int xm1 = wrapX(x - 1);
                const int xp1 = wrapX(x + 1);

                float sum = 0.0f;
                float weight = 0.0f;

                auto add = [&](int xx, int yy, float wgt) {
                    sum +=
                        world.regions[wrapY(yy) * w + wrapX(xx)].humidity * wgt;
                    weight += wgt;
                };

                add(x, y, 1.0f);
                add(xm1, y, 0.8f);
                add(xp1, y, 0.8f);
                add(x, y - 1, 0.8f);
                add(x, y + 1, 0.8f);

                temp[y * w + x] = (weight > 0.0f)
                                      ? (sum / weight)
                                      : world.regions[y * w + x].humidity;
            }
        });
        if (shouldCancel()) return;

        parallelRows(0, h, shouldCancel, [&](int y) {
            for (int i = y * w; i < (y + 1) * w; ++i)
                world.regions[i].humidity = temp[i];
        });
        if (shouldCancel()) return;
    }

    // 4) Ещё немного сгладить, чтобы не было "пятен"
    {
        std::vector<float> temp(w * h, 0.0f);

        parallelRows(0, h, shouldCancel, [&](int y) {
            for (int x = 0; x < w; ++x) {
                const int xm1 = wrapX(x - 1);
                const int xp1 = wrapX(x + 1);
                const int ym1 = wrapY(y - 1);
                const int yp1 = wrapY(y + 1);

                const float sum = world.regions[y * w + x].humidity +
                                  world.regions[y * w + xm1].humidity +
                                  world.regions[y * w + xp1].humidity +
                                  world.regions[ym1 * w + x].humidity +
                                  world.regions[yp1 * w + x].humidity;

                temp[y * w + x] = sum / 5.0f;
            }
        });
        if (shouldCancel()) return;

        parallelRows(0, h, shouldCancel, [&](int y) {
            for (int x = 0; x < w; ++x) {
                world.regions[y * w + x].humidity = temp[y * w + x];
            }
        });
        if (shouldCancel()) return;
    }

    // 5) Нормализация
    float minH = std::numeric_limits<float>::max();
    float maxH = std::numeric_limits<float>::lowest();

    for (const auto &r : world.regions) {
        minH = std::min(minH, r.humidity);
        maxH = std::max(maxH, r.humidity);
    }

    const float range = std::max(maxH - minH, 1e-6f);
    const float inv = 1.0f / range;

    for (auto &r : world.regions) {
        if (shouldCancel()) {
            tempWorld = World();
            return;
        }

        r.humidity = (r.humidity - minH) * inv;

        // Вода всегда влажная
        if (r.height < 0.50f) r.humidity = 1.0f;
    }
}

void WorldGenerator::generateRivers(const std::function<bool()> &shouldCancel,
                                    preview_river_clip::Inputs *clips,
                                    int previewWidth, int previewHeight) {
    ANYM_PROFILE_ZONE_NAMED("World generation/Rivers");
    auto &world = tempWorld;
    const auto wrap = world.wrap();
    const int w = world.width, h = world.height;
    const int count = int(world.regions.size());
    if (!count) return;

    struct Drainage {
        int receiver = -1;
        int mainUpstream = -1;
        uint32_t area = 1;
        float runoff = 0;
        int longest = 0;
        int tributaries = 0;
        int16_t spill = -1;
        bool sea = false;
        bool settled = false;
        bool retained = false;
    };
    std::vector<Drainage> drainage(count);
    std::vector<int> order;
    order.reserve(count);
    constexpr std::array<Vec2i, 8> Steps{
        {{0, -1}, {1, 0}, {0, 1}, {-1, 0}, {-1, -1}, {1, -1}, {1, 1}, {-1, 1}}};
    const auto neighbor = [&](int i, Vec2i step) {
        return int(wrap.wrapRegionZ(i / w + step.y)) * w +
               int(wrap.wrapRegion(i % w + step.x));
    };
    const auto elevation = [&](int i) {
        return std::clamp(world.regions[i].land_height_m, 0,
                          WORLD_HEIGHT_Y - 1);
    };
    const auto marine = [&](int i) {
        const auto land = world.regions[i].land;
        return elevation(i) < SEA_LEVEL_Y &&
               (land == LandType::DEEP_WATER || land == LandType::WATER ||
                land == LandType::SHORE);
    };

    // Use the same polar-connected marine candidates as buildOcean. The
    // detailed survey still owns certification of the actual sea outlet.
    const auto admitSea = [&](int i) {
        if (drainage[i].sea || !marine(i)) return;
        drainage[i].sea = true;
        drainage[i].settled = true;
        drainage[i].spill = SEA_LEVEL_Y;
        order.push_back(i);
    };
    for (int z : {0, h - 1})
        for (int x = 0; x < w; ++x) admitSea(z * w + x);
    for (size_t k = 0; k < order.size(); ++k) {
        if (k % 4096 == 0 && shouldCancel()) return;
        for (size_t d = 0; d < 4; ++d) admitSea(neighbor(order[k], Steps[d]));
    }
    const size_t seaCount = order.size();
    {
        anym::measure::ScopedPhase phase("World generation/drainage flood",
                                         count);
        // Filled elevations resolve depressions and flats without changing
        // the ground that buildBasins and refineLake use. FIFO ties follow
        // distance through a flat, then the fixed seed and neighbor order.
        std::vector<std::deque<int>> frontier(WORLD_HEIGHT_Y);
        const auto discover = [&](int i, int level, int receiver) {
            auto &node = drainage[i];
            node.spill = int16_t(level);
            node.receiver = receiver;
            frontier[level].push_back(i);
        };
        if (order.empty()) {
            int low = 0;
            for (int i = 1; i < count; ++i)
                if (elevation(i) < elevation(low)) low = i;
            discover(low, elevation(low), -1);
        }
        const auto spread = [&](int i) {
            for (auto step : Steps) {
                const int j = neighbor(i, step);
                if (drainage[j].spill < 0)
                    discover(j, std::max<int>(drainage[i].spill, elevation(j)),
                             i);
            }
        };
        for (size_t k = 0; k < seaCount; ++k) {
            if (k % 4096 == 0 && shouldCancel()) return;
            spread(order[k]);
        }
        for (auto &queue : frontier) {
            while (!queue.empty()) {
                if (order.size() % 1024 == 0 && shouldCancel()) return;
                const int i = queue.front();
                queue.pop_front();
                auto &node = drainage[i];
                // Prefer a real descent among already resolved receivers.
                // A lower original floor alone could lead back into a basin.
                for (auto step : Steps) {
                    const int j = neighbor(i, step);
                    const int old = node.receiver;
                    if (old < 0 || !drainage[j].settled ||
                        drainage[j].spill > node.spill ||
                        elevation(j) >= elevation(i))
                        continue;
                    if (std::pair{drainage[j].spill, elevation(j)} <
                        std::pair{drainage[old].spill, elevation(old)})
                        node.receiver = j;
                }
                node.settled = true;
                node.runoff = .5f + 2.f * world.regions[i].humidity;
                order.push_back(i);
                spread(i);
            }
        }
    }

    // On wide continents the number of small feeders grows with area.
    // Keep the local detail on pocket worlds and raise the feeder floor
    // gradually so large maps spend their profile budget on larger branches.
    const auto pocketWidths = std::max(1u, unsigned(std::max(w, h)) / 128u);
    const int scale = std::bit_width(pocketWidths) - 1;
    const int continentalScale = std::max(0, scale - 2);
    const uint32_t branchArea =
        uint32_t(10 + 3 * scale + 16 * continentalScale);
    const int branchLength = 4 + scale + continentalScale;
    const uint32_t outletArea = 20u << continentalScale;
    const uint32_t majorArea = 36u << continentalScale;
    const int outletLength = 7 + 3 * continentalScale;
    const int majorLength = 9 + 3 * continentalScale;
    for (size_t k = order.size(); k-- > seaCount;) {
        if (k % 4096 == 0 && shouldCancel()) return;
        const int i = order[k];
        const auto &node = drainage[i];
        if (node.receiver < 0 || drainage[node.receiver].sea) continue;
        auto &down = drainage[node.receiver];
        // The downstream node already holds its own runoff. Each upstream
        // edge contributes once, even when many tributaries share a mouth.
        down.area += node.area;
        down.runoff += node.runoff;
        const int main = down.mainUpstream;
        if (node.longest + 1 > down.longest ||
            (node.longest + 1 == down.longest && main >= 0 &&
             std::pair{node.area, -i} >
                 std::pair{drainage[main].area, -main})) {
            if (main >= 0 && drainage[main].area >= branchArea &&
                drainage[main].longest + 1 >= branchLength)
                ++down.tributaries;
            down.longest = node.longest + 1;
            down.mainUpstream = i;
        } else if (node.area >= branchArea &&
                   node.longest + 1 >= branchLength) {
            ++down.tributaries;
        }
        down.tributaries += node.tributaries;
    }

    const auto keepFeeder = [&](int i, const Drainage &down) {
        const auto &node = drainage[i];
        return down.mainUpstream == i ||
               (node.area >= branchArea && node.longest + 1 >= branchLength);
    };
    std::vector<int> mouths;
    for (size_t k = seaCount; k < order.size(); ++k) {
        const int i = order[k];
        const auto &node = drainage[i];
        if ((node.receiver < 0 || drainage[node.receiver].sea) &&
            node.area >= outletArea && node.longest >= outletLength)
            mouths.push_back(i);
    }
    const auto isMajor = [&](int i) {
        const auto &node = drainage[i];
        return node.area >= majorArea && node.longest >= majorLength &&
               node.tributaries >= 2;
    };
    std::sort(mouths.begin(), mouths.end(), [&](int a, int b) {
        const auto score = [&](int i) {
            const auto &node = drainage[i];
            return std::tuple{isMajor(i), node.area, node.longest,
                              node.tributaries, -i};
        };
        return score(a) > score(b);
    });
    const auto direction = [&](int i) -> Vec2i {
        const int receiver = drainage[i].receiver;
        return {int(WorldWrap::delta(receiver % w, i % w, w)),
                int(WorldWrap::delta(receiver / w, i / w, h))};
    };
    constexpr RiverFlowDirection Flow[3][3] = {
        {RiverFlowDirection::NW, RiverFlowDirection::N, RiverFlowDirection::NE},
        {RiverFlowDirection::W, RiverFlowDirection::NO, RiverFlowDirection::E},
        {RiverFlowDirection::SW, RiverFlowDirection::S,
         RiverFlowDirection::SE}};

    // Publish strong trunks first, then feeders in downstream order. A
    // feeder can meet a selected river at its junction, but repeated nearby
    // stretches in the same direction belong to a single visible channel.
    const int corridor = 2 + std::min(scale, 2);
    size_t parallelRejected = 0;
    size_t publishedEdges = 0;
    constexpr size_t ContinentalEdgeBudget = 18'000;
    const bool limitEdges = std::max(w, h) > 512;
    const auto publish = [&](int first, int receiver, size_t edgeLimit) {
        if (first < 0) return false;
        std::vector<int> path;
        int parallel = 0, run = 0, maxRun = 0;
        for (int i = first; i >= 0; i = drainage[i].mainUpstream) {
            if (path.size() >= edgeLimit) break;
            path.push_back(i);
            // Leave room for a tributary to approach its actual junction.
            if (path.size() <= 2) continue;
            const auto dir = direction(i);
            bool nearby = false;
            for (int z = -corridor; z <= corridor && !nearby; ++z)
                for (int x = -corridor; x <= corridor && !nearby; ++x) {
                    if (x * x + z * z > corridor * corridor ||
                        std::abs(x * dir.x + z * dir.y) > 1)
                        continue;
                    const auto j = neighbor(i, {x, z});
                    if (!drainage[j].retained || drainage[j].receiver < 0)
                        continue;
                    const auto other = direction(j);
                    nearby = dir.x * other.x + dir.y * other.y > 0;
                }
            if (nearby) {
                ++parallel;
                maxRun = std::max(maxRun, ++run);
            } else {
                run = 0;
            }
        }
        if (path.size() < 3) return false;
        if (maxRun >= 4 || parallel * 2 > int(path.size())) {
            ++parallelRejected;
            return false;
        }

        auto &river = world.rivers.emplace_back();
        river.path.reserve(path.size() + 1);
        float minX = float(receiver % w), minZ = float(receiver / w);
        float maxX = minX, maxZ = minZ;
        Vec2 last{minX, minZ};
        const auto append = [&](int i, float runoff) {
            const Vec2 point{float(i % w), float(i / w)};
            river.path.emplace_back(point, runoff);
            last.x += WorldWrap::deltaf(point.x, last.x, w);
            last.y += WorldWrap::deltaf(point.y, last.y, h);
            minX = std::min(minX, last.x);
            minZ = std::min(minZ, last.y);
            maxX = std::max(maxX, last.x);
            maxZ = std::max(maxZ, last.y);
        };
        append(receiver, drainage[receiver].sea ? drainage[first].runoff
                                                : drainage[receiver].runoff);
        for (int i : path) {
            auto &node = drainage[i];
            node.retained = true;
            const auto dir = direction(i);
            auto &riverRegion = world.regions[i].river;
            riverRegion.flow = Flow[dir.y + 1][dir.x + 1];
            riverRegion.strength = node.runoff;
            append(i, node.runoff);
        }
        std::reverse(river.path.begin(), river.path.end());
        river.bounds = {minX, minZ, maxX - minX, maxZ - minZ};
        publishedEdges += path.size();
        return true;
    };

    std::vector<bool> spaced(count);
    const size_t trunkLimit =
        limitEdges ? ContinentalEdgeBudget * 2 / 3 : size_t(count);
    for (const int i : mouths) {
        if (shouldCancel()) return;
        if (spaced[i] || publishedEdges + 3 > trunkLimit) continue;
        auto &node = drainage[i];
        const bool closed = node.receiver < 0;
        if (!publish(closed ? node.mainUpstream : i, closed ? i : node.receiver,
                     trunkLimit - publishedEdges))
            continue;
        if (closed) node.retained = true;
        const int radius = (isMajor(i) ? 4 : 10) + scale;
        for (int z = -radius; z <= radius; ++z)
            for (int x = -radius; x <= radius; ++x)
                if (x * x + z * z <= radius * radius)
                    spaced[neighbor(i, {x, z})] = true;
    }

    const size_t edgeLimit = limitEdges ? ContinentalEdgeBudget : size_t(count);
    for (size_t k = seaCount;
         k < order.size() && publishedEdges + 3 <= edgeLimit; ++k) {
        if (k % 4096 == 0 && shouldCancel()) return;
        const int i = order[k];
        const auto &node = drainage[i];
        if (node.retained || node.receiver < 0 || node.area < branchArea ||
            node.longest + 1 < branchLength)
            continue;
        const auto &down = drainage[node.receiver];
        if (down.retained && down.mainUpstream != i)
            publish(i, node.receiver, edgeLimit - publishedEdges);
    }

    anym::measure::count("published drainage edges", publishedEdges);
    anym::measure::count("parallel routes omitted", parallelRejected);
    anym::measure::count("coarse river polylines", world.rivers.size());
    if (clips && !clips->stopped() && !shouldCancel()) {
        try {
            preview_river_clip::select(
                *clips, world, previewWidth, previewHeight,
                [&](size_t i) { return drainage[i].sea; });
        } catch (...) {
            clips->crops.clear();
        }
    }
}

void WorldGenerator::generateTemperature(const WorldGenSettings &settings,
                                         std::function<bool()> shouldCancel) {
    ANYM_PROFILE_ZONE_NAMED("World generation/Temperature");
    World &world = tempWorld;

    world.min_temp_c = settings.min_temp_c;
    world.max_temp_c = settings.max_temp_c;

    const int w = world.width;
    const int h = world.height;

    if (w <= 0 || h <= 0) return;

    const PerlinNoise noise(settings.temperature_seed);

    parallelRows(0, h, shouldCancel, [&](int y) {
        for (int x = 0; x < w; ++x) {
            Region &r = world.regions[y * w + x];

            // --- 1. широта (periodic across the poles) ---
            float latitude = (float(y) + 0.5f) / h;
            float lat = 1.0f - std::abs(latitude * 2.0f - 1.0f);
            lat = std::pow(lat, 1.2f);

            // --- 2. высота ---
            float altitudeCooling = std::pow(r.height, 2.0f);

            // --- 3. шум ---
            float nx = (float)x / 200.0f;
            float ny = (float)y / 200.0f;
            float n = noise.fbmTileable(nx, ny, w / 200.0f, h / 200.0f);

            // --- 4. влажность ---
            float humidityEffect = r.humidity * 0.1f;

            // --- итог ---
            float temp = lat * 1.2f  // широта
                         - altitudeCooling * 0.8f + n * 0.15f + humidityEffect;

            r.temperature = temp;
        }
    });
    if (shouldCancel()) return;

    // --- нормализация ---
    float minT = std::numeric_limits<float>::max();
    float maxT = std::numeric_limits<float>::lowest();

    for (const auto &r : world.regions) {
        minT = std::min(minT, r.temperature);
        maxT = std::max(maxT, r.temperature);
    }

    float inv = 1.0f / std::max(maxT - minT, 1e-6f);

    for (auto &r : world.regions) {
        r.temperature = (r.temperature - minT) * inv;
        r.temperature_c =
            settings.min_temp_c +
            (settings.max_temp_c - settings.min_temp_c) * r.temperature;

        float t = r.temperature_c;

        if (t < -10)
            r.biome = BiomeType::POLAR;
        else if (t < 0)
            r.biome = BiomeType::TUNDRA;
        else if (t < 15)
            r.biome = BiomeType::TEMPERATE;
        else if (t < 25)
            r.biome = BiomeType::SUBTROPICAL;
        else if (t < 35)
            r.biome = BiomeType::TROPICAL;
        else
            r.biome = BiomeType::SCORCHING;
    }
}

void WorldGenerator::generateFeatures(const WorldGenSettings &settings,
                                      IAssets *assets,
                                      std::function<bool()> shouldCancel) {
    ANYM_PROFILE_ZONE_NAMED("World generation/Features");
    World &world = tempWorld;

    const int w = world.width;
    const int h = world.height;

    if (w <= 0 || h <= 0) return;

    const PerlinNoise noise(settings.feature_seed);
    std::mt19937 gen(settings.feature_seed);
    std::uniform_real_distribution<float> dis(0.0f, 1.0f);

    // Keep the existing row-major random stream independent of scheduling.
    std::vector<float> volcanoes(world.regions.size());
    for (auto &volcano : volcanoes) volcano = dis(gen);

    auto idx = [&w](int x, int y) { return y * w + x; };

    // Clustered dry landmarks share a deterministic cell layout with the
    // terrain owner. Each region recovers its cell's candidate from its own
    // coordinate; only the cell centre decides whether the province is
    // allowed, and only a region near the footprint is flagged.
    const auto clusterMember = [&](landforms::ClusterFamily family, int x,
                                   int y) {
        const auto cluster =
            landforms::clusterAt(family, x, y, uint32_t(settings.feature_seed));
        if (!cluster.active || !cluster.coversRegionCenter(x, y) ||
            !cluster.fitsWorld(w, h))
            return false;
        const int64_t cx = cluster.referenceRegionX;
        const int64_t cz = cluster.referenceRegionZ;
        if (cx < 0 || cz < 0 || cx >= w || cz >= h) return false;
        const Region &centre = world.regions[idx(int(cx), int(cz))];
        if (!landforms::siteEligible(centre)) return false;
        if (centre.land != LandType::PLAINS && centre.land != LandType::HILLS)
            return false;
        if (family == landforms::ClusterFamily::SaltFlats) {
            if (centre.temperature_c <= 10 || centre.humidity >= .50f)
                return false;
            // A salt pan never opens on top of a badlands province.
            const auto badlands = landforms::clusterAt(
                landforms::ClusterFamily::Badlands, int(cx), int(cz),
                uint32_t(settings.feature_seed));
            if (badlands.active && badlands.coversRegionCenter(cx, cz))
                return false;
            // The pan is one solid disc. Refuse a cell whose circle could be
            // cut by a river or water: every region inside the cell must be
            // dry land with no mapped course.
            const int x0 = std::max(cluster.cellStartX, 0);
            const int z0 = std::max(cluster.cellStartZ, 0);
            const int x1 = std::min(cluster.cellStartX + cluster.cellSize, w);
            const int z1 = std::min(cluster.cellStartZ + cluster.cellSize, h);
            for (int z = z0; z < z1; ++z)
                for (int x = x0; x < x1; ++x) {
                    const Region &member = world.regions[idx(x, z)];
                    if (member.river.flow != RiverFlowDirection::NO)
                        return false;
                    if (member.land == LandType::DEEP_WATER ||
                        member.land == LandType::WATER ||
                        member.land == LandType::SHORE)
                        return false;
                }
        } else if (centre.humidity >= .50f) {
            return false;
        }
        return true;
    };

    // A plateau or crater may reach the whole 3x3 region square around its
    // anchor. No river may run through that square: the raised bench or rim
    // would cut the reach bed or dam the valley.
    const auto riverInLandmarkSquare = [&](int x, int y) {
        for (int dz = -1; dz <= 1; ++dz)
            for (int dx = -1; dx <= 1; ++dx) {
                const int nx = (x + dx + w) % w;
                const int ny = (y + dz + h) % h;
                if (world.regions[idx(nx, ny)].river.flow !=
                    RiverFlowDirection::NO)
                    return true;
            }
        return false;
    };

    const auto craterLand = [](const Region &region) {
        return region.land == LandType::PLAINS ||
               region.land == LandType::HILLS;
    };
    const auto craterRoll = [&](int x, int z) {
        return featureRoll(x, z, uint32_t(settings.feature_seed), CraterSalt);
    };

    // The plateau or crater this region would select from its own rolls,
    // before the per-region feature vetoes. It is a pure function of the
    // generated region grid, so the overlap rule resolves identically on
    // every worker regardless of row scheduling.
    const auto reliefCandidate = [&](int x, int y,
                                     landforms::LandmarkKind &kind,
                                     landforms::LandmarkFootprint &footprint) {
        const Region &region = world.regions[idx(x, y)];
        if (region.river.flow != RiverFlowDirection::NO) return false;
        const bool crater =
            craterLand(region) && craterRoll(x, y) < CraterChance;
        const bool plateau = region.land == LandType::HILLS &&
                             region.height > .58f && region.height < .70f &&
                             featureRoll(x, y, uint32_t(settings.feature_seed),
                                         0x504c4154u) < PlateauChance;
        if (!crater && !plateau) return false;
        // A crater wins over a plateau when both rolls pass, matching the
        // landmark ordering used by the terrain sampler.
        kind = crater ? landforms::LandmarkKind::Crater
                      : landforms::LandmarkKind::Plateau;
        if (riverInLandmarkSquare(x, y)) return false;
        footprint = landforms::landmarkFootprint(
            kind, x, y, uint32_t(settings.feature_seed),
            WorldMeta::GeneratorVersion);
        return true;
    };

    // Two wide relief landmarks would overlap. Resolve the pair by the lower
    // canonical region key so the result does not depend on generation order.
    // The scan reaches three regions: two 1.5-region footprints can touch
    // their neighbour's square at most that far away.
    const auto overlapsReliefSite =
        [&](int x, int y, const landforms::LandmarkFootprint &self,
            bool checkSelected = false) {
            const uint64_t key = (uint64_t(uint32_t(x)) << 32) | uint32_t(y);
            const double periodX = double(w) * WorldWrap::RegionSize;
            const double periodZ = double(h) * WorldWrap::RegionSize;
            for (int dz = -3; dz <= 3; ++dz)
                for (int dx = -3; dx <= 3; ++dx) {
                    const int nx = (x + dx + w) % w;
                    const int ny = (y + dz + h) % h;
                    const uint64_t otherKey =
                        (uint64_t(uint32_t(nx)) << 32) | uint32_t(ny);
                    if (otherKey == key) continue;
                    // Only a higher-priority (lower key) site can suppress
                    // this one, so each pair is decided once.
                    if (!checkSelected && otherKey > key) continue;
                    landforms::LandmarkKind otherKind;
                    landforms::LandmarkFootprint other;
                    if (checkSelected) {
                        const auto &neighbor = world.regions[idx(nx, ny)];
                        if (neighbor.hasFeature(FeatureMask::CRATER))
                            otherKind = landforms::LandmarkKind::Crater;
                        else if (neighbor.hasFeature(FeatureMask::PLATEAU))
                            otherKind = landforms::LandmarkKind::Plateau;
                        else
                            continue;
                        other = landforms::landmarkFootprint(
                            otherKind, nx, ny, uint32_t(settings.feature_seed),
                            world.generatorVersion);
                    } else if (!reliefCandidate(nx, ny, otherKind, other)) {
                        continue;
                    }
                    const double gapX = std::abs(WorldWrap::deltaf(
                        self.centerX, other.centerX, periodX));
                    const double gapZ = std::abs(WorldWrap::deltaf(
                        self.centerZ, other.centerZ, periodZ));
                    if (std::hypot(gapX, gapZ) < self.radius + other.radius)
                        return true;
                }
            return false;
        };

    parallelRows(0, h, shouldCancel, [&](int y) {
        LayersGenerator lg(settings, assets);
        for (int x = 0; x < w; ++x) {
            Region &r = world.regions[idx(x, y)];

            // =========================
            // 3. ICE GRAVE (baseline)
            // =========================
            // Eligibility is decided from the final baseline temperature,
            // once per region, before any cooling is applied at sample time.
            // The ordinary biome and features are preserved.
            const bool iceGraveCandidate = ice_grave::candidateRow(y, h) &&
                                           ice_grave::eligible(r.temperature_c);
            if (iceGraveCandidate) r.addFeature(FeatureMask::ICE_GRAVE);

            // =========================
            // 3. VEGETATION
            // =========================

            auto is_water = [](const Region &reg) {
                return reg.land == LandType::WATER ||
                       reg.land == LandType::DEEP_WATER ||
                       reg.land == LandType::SHORE;
            };

            float hmd = r.humidity;

            if (iceGraveCandidate) {
                r.vegetation = VegetationType::NONE;
            } else if (is_water(r) || r.temperature_c < -10.0f || hmd < 0.2f) {
                r.vegetation = VegetationType::NONE;
            } else if (hmd < 0.4f) {
                r.vegetation = VegetationType::GRASS;
            } else if (hmd < 0.6f) {
                r.vegetation = VegetationType::SHRUB;
            } else if (hmd < 0.8f || r.temperature_c < 20.0f) {
                r.vegetation = VegetationType::FOREST;
            } else {
                r.vegetation = VegetationType::RAINFOREST;
            }

            // =========================
            // 4. FEATURES
            // =========================

            float nx = (float)x / 80.0f;
            float ny = (float)y / 80.0f;
            float n = noise.fbmTileable(nx, ny, w / 80.0f, h / 80.0f);

            // --- ICE / COLD ---
            if (is_water(r) && r.temperature_c < -5)
                r.addFeature(FeatureMask::SEA_ICE);

            if (is_water(r) && r.temperature_c < -15)
                r.addFeature(FeatureMask::ICE_SHEET);

            if (r.land == LandType::MOUNTAINS && r.temperature_c < -5)
                r.addFeature(FeatureMask::GLACIER);

            // --- PERMAFROST ---
            if (!is_water(r) && r.temperature_c < -5 && r.humidity < 0.6f) {
                r.addFeature(FeatureMask::PERMAFROST);
            }

            // --- BEACH ---
            if (r.land == LandType::PLAINS && r.water_distance == 1 &&
                r.temperature_c > -5) {
                r.addFeature(FeatureMask::BEACH);
            }

            // --- FLOODPLAIN ---
            // Only a fraction of gentle lowland reaches get a floodplain, and
            // never one whose neighbours rise or fall steeply: the widened
            // bench would otherwise need a levee against a hillside. A delta
            // is a river mouth, not the valley bench behind it: when the
            // coast marks a delta, keep the two widened-water features apart.
            const bool riverRegion = r.river.flow != RiverFlowDirection::NO;
            // A delta claims the coastal mouth, so the floodplain bench
            // starts one region inland from the sea. This is what keeps the
            // two features from stacking their widened water on one reach.
            const bool deltaCoast =
                world.generatorVersion >= WorldMeta::DeltaVersion &&
                r.water_distance <= 1;
            if (riverRegion && !is_water(r) && !deltaCoast &&
                (r.land == LandType::PLAINS || r.land == LandType::HILLS) &&
                featureRoll(x, y, settings.feature_seed, FloodplainSalt) <
                    FloodplainChance) {
                // Measure the valley sides, not the river's own gradient: a
                // reach descending at a steady grade is still a floodplain.
                const Vec2i along = flowDelta(r.river.flow);
                float neighborHeightDiff = 0.0f;
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (dx == 0 && dy == 0) continue;
                        if ((dx == along.x && dy == along.y) ||
                            (dx == -along.x && dy == -along.y))
                            continue;
                        const int nx = (x + dx + w) % w;
                        const int ny = (y + dy + h) % h;
                        neighborHeightDiff = std::max(
                            neighborHeightDiff,
                            std::abs(world.regions[idx(nx, ny)].height -
                                     r.height));
                    }
                if (neighborHeightDiff <= FloodplainNeighborHeightLimit &&
                    floodplainCrossSectionRelief(world, r) <=
                        FloodplainCrossSectionLimit)
                    r.addFeature(FeatureMask::FLOODPLAIN);
            }

            // --- MANGROVE ---
            if (r.river.flow != RiverFlowDirection::NO &&
                r.water_distance == 1 && r.temperature_c > 20 &&
                r.humidity > 0.7f) {
                r.addFeature(FeatureMask::MANGROVE);
            }

            // --- DESERT DUNES ---
            if (r.temperature_c >= 18.f && r.humidity < .3f &&
                (r.land == LandType::PLAINS || r.land == LandType::HILLS)) {
                const float sx = x + settings.feature_seed * 13.37f;
                const float sy = y + settings.feature_seed * 7.91f;
                if (noise.fbmTileable(sx / 320.f, sy / 320.f, w / 320.f,
                                      h / 320.f) > .35f) {
                    r.addFeature(FeatureMask::DESERT_DUNES);
                    r.vegetation = VegetationType::NONE;
                }
            }

            // --- SALT FLATS ---
            // Dry landmark provinces, not a per-region sprinkle. A
            // five-region cell may own a connected pan; its members share one
            // level so the floor joins across region borders. Once the
            // province is allowed, every dry land region inside its relaxed
            // footprint takes the flag: clipping members by local humidity
            // or land type would end the surface at a region edge and leave
            // a wall.
            const bool clusterLand = r.land != LandType::DEEP_WATER &&
                                     r.land != LandType::WATER &&
                                     r.land != LandType::SHORE;
            const bool clusterClimate = !r.hasFeature(FeatureMask::ICE_GRAVE) &&
                                        !r.hasFeature(FeatureMask::ICE_SHEET) &&
                                        !r.hasFeature(FeatureMask::GLACIER);
            if (!riverRegion && clusterLand && clusterClimate &&
                !r.hasFeature(FeatureMask::BADLANDS) &&
                clusterMember(landforms::ClusterFamily::SaltFlats, x, y)) {
                r.addFeature(FeatureMask::SALT_FLATS);
            }

            // --- BADLANDS ---
            // A province may span up to twenty regions. The centre rises and
            // erodes into canyons; the edge fades back into ordinary land.
            if (!riverRegion && clusterLand && clusterClimate &&
                clusterMember(landforms::ClusterFamily::Badlands, x, y)) {
                r.addFeature(FeatureMask::BADLANDS);
            }

            // --- PLATEAU / CRATER ---
            // Distinct benches and bowls should be landmarks, not a tiled
            // field. A site may span a 3x3 region square; overlapping sites
            // are resolved in reliefCandidate/overlapsReliefSite so the two
            // families never merge into one another.
            if (!r.hasFeature(FeatureMask::BADLANDS) &&
                !r.hasFeature(FeatureMask::SALT_FLATS)) {
                landforms::LandmarkKind relief =
                    landforms::LandmarkKind::Plateau;
                landforms::LandmarkFootprint footprint;
                if (reliefCandidate(x, y, relief, footprint) &&
                    !overlapsReliefSite(x, y, footprint))
                    r.addFeature(relief == landforms::LandmarkKind::Plateau
                                     ? FeatureMask::PLATEAU
                                     : FeatureMask::CRATER);
            }

            // --- RAVINE (legacy) ---
            // Before generator 48 a ravine lifted a region edge. New worlds
            // select a bounded dent-line landmark after this pass.
            if (world.generatorVersion < WorldMeta::RavineLandmarkVersion &&
                !is_water(r) && r.land != LandType::PLAINS) {
                float minNeighbor = r.height;

                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        int nx = (x + dx + w) % w;
                        int ny = (y + dy + h) % h;

                        float h2 = world.regions[idx(nx, ny)].height;
                        minNeighbor = std::min(minNeighbor, h2);
                    }

                if (r.height - minNeighbor > 0.15f)
                    r.addFeature(FeatureMask::RAVINE);
            }

            // --- VOLCANO ---

            float volcano = volcanoes[idx(x, y)];

            // Volcanoes are mostly a few local provinces with a sparse
            // background, instead of an independent 2% roll in every region.
            const bool clustered =
                landforms::volcanoProvinceActive(x, y, settings.feature_seed);
            const double chance = clustered ? 0.88 : 0.9995;
            if (volcano > chance && landforms::siteEligible(r)) {
                r.addFeature(FeatureMask::VOLCANO);
            }
            if (r.hasFeature(FeatureMask::VOLCANO)) {
                // The cone owns its summit and rim: no competing crater,
                // basin, dune or bench cut may reshape the vent block.
                for (const auto conflict :
                     {FeatureMask::CRATER, FeatureMask::DESERT_DUNES,
                      FeatureMask::SALT_FLATS, FeatureMask::BADLANDS,
                      FeatureMask::PLATEAU, FeatureMask::RAVINE,
                      FeatureMask::CLIFF})
                    r.removeFeature(conflict);
            }

            // --- FOREST CLEARING ---
            if (r.vegetation == VegetationType::FOREST && n > 0.6f &&
                n < 0.7f) {
                r.addFeature(FeatureMask::CLEARING);
            }

            // --- CORAL REEF ---
            // The reef flag describes warm water shelves. Final sea
            // connectivity, temperature and depth are still decided per
            // column during flora placement; dry low ground must not carry
            // the map label or its candidate family.
            if (r.temperature_c > 20 && is_water(r)) {
                r.addFeature(FeatureMask::CORAL_REEF);
            }

            // --- CLIFF ---
            // Selected after this pass; see below.

            // --- FOREST DENSITY ---
            if (r.vegetation == VegetationType::FOREST && r.humidity > 0.7f &&
                !r.hasFeature(FeatureMask::CLEARING)) {
                r.addFeature(FeatureMask::DENSE_FOREST);
            }

            // OASIS, SWAMP, MARSH

            if (r.land == LandType::DEEP_WATER || r.land == LandType::WATER ||
                r.land == LandType::SHORE ||
                r.hasFeature(FeatureMask::VOLCANO)) {
                continue;
            }

            // A clustered dry province owns its whole footprint. Competing
            // wetland, oasis and floodplain families would win in the landmark
            // ordering and cut a green or wet hole out of the badlands or
            // salt disc.
            if (r.hasFeature(FeatureMask::BADLANDS) ||
                r.hasFeature(FeatureMask::SALT_FLATS))
                continue;

            constexpr int SurveyDepth = 20;
            if (LayersGenerator::maxAquiferSaturation(r, SurveyDepth) <= .18f)
                continue;
            const auto layers = lg.get(r, SurveyDepth);

            bool shouldHaveOasis = false;
            bool shouldHaveSwamp = false;
            bool shouldHaveMarsh = false;

            for (auto &layer : layers) {
                if (r.hasFeature(FeatureMask::DESERT_DUNES) &&
                    layer.aquifer_saturation > 0.20f) {
                    shouldHaveOasis = true;
                } else if (layer.aquifer_saturation > 0.28f &&
                           r.humidity > 0.40f) {
                    shouldHaveSwamp = true;
                } else if (layer.aquifer_saturation > 0.18f) {
                    shouldHaveMarsh = true;
                }
            }

            if (shouldHaveOasis) {
                // New worlds no longer turn every saturated dune region into
                // an oasis. The sparse roll is canonical, so chunks and the
                // map agree without storing the decision.
                if (world.generatorVersion <
                        WorldMeta::SparseDesertWaterVersion ||
                    featureRoll(x, y, settings.feature_seed, OasisSalt) <
                        OasisChance)
                    r.addFeature(FeatureMask::OASIS);
                continue;
            }
            // Wetlands form a few ten-region provinces, not a marsh strip on
            // every wet shoreline. The same smooth field thins the tile
            // mosaic toward the province edge, so the region grid never shows
            // as a rectangle in play.
            const auto wrap = world.wrap();
            const int clusterPeriodX =
                wrap.enabled() ? int(wrap.tiles)
                               : world.width * WorldWrap::RegionSize;
            const int clusterPeriodZ = wrap.wrapsZ() ? int(wrap.depth) : 0;
            const int64_t clusterX =
                int64_t(r.coord.x) * WorldWrap::RegionSize +
                WorldWrap::RegionSize / 2;
            const int64_t clusterZ =
                int64_t(r.coord.y) * WorldWrap::RegionSize +
                WorldWrap::RegionSize / 2;
            const auto cluster = landforms::wetland_cluster::clusterAt(
                clusterX, clusterZ, uint32_t(world.genSettings.feature_seed),
                clusterPeriodX, clusterPeriodZ);
            if (cluster.strength < landforms::wetland_cluster::Minimum)
                continue;
            if (shouldHaveSwamp) {
                // Swamps hold the wet core; the province fringe is marsh.
                const bool core =
                    cluster.strength > landforms::wetland_cluster::SwampCore;
                r.addFeature(core ? FeatureMask::SWAMP : FeatureMask::MARSH);
            } else if (shouldHaveMarsh) {
                r.addFeature(FeatureMask::MARSH);
            }
        }
    });
    if (shouldCancel()) return;

    // Small worlds can miss every rare crater roll. Take the best roll
    // among eligible unused sites when the feature pass left no viable crater.
    const auto craterConflicts =
        FeatureMask::BADLANDS | FeatureMask::SALT_FLATS | FeatureMask::VOLCANO |
        FeatureMask::OASIS | FeatureMask::SWAMP | FeatureMask::MARSH;
    const auto hasCrater = [&](const Region &region) {
        return region.hasFeature(FeatureMask::CRATER) &&
               !region.hasFeature(craterConflicts);
    };
    if (std::none_of(world.regions.begin(), world.regions.end(), hasCrater)) {
        Region *best = nullptr;
        double bestRoll = 1.0;
        for (int z = 0; z < h; ++z) {
            if (shouldCancel()) return;
            for (int x = 0; x < w; ++x) {
                auto &region = world.regions[idx(x, z)];
                if (!craterLand(region) ||
                    region.hasFeature(craterConflicts | FeatureMask::PLATEAU))
                    continue;
                const double roll = craterRoll(x, z);
                if (roll >= bestRoll || riverInLandmarkSquare(x, z)) continue;
                const auto footprint = landforms::landmarkFootprint(
                    landforms::LandmarkKind::Crater, x, z,
                    uint32_t(settings.feature_seed), world.generatorVersion);
                if (overlapsReliefSite(x, z, footprint, true)) continue;
                best = &region;
                bestRoll = roll;
            }
        }
        if (best) best->addFeature(FeatureMask::CRATER);
    }

    const uint32_t vegetationSeed = settings.feature_seed;
    for (int z = 0; z < h; ++z) {
        if (shouldCancel()) return;
        for (int x = 0; x < w; ++x) {
            Region &anchor = world.regions[idx(x, z)];
            if (anchor.vegetation == VegetationType::NONE) continue;

            if (featureRoll(x, z, vegetationSeed, BurnedAreaSalt) <
                BurnedAreaChance) {
                anchor.addFeature(FeatureMask::BURNED_AREA);
                anchor.removeFeature(FeatureMask::DENSE_FOREST);
            }
            if (featureRoll(x, z, vegetationSeed, DeadZoneSalt) <
                DeadZoneChance) {
                anchor.addFeature(FeatureMask::DEAD_ZONE);
                anchor.removeFeature(FeatureMask::DENSE_FOREST);
            }
        }
    }

    // Ravines are bounded dent lines, not lifted region edges. One candidate
    // occupies a six-region cell and crosses two to five of its regions in a
    // single row. Every layout that starts in upland and ends on lower ground
    // is eligible; one is chosen deterministically and its selector is stored
    // on every member region. The sampler recovers the same strip from that
    // code, so a hill-and-plain transition is not missed by a fixed roll.
    const auto ravineRegionEligible = [](const Region &member) {
        return landforms::siteEligible(member) &&
               member.land_height_m > SEA_LEVEL_Y + 28 &&
               member.water_distance > 1 &&
               !member.hasFeature(FeatureMask::LAKE) &&
               !member.hasFeature(FeatureMask::DELTA) &&
               !member.hasFeature(FeatureMask::OASIS) &&
               !member.hasFeature(FeatureMask::SWAMP) &&
               !member.hasFeature(FeatureMask::MARSH) &&
               !member.hasFeature(FeatureMask::FLOODPLAIN) &&
               !member.hasFeature(FeatureMask::PLATEAU) &&
               !member.hasFeature(FeatureMask::CRATER) &&
               !member.hasFeature(FeatureMask::BADLANDS) &&
               !member.hasFeature(FeatureMask::SALT_FLATS) &&
               !member.hasFeature(FeatureMask::VOLCANO) &&
               !member.hasFeature(FeatureMask::PERMAFROST) &&
               !member.hasFeature(FeatureMask::DESERT_DUNES);
    };
    const auto ravineStripEligible = [&](const landforms::RavineStrip &strip) {
        const Region &start =
            world.regions[idx(strip.startRegionX, strip.startRegionZ)];
        const Region &end =
            world.regions[idx(strip.endRegionX, strip.endRegionZ)];
        if (start.land != LandType::HILLS &&
            start.land != LandType::MOUNTAINS && start.land != LandType::PEAK)
            return false;
        if (end.land != LandType::PLAINS && end.land != LandType::HILLS)
            return false;
        if (start.land_height_m - end.land_height_m < 24) return false;
        const int x0 = std::min(strip.startRegionX, strip.endRegionX);
        const int x1 = std::max(strip.startRegionX, strip.endRegionX);
        const int z0 = std::min(strip.startRegionZ, strip.endRegionZ);
        const int z1 = std::max(strip.startRegionZ, strip.endRegionZ);
        for (int z = z0; z <= z1; ++z)
            for (int x = x0; x <= x1; ++x)
                if (!ravineRegionEligible(world.regions[idx(x, z)]))
                    return false;
        return true;
    };
    for (int cz = 0; cz + landforms::RavineCellRegions <= h;
         cz += landforms::RavineCellRegions)
        for (int cx = 0; cx + landforms::RavineCellRegions <= w;
             cx += landforms::RavineCellRegions) {
            std::vector<landforms::RavineStrip> plains, lower;
            for (uint16_t selector = 1;
                 selector <= landforms::RavineSelectorMax; ++selector) {
                const auto strip = landforms::ravineStripAtCellStart(
                    cx, cz, uint32_t(settings.feature_seed), w, h, selector);
                if (!strip.active || !ravineStripEligible(strip)) continue;
                const Region &end =
                    world.regions[idx(strip.endRegionX, strip.endRegionZ)];
                (end.land == LandType::PLAINS ? plains : lower)
                    .push_back(strip);
            }
            const auto &choices = !plains.empty() ? plains : lower;
            if (choices.empty()) continue;
            const double roll = featureRoll(
                cx, cz, uint32_t(settings.feature_seed), RavineSelectSalt);
            const size_t chosen = std::min(
                choices.size() - 1, size_t(roll * double(choices.size())));
            const auto &strip = choices[chosen];
            const int x0 = std::min(strip.startRegionX, strip.endRegionX);
            const int x1 = std::max(strip.startRegionX, strip.endRegionX);
            const int z0 = std::min(strip.startRegionZ, strip.endRegionZ);
            const int z1 = std::max(strip.startRegionZ, strip.endRegionZ);
            for (int z = z0; z <= z1; ++z)
                for (int x = x0; x <= x1; ++x) {
                    auto &member = world.regions[idx(x, z)];
                    member.ravine = strip.selector;
                    member.addFeature(FeatureMask::RAVINE);
                }
        }
    if (shouldCancel()) return;

    // One cliff landmark per 3x3 region cell. The pass runs after every other
    // surface family, so a ridge never cuts a badlands dome, salt pan, bench,
    // cone, river, wetland or ravine. A cell is either empty or owns the
    // centre region; the sampler derives the same cell from the world seed.
    {
        for (int cz = 0; cz < h; cz += TerrainTuning::CliffCellRegions)
            for (int cx = 0; cx < w; cx += TerrainTuning::CliffCellRegions) {
                const auto cell = landforms::cliffCellAt(cx, cz, w, h);
                if (!cell.valid()) continue;
                const Region &center =
                    world.regions[idx(cell.centerX, cell.centerZ)];
                if (center.land == LandType::DEEP_WATER ||
                    center.land == LandType::WATER ||
                    center.land == LandType::SHORE ||
                    center.river.flow != RiverFlowDirection::NO ||
                    center.hasFeature(FeatureMask::SWAMP) ||
                    center.hasFeature(FeatureMask::MARSH) ||
                    center.hasFeature(FeatureMask::OASIS) ||
                    center.hasFeature(FeatureMask::FLOODPLAIN) ||
                    center.hasFeature(FeatureMask::LAKE) ||
                    center.hasFeature(FeatureMask::DELTA))
                    continue;
                bool blocked = false;
                for (int z = cell.startZ; z < cell.endZ && !blocked; ++z)
                    for (int x = cell.startX; x < cell.endX && !blocked; ++x) {
                        const Region &region = world.regions[idx(x, z)];
                        blocked = region.hasFeature(FeatureMask::BADLANDS) ||
                                  region.hasFeature(FeatureMask::SALT_FLATS) ||
                                  region.hasFeature(FeatureMask::PLATEAU) ||
                                  region.hasFeature(FeatureMask::CRATER) ||
                                  region.hasFeature(FeatureMask::VOLCANO) ||
                                  region.hasFeature(FeatureMask::RAVINE) ||
                                  region.hasFeature(FeatureMask::ICE_SHEET) ||
                                  region.hasFeature(FeatureMask::GLACIER);
                    }
                if (blocked) continue;
                const double roll =
                    featureRoll(cell.startX, cell.startZ,
                                uint32_t(settings.feature_seed), CliffSalt);
                if (roll < CliffCellChance)
                    world.regions[idx(cell.centerX, cell.centerZ)].addFeature(
                        FeatureMask::CLIFF);
            }
        if (shouldCancel()) return;
    }

    removeWetLandmarks(world, {}, shouldCancel);
    if (shouldCancel()) return;

    // A clustered salt pan is a dent, not a bench. Resolve one flat level for
    // each province from the lowest actual base height in its cell (not the
    // macro region height) and a little lower, then record it on every
    // member region. Chunks and LOD patches can then shape the same disc from
    // any halo, even when the reference region is on the far edge.
    std::vector<int> saltLevels(world.regions.size(),
                                std::numeric_limits<int>::min());
    const WorldWrap wrap = world.wrap();
    const int periodX = wrap.enabled() ? int(wrap.tiles) : 0;
    const int periodZ = wrap.wrapsZ() ? int(wrap.depth) : 0;
    for (auto &region : world.regions) {
        if (!region.hasFeature(FeatureMask::SALT_FLATS)) continue;
        const auto cluster = landforms::clusterAt(
            landforms::ClusterFamily::SaltFlats, region.coord.x, region.coord.y,
            uint32_t(settings.feature_seed));
        if (!cluster.active || !cluster.fitsWorld(w, h)) continue;
        const int rx = int(cluster.referenceRegionX);
        const int rz = int(cluster.referenceRegionZ);
        if (rx < 0 || rz < 0 || rx >= w || rz >= h) continue;
        const size_t referenceIndex = size_t(rz) * w + rx;
        int &level = saltLevels[referenceIndex];
        const int x0 = std::max(cluster.cellStartX, 0);
        const int z0 = std::max(cluster.cellStartZ, 0);
        const int x1 = std::min(cluster.cellStartX + cluster.cellSize, w);
        const int z1 = std::min(cluster.cellStartZ + cluster.cellSize, h);
        if (level == std::numeric_limits<int>::min()) {
            int lowest = std::numeric_limits<int>::max();
            for (int z = z0; z < z1; ++z)
                for (int x = x0; x < x1; ++x)
                    lowest = std::min(
                        lowest, world.regions[size_t(z) * w + x].land_height_m);
            level = std::max(1, lowest - 4);
        }
        region.landform_level_m = level;
    }
    // Only after every pan level is fixed, lower the interior region heights.
    // Region height describes the highest ground in the region. A region
    // wholly inside the flat disc takes the pan level; a boundary region
    // keeps its original height so its outer, high part still reports the
    // real maximum and the rim can be a cliff.
    std::vector<uint8_t> saltHeightsDone(world.regions.size(), 0);
    for (auto &region : world.regions) {
        if (!region.hasFeature(FeatureMask::SALT_FLATS)) continue;
        const auto cluster = landforms::clusterAt(
            landforms::ClusterFamily::SaltFlats, region.coord.x, region.coord.y,
            uint32_t(settings.feature_seed));
        if (!cluster.active || !cluster.fitsWorld(w, h)) continue;
        const int rx = int(cluster.referenceRegionX);
        const int rz = int(cluster.referenceRegionZ);
        if (rx < 0 || rz < 0 || rx >= w || rz >= h) continue;
        const size_t referenceIndex = size_t(rz) * w + rx;
        if (saltHeightsDone[referenceIndex]) continue;
        saltHeightsDone[referenceIndex] = 1;
        const int level = saltLevels[referenceIndex];
        if (level == std::numeric_limits<int>::min()) continue;
        const int x0 = std::max(cluster.cellStartX, 0);
        const int z0 = std::max(cluster.cellStartZ, 0);
        const int x1 = std::min(cluster.cellStartX + cluster.cellSize, w);
        const int z1 = std::min(cluster.cellStartZ + cluster.cellSize, h);
        for (int z = z0; z < z1; ++z)
            for (int x = x0; x < x1; ++x) {
                auto &member = world.regions[size_t(z) * w + x];
                if (!member.hasFeature(FeatureMask::SALT_FLATS)) continue;
                const double tx0 = double(x) * WorldWrap::RegionSize;
                const double tz0 = double(z) * WorldWrap::RegionSize;
                const double tx1 = tx0 + WorldWrap::RegionSize;
                const double tz1 = tz0 + WorldWrap::RegionSize;
                const bool inside =
                    cluster.distanceAt(tx0, tz0, periodX, periodZ) <= .98 &&
                    cluster.distanceAt(tx1, tz0, periodX, periodZ) <= .98 &&
                    cluster.distanceAt(tx0, tz1, periodX, periodZ) <= .98 &&
                    cluster.distanceAt(tx1, tz1, periodX, periodZ) <= .98;
                if (!inside) continue;
                member.land_height_m = level;
                member.land_height_sea_m = level - SEA_LEVEL_Y;
            }
    }
}
