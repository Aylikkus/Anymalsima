#include "world/generation/world_generator.hpp"

#include <iostream>
#include <span>

#include "core/geometry.hpp"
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
constexpr uint32_t DeltaSalt = 0x44454c54u;       // "DELT"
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
    const auto wetAt = [&](int x, int z) {
        const size_t i = index(x, z);
        auto &cached = wet[i];
        if (cached >= 0) return cached != 0;

        const auto &region = world.regions[i];
        const int tx = x * Side, tz = z * Side;
        cached = region.land_height_m < SEA_LEVEL_Y ||
                 region.river.flow != RiverFlowDirection::NO ||
                 region.hasFeature(wetFeatures) ||
                 (!lakeCoverage.empty() &&
                  (lakeCoverage[i] != 0 ||
                   world.hydrology->hasChannel(tx, tz, tx + Side, tz + Side) ||
                   world.hydrology->regionHasOcean(int(i))));
        return cached != 0;
    };
    const auto nearWater = [&](int x0, int z0, int x1, int z1) {
        for (int z = z0; z < z1; ++z)
            for (int x = x0; x < x1; ++x)
                if (wetAt(x, z)) return true;
        if (lakeCoverage.empty()) return false;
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

bool addDepressionSaltPans(World &world, std::span<const uint16_t> lakeCoverage,
                           const std::function<bool()> &shouldCancel) {
    constexpr int Side = WorldWrap::RegionSize;
    bool added = false;
    for (auto &region : world.regions) {
        if (shouldCancel()) return false;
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

        const int tx = region.coord.x * Side, tz = region.coord.y * Side;
        // Leave the macro elevation alone. Flatten just the exposed basin
        // floor, using a level shared by chunk sampling and hydrology replay.
        const auto data =
            TerrainNeighborhood::baseCapture(world, region.coord, false);
        TerrainSampler base(data, false, true);
        int lowest = region.land_height_m;
        for (int z = tz + 8; z < tz + Side; z += 8)
            for (int x = tx + 8; x < tx + Side; x += 8)
                lowest = std::min(lowest, int(std::floor(base.surface(x, z))));
        region.land = LandType::DEPRESSION;
        region.addFeature(FeatureMask::SALT_FLATS);
        region.landform_level_m = std::max(1, lowest - 2);
        added = true;
    }
    return added;
}

void addRefinedRiverPreview(World &world, int x, int z,
                            const GeneratedHydrology::RiverPreviewMask &mask) {
    if (mask.none()) return;
    auto &mesh = world.riverMesh;
    auto &vertices =
        mesh.getChunk(x / mesh.chunk_size.x, z / mesh.chunk_size.y).vertices;
    constexpr int Side = GeneratedHydrology::RiverPreviewSide;
    constexpr float Size = 1.f / Side;
    const auto vertex = [](float x, float z) {
        // The river shader normally fades coarse routes into the sea below
        // sea level. These squares have verified river water on dry map land.
        return RiverVertex(x, z, 0, 0, 0, 255, 0, .5f, .55f);
    };
    for (int dz = 0; dz < Side; ++dz)
        for (int dx = 0; dx < Side; ++dx) {
            if (!mask.test(dz * Side + dx)) continue;
            const float left = x + dx * Size, top = z + dz * Size;
            const auto a = vertex(left, top);
            const auto b = vertex(left + Size, top);
            const auto c = vertex(left + Size, top + Size);
            const auto d = vertex(left, top + Size);
            vertices.insert(vertices.end(), {a, b, c, a, c, d});
        }
}

}  // namespace

World WorldGenerator::generate(const WorldGenSettings &settings,
                               IAssets *assets,
                               std::function<bool()> shouldCancel,
                               PreviewStageSink progress) {
    ANYM_PROFILE_ZONE_NAMED("World generation/Generate");
    World &world = tempWorld;
    // The topology and generator version must be known before any pass runs:
    // terrain sampling, hydrology and feature selection all read wrap().
    world.width = settings.width;
    world.height = settings.height;
    world.genSettings = settings;
    world.generatorVersion = WorldMeta::GeneratorVersion;
    workers = std::make_unique<BS::thread_pool<>>(
        std::clamp(std::thread::hardware_concurrency(), 1u, 12u));

    if (progress)
        progress(preview_stage::waterFrame(settings.width, settings.height));

    std::shared_ptr<const RiverMesh> coarseRivers;
    generateHeight(settings, shouldCancel);
    if (shouldCancel()) return {};
    if (progress)
        progress(preview_stage::capture(world, PreviewStageKind::Relief));
    generateHumidity(settings, shouldCancel);
    if (shouldCancel()) return {};
    generateTemperature(settings, shouldCancel);
    if (shouldCancel()) return {};
    if (progress)
        progress(preview_stage::capture(world, PreviewStageKind::Climate));
    generateRivers(settings, shouldCancel);
    if (shouldCancel()) return {};
    if (progress) {
        auto stage = preview_stage::capture(world, PreviewStageKind::Waterways);
        coarseRivers = stage.rivers;
        progress(std::move(stage));
    }
    generateFeatures(settings, assets, shouldCancel);

    if (shouldCancel()) return {};
    if (progress)
        progress(preview_stage::capture(world, PreviewStageKind::Biomes,
                                        coarseRivers));
    // Keep the last coherent map visible while the long refinement pass runs;
    // this stage carries only its label.
    if (progress)
        progress(preview_stage::milestone(PreviewStageKind::Hydrology));
    std::vector<uint16_t> lakeCoverage;
    {
        ANYM_PROFILE_ZONE_NAMED("World generation/Hydrology");
        // Restoring a salt pan's original heights can move a shoreline or
        // change a spill saddle. Rebuild until the surviving flags and the
        // water geometry agree. Each retry removes at least one landmark.
        bool consideredDepressionPans = false;
        for (;;) {
            world.hydrology.reset();
            world.hydrology = GeneratedHydrology::build(
                world, shouldCancel, true, true, true, true, true, true, true,
                &lakeCoverage);
            if (!world.hydrology || lakeCoverage.empty() || shouldCancel())
                return {};
            if (removeWetLandmarks(world, lakeCoverage, shouldCancel)) {
                if (shouldCancel()) return {};
                continue;
            }
            if (consideredDepressionPans) break;
            consideredDepressionPans = true;
            if (!addDepressionSaltPans(world, lakeCoverage, shouldCancel))
                break;
        }
    }
    if (shouldCancel()) return {};
    // The river trace can touch the coast in several regions. Only a region
    // with a real fan may carry the Delta label on the map.
    landforms::relabelDeltas(world);
    // Candidate basins often refine to a smaller lake or none at all. Label
    // the regions holding a meaningful part of an actual lake.
    constexpr int RegionArea = WorldWrap::RegionSize * WorldWrap::RegionSize;
    world.previewWater.resize(world.regions.size());
    // Preview-only masks, 32 bytes per region (128 MiB at the 2048 x 2048
    // maximum). They are built once and released with this generation pass.
    std::vector<GeneratedHydrology::RiverPreviewMask> refinedRivers(
        world.regions.size());
    parallelRows(0, world.height, shouldCancel, [&](int z) {
        for (int x = 0; x < world.width; ++x) {
            const int i = z * world.width + x;
            const bool sea =
                world.hydrology->candidateBody(i) == GeneratedHydrology::Sea;
            auto &region = world.regions[i];
            const bool low = region.land_height_m < SEA_LEVEL_Y;
            const bool river =
                !sea && lakeCoverage[i] < RegionArea / 2 &&
                (low || region.river.flow == RiverFlowDirection::NO) &&
                world.hydrology->regionHasRiverWater(i, &refinedRivers[i]);
            region.previewRiver =
                river && region.river.flow == RiverFlowDirection::NO;
            if (low && !sea && lakeCoverage[i] == 0 &&
                !world.hydrology->regionHasOcean(i) && !river) {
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
                // A real lake inside desert dunes is an oasis even when the
                // regional dune mask would have hidden its bank vegetation.
                if (region.hasFeature(FeatureMask::DESERT_DUNES) &&
                    !region.hasFeature(FeatureMask::OASIS))
                    region.addFeature(FeatureMask::OASIS);
            }
            world.previewWater[i] = sea || lakeCoverage[i] >= RegionArea / 2;
        }
    });
    for (int z = 0; z < world.height; ++z) {
        if (shouldCancel()) return {};
        for (int x = 0; x < world.width; ++x)
            addRefinedRiverPreview(world, x, z,
                                   refinedRivers[z * world.width + x]);
    }
    for (auto &chunk : world.riverMesh.chunks) {
        if (chunk.vertices.empty()) continue;

        float min_x = std::numeric_limits<float>::max();
        float max_x = -std::numeric_limits<float>::max();
        float min_y = std::numeric_limits<float>::max();
        float max_y = -std::numeric_limits<float>::max();

        for (const auto &v : chunk.vertices) {
            min_x = std::min(min_x, v.x);
            max_x = std::max(max_x, v.x);
            min_y = std::min(min_y, v.y);
            max_y = std::max(max_y, v.y);
        }

        chunk.bounds = {min_x, min_y, max_x - min_x, max_y - min_y};
    }
    if (shouldCancel()) return {};
    if (progress)
        progress(preview_stage::capture(world, PreviewStageKind::Final));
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

void WorldGenerator::generateRivers(const WorldGenSettings &settings,
                                    std::function<bool()> shouldCancel) {
    ANYM_PROFILE_ZONE_NAMED("World generation/Rivers");
    World &world = tempWorld;

    const int w = world.width;
    const int h = world.height;

    if (w <= 0 || h <= 0) return;

    std::vector<int> flowTo(w * h, -1);
    std::vector<float> flow(w * h, 0.0f);
    std::vector<int> order(w * h);

    auto is_water = [](const Region &r) {
        return r.land == LandType::WATER || r.land == LandType::DEEP_WATER ||
               r.land == LandType::SHORE;
    };

    auto wrapX = [w](int x) {
        x %= w;
        if (x < 0) x += w;
        return x;
    };
    auto wrapY = [h](int y) {
        y %= h;
        if (y < 0) y += h;
        return y;
    };

    // ========================
    // 1. FLOW DIRECTION
    // ========================
    parallelRows(0, h, shouldCancel, [&](int y) {
        for (int x = 0; x < w; ++x) {
            int i = y * w + x;
            Region &r = world.regions[i];

            float bestScore = 1e9f;
            int best = -1;

            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    if (dx == 0 && dy == 0) continue;

                    int nx = wrapX(x + dx);
                    int ny = wrapY(y + dy);

                    int ni = ny * w + nx;

                    float dh = world.regions[ni].height - r.height;

                    float cost = dh + 0.002f;

                    if (cost < bestScore) {
                        bestScore = cost;
                        best = ni;
                    }
                }

            flowTo[i] = best;

            // итоговый поток
            flow[i] = (0.5f + r.humidity * 2.0f);

            order[i] = i;
        }
    });
    if (shouldCancel()) return;

    // ========================
    // 2. SORT (high → low)
    // ========================
    std::sort(order.begin(), order.end(), [&](int a, int b) {
        return world.regions[a].height > world.regions[b].height;
    });

    // ========================
    // 3. FLOW ACCUMULATION
    // ========================
    for (int i : order) {
        int to = flowTo[i];
        if (to >= 0) {
            flow[to] += flow[i];
            flow[to] = std::min(flow[to], 50.0f);
        }
    }

    constexpr float sourceThreshold = 3.f;
    constexpr int maxSteps = 2048;

    // Trace the drainage graph backwards from water once. Land can flow
    // uphill into local cycles, so a height-ordered distance pass is unsafe.
    std::vector<int> upstream(w * h, -1), sibling(w * h, -1);
    std::vector<int> distanceToWater(w * h, maxSteps);
    std::vector<int> connected;
    connected.reserve(w * h);
    for (int i = 0; i < w * h; ++i) {
        if (is_water(world.regions[i])) {
            distanceToWater[i] = 0;
            connected.push_back(i);
        } else if (const int next = flowTo[i]; next >= 0) {
            sibling[i] = upstream[next];
            upstream[next] = i;
        }
    }
    for (size_t i = 0; i < connected.size(); ++i) {
        if (i % 4096 == 0 && shouldCancel()) return;
        const int downstream = connected[i];
        const int distance = distanceToWater[downstream] + 1;
        if (distance >= maxSteps) continue;
        for (int source = upstream[downstream]; source >= 0;
             source = sibling[source]) {
            distanceToWater[source] = distance;
            connected.push_back(source);
        }
    }

    const auto isSource = [&](int i) {
        return distanceToWater[i] > 0 && distanceToWater[i] < maxSteps &&
               flow[i] >= sourceThreshold &&
               world.regions[i].temperature_c >= -15.f;
    };

    world.riverMesh.chunks_x =
        (w + world.riverMesh.chunk_size.x - 1) / world.riverMesh.chunk_size.x;
    world.riverMesh.chunks_y =
        (h + world.riverMesh.chunk_size.y - 1) / world.riverMesh.chunk_size.y;

    world.riverMesh.chunks.clear();
    world.riverMesh.chunks.resize(world.riverMesh.chunks_x *
                                  world.riverMesh.chunks_y);

    for (auto &c : world.riverMesh.chunks) {
        c.vertices.clear();
    }

    // ========================
    // 4. TRACE RIVERS
    // ========================
    for (int i = 0; i < w * h; ++i) {
        if (shouldCancel()) {
            tempWorld = World();
            return;
        }

        if (!isSource(i)) continue;
        // Keep independent tributaries and their mouths. Starting another
        // polyline at every eligible downstream cell duplicates the main
        // channel, its preview mesh, and its detailed profile input.
        bool hasUpstream = false;
        for (int source = upstream[i]; source >= 0; source = sibling[source])
            hasUpstream |= isSource(source);
        if (hasUpstream) continue;

        int cur = i;
        RiverPolyline river;
        river.path.reserve(distanceToWater[i] + 1);

        // --- трассировка
        while (cur != -1) {
            auto toFlowDir = [](const Vec2 &d) -> RiverFlowDirection {
                int dx = (int)std::round(d.x);
                int dy = (int)std::round(d.y);

                if (dx == 0 && dy == 0) return RiverFlowDirection::NO;
                if (dx == -1 && dy == -1) return RiverFlowDirection::NW;
                if (dx == 0 && dy == -1) return RiverFlowDirection::N;
                if (dx == 1 && dy == -1) return RiverFlowDirection::NE;
                if (dx == 1 && dy == 0) return RiverFlowDirection::E;
                if (dx == 1 && dy == 1) return RiverFlowDirection::SE;
                if (dx == 0 && dy == 1) return RiverFlowDirection::S;
                if (dx == -1 && dy == 1) return RiverFlowDirection::SW;
                if (dx == -1 && dy == 0) return RiverFlowDirection::W;

                return RiverFlowDirection::NO;
            };

            Region &r = world.regions[cur];

            if (is_water(r)) {
                if (river.path.size() >= 2) {
                    Vec2 pos = {(float)(cur % w), (float)(cur / w)};
                    float strength = flow[cur];

                    river.path.push_back({pos, strength});

                    // direction from previous segment
                    Vec2 prev = river.path[river.path.size() - 2].first;
                    Vec2 dir{
                        float(WorldWrap::delta(int(pos.x), int(prev.x), w)),
                        float(WorldWrap::delta(int(pos.y), int(prev.y), h))};

                    float len = std::sqrt(dir.x * dir.x + dir.y * dir.y);
                    if (len < 1e-4f) break;

                    dir.x /= len;
                    dir.y /= len;

                    Vec2 curPos = pos;

                    const int MAX_EXTEND_STEPS = 3;  // safety cap
                    int steps = 0;
                    bool candidate_found = false;

                    while (steps < MAX_EXTEND_STEPS) {
                        if (candidate_found) break;
                        int stepsCandidates = 0;

                        Vec2 curPos = pos;

                        auto isBlocked = [&](const Region &r) {
                            // define what counts as obstacle
                            return r.land == LandType::PLAINS ||
                                   r.land == LandType::HILLS ||
                                   r.land == LandType::MOUNTAINS ||
                                   r.land == LandType::PEAK;
                        };

                        auto scoreDir = [&](const Vec2 &candidateDir,
                                            const Vec2 &curPos) {
                            Vec2 next{curPos.x + candidateDir.x,
                                      curPos.y + candidateDir.y};

                            int xi = (int)std::round(next.x);
                            int yi = (int)std::round(next.y);

                            xi = wrapX(xi);
                            yi = wrapY(yi);

                            Region &rr = world.regions[yi * w + xi];

                            if (isBlocked(rr)) return -1e6f;

                            // prefer forward direction
                            float forwardScore =
                                candidateDir.x * dir.x + candidateDir.y * dir.y;

                            // optional: prefer water proximity
                            float waterBias =
                                (rr.land == LandType::WATER) ? 2.0f : 0.0f;

                            return forwardScore + waterBias;
                        };

                        while (stepsCandidates < MAX_EXTEND_STEPS) {
                            // generate candidate directions (forward + slight
                            // turns)
                            std::array<Vec2, 5> candidates;

                            // forward
                            candidates[0] = dir;

                            // slight left/right
                            candidates[1] = {dir.x * 0.8f - dir.y * 0.6f,
                                             dir.y * 0.8f + dir.x * 0.6f};
                            candidates[2] = {dir.x * 0.8f + dir.y * 0.6f,
                                             dir.y * 0.8f - dir.x * 0.6f};

                            // stronger turns
                            candidates[3] = {-dir.y, dir.x};
                            candidates[4] = {dir.y, -dir.x};

                            // normalize candidatescandidate_found = true;
                            for (auto &c : candidates) {
                                float l = std::sqrt(c.x * c.x + c.y * c.y);
                                if (l > 1e-4f) {
                                    c.x /= l;
                                    c.y /= l;
                                }
                            }

                            // pick best direction
                            float bestScore = -1e9f;
                            Vec2 bestDir = dir;

                            for (const auto &c : candidates) {
                                float s = scoreDir(c, curPos);
                                if (s > bestScore) {
                                    bestScore = s;
                                    bestDir = c;
                                }
                            }

                            if (bestScore < -1e5f) {
                                candidate_found = true;
                                break;
                            }

                            // move
                            curPos.x += bestDir.x;
                            curPos.y += bestDir.y;

                            int xi = (int)std::round(curPos.x);
                            int yi = (int)std::round(curPos.y);

                            xi = wrapX(xi);
                            yi = wrapY(yi);
                            curPos = {float(xi), float(yi)};

                            Region &rr = world.regions[yi * w + xi];

                            // stop when reaching valid terrain
                            if (rr.land != LandType::SHORE) {
                                candidate_found = true;
                                break;
                            }

                            river.path.push_back({curPos, strength});
                            // update direction (smooth turning)
                            dir = bestDir;

                            stepsCandidates++;
                        }
                        steps++;
                    }
                }

                break;
            }

            if (r.temperature_c < -15.0f) {
                r.addFeature(FeatureMask::GLACIER);
                break;
            }

            Vec2 pos = {(float)(cur % w), (float)(cur / w)};
            float strength = flow[cur];
            river.path.push_back({pos, strength});

            int next = flowTo[cur];
            if (next != -1) {
                int x0 = cur % w;
                int y0 = cur / w;

                int x1 = next % w;
                int y1 = next / w;

                Vec2 dir{float(WorldWrap::delta(x1, x0, w)),
                         float(WorldWrap::delta(y1, y0, h))};

                float len = std::sqrt(dir.x * dir.x + dir.y * dir.y);
                if (len > 1e-4f) {
                    dir.x /= len;
                    dir.y /= len;
                }

                if (strength > r.river.strength) {
                    r.river.flow = toFlowDir(dir);
                    r.river.strength = strength;
                }
            }

            // The coastal end of a river builds a delta. The old 20-unit
            // strength cap only caught the largest systems; from the delta
            // baseline a moderate reach can spread a small fan, while a
            // stronger trunk is more likely to build one. A roll keeps most
            // mouths a single channel instead of every coast turning into a
            // fan.
            const bool deltaMouth =
                world.generatorVersion >= WorldMeta::DeltaVersion
                    ? r.water_distance == 1 && flow[cur] > 3.0f &&
                          featureRoll(cur % w, cur / w, settings.feature_seed,
                                      DeltaSalt) <
                              std::clamp(.25f + flow[cur] / 50.0f, .25f, .75f)
                    : r.water_distance == 1 && flow[cur] > 20.0f;
            if (deltaMouth) r.addFeature(FeatureMask::DELTA);
            cur = flowTo[cur];
        }

        // --- Build river mesh once (world space) ---
        {
            const auto &path = river.path;
            if (path.size() < 2) continue;

            // ── UNWRAP PATH into continuous coordinates ──────────────
            std::vector<std::pair<Vec2, float>> unwrapped;
            unwrapped.reserve(path.size());
            unwrapped.push_back(path[0]);

            for (size_t i = 1; i < path.size(); ++i) {
                Vec2 prev = unwrapped[i - 1].first;
                Vec2 cur = path[i].first;

                float dx = WorldWrap::deltaf(cur.x, prev.x, w);
                float dy = WorldWrap::deltaf(cur.y, prev.y, h);

                unwrapped.push_back(
                    {{prev.x + dx, prev.y + dy}, path[i].second});
            }

            // ── ONE continuous left/right edge — no segment splitting ──
            std::vector<Vec2> leftPts;
            std::vector<Vec2> rightPts;
            leftPts.reserve(unwrapped.size());
            rightPts.reserve(unwrapped.size());

            Vec2 lastNormal{0.f, 0.f};

            for (size_t i = 0; i < unwrapped.size(); ++i) {
                const auto &[p, flowVal] = unwrapped[i];

                Vec2 dir{0.f, 0.f};

                if (i > 0) {
                    Vec2 pp = unwrapped[i - 1].first;
                    dir.x += p.x - pp.x;
                    dir.y += p.y - pp.y;
                }
                if (i + 1 < unwrapped.size()) {
                    Vec2 np = unwrapped[i + 1].first;
                    dir.x += np.x - p.x;
                    dir.y += np.y - p.y;
                }

                float len = std::sqrt(dir.x * dir.x + dir.y * dir.y);
                if (len >= 1e-4f) {
                    dir.x /= len;
                    dir.y /= len;
                    lastNormal = {-dir.y, dir.x};
                }

                float flowQ = std::floor(flowVal * 8.0f) / 8.0f;
                float width = flowQ * 0.005f;

                leftPts.push_back(
                    {p.x - lastNormal.x * width, p.y - lastNormal.y * width});
                rightPts.push_back(
                    {p.x + lastNormal.x * width, p.y + lastNormal.y * width});
            }

            // ── build triangles ──────────────────────────────────────
            auto makeVert = [&](const Vec2 &p, float flowVal, bool isLeft,
                                float ht) -> RiverVertex {
                return RiverVertex(p.x + .5f, p.y + .5f, 0, 0, 0, 255,
                                   std::clamp(flowVal / 50.0f, 0.f, 1.f),
                                   isLeft ? 0.0f : 1.0f, ht);
            };

            const auto heightAt = [&](const Vec2 &p) {
                return world.regions[int(p.y) * w + int(p.x)].height;
            };
            river.mesh.reserve((leftPts.size() - 1) * 6);
            for (size_t i = 1; i < leftPts.size(); ++i) {
                float fA = unwrapped[i - 1].second;
                float fB = unwrapped[i].second;

                float hA = heightAt(path[i - 1].first);
                float hB = heightAt(path[i].first);

                RiverVertex vL0 = makeVert(leftPts[i - 1], fA, true, hA);
                RiverVertex vR0 = makeVert(rightPts[i - 1], fA, false, hA);
                RiverVertex vL1 = makeVert(leftPts[i], fB, true, hB);
                RiverVertex vR1 = makeVert(rightPts[i], fB, false, hB);

                river.mesh.push_back(vL0);
                river.mesh.push_back(vR0);
                river.mesh.push_back(vR1);

                river.mesh.push_back(vL0);
                river.mesh.push_back(vR1);
                river.mesh.push_back(vL1);
            }

            // ── bounds from unwrapped coords ─────────────────────────
            float min_x = std::numeric_limits<float>::max();
            float max_x = -std::numeric_limits<float>::max();
            float min_y = std::numeric_limits<float>::max();
            float max_y = -std::numeric_limits<float>::max();

            for (const auto &[p, _] : unwrapped) {
                if (p.x < min_x) min_x = p.x;
                if (p.x > max_x) max_x = p.x;
                if (p.y < min_y) min_y = p.y;
                if (p.y > max_y) max_y = p.y;
            }
            river.bounds = {min_x, min_y, max_x - min_x, max_y - min_y};
        }

        // NO clamp version (WRAPPING SAFE)
        auto getChunkCoord = [&](const Vec2 &p, int &cx, int &cy) {
            float x = std::fmod(p.x, float(w));
            if (x < 0) x += w;

            float y = std::fmod(p.y, float(h));
            if (y < 0) y += h;

            cx = int(x / world.riverMesh.chunk_size.x);
            cy = int(y / world.riverMesh.chunk_size.y);
        };

        for (size_t i = 0; i + 2 < river.mesh.size(); i += 3) {
            const RiverVertex &a = river.mesh[i + 0];
            const RiverVertex &b = river.mesh[i + 1];
            const RiverVertex &c = river.mesh[i + 2];

            Vec2 centroid{(a.x + b.x + c.x) / 3.0f, (a.y + b.y + c.y) / 3.0f};

            int cx, cy;
            getChunkCoord(centroid, cx, cy);

            auto &chunk = world.riverMesh.getChunk(cx, cy);

            chunk.vertices.push_back(a);
            chunk.vertices.push_back(b);
            chunk.vertices.push_back(c);
        }

        // The visible copy is indexed by riverMesh. Only the path and bounds
        // are inputs to saves and detailed hydrology.
        std::vector<RiverVertex>().swap(river.mesh);
        world.rivers.push_back(std::move(river));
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
