#include "world/hydrology/generated_hydrology.hpp"

#include <BS_thread_pool.hpp>
#include <algorithm>
#include <atomic>
#include <bit>
#include <bitset>
#include <chrono>
#include <climits>
#include <deque>
#include <queue>
#include <stdexcept>
#include <thread>

#include "core/measurement.hpp"
#include "world/generation/features/landform_program.hpp"
#include "world/generation/terrain_sampler.hpp"
#include "world/save/world_meta.hpp"

namespace {
constexpr int SeaY = WaterSurface::SeaBoundary;
// Below-sea sphere lakes spread across broad, shallow floors. Give their
// bounded flood room to reach the shore before clipping the water level.
constexpr size_t MaxSubseaLakeRegions = 96;
constexpr std::array<Vec2i, 4> Directions{{{-1, 0}, {1, 0}, {0, -1}, {0, 1}}};
int groundAt(const TerrainNeighborhood& terrain, Vec2i tile) {
    return int(std::floor(TerrainSampler(terrain).surface(tile.x, tile.y)));
}

int64_t floorDiv(int64_t value, int64_t divisor) {
    const int64_t q = value / divisor;
    return (value % divisor != 0 && (value < 0) != (divisor < 0)) ? q - 1 : q;
}

// Each flood evaluates many columns in the same region. Node-based maps keep
// the neighborhood at a stable address for its sampler.
struct SurveyTerrain {
    explicit SurveyTerrain(TerrainNeighborhood terrain)
        : data(std::move(terrain)), sampler(data, true) {}
    int ground(Vec2i tile) const {
        return int(std::floor(sampler.surface(tile.x, tile.y)));
    }
    bool belowSea(Vec2i tile) const { return sampler.belowSea(tile.x, tile.y); }

    TerrainNeighborhood data;
    TerrainSampler sampler;
};

bool waterLand(LandType land) {
    return land == LandType::DEEP_WATER || land == LandType::WATER ||
           land == LandType::SHORE;
}

bool stopped(const std::function<bool()>& cancelled) {
    return cancelled && cancelled();
}

}  // namespace

std::shared_ptr<const GeneratedHydrology> GeneratedHydrology::build(
    const World& world, const std::function<bool()>& cancelled,
    bool carveRivers, bool naturalRivers, bool boundRivers, bool riverSediment,
    bool connectLakeOutlets, bool connectCoastalBasins, bool oceanAcrossBasins,
    std::vector<uint16_t>* previewLakeCoverage, ByteView riverProfiles,
    unsigned workerCount) {
    if (world.width <= 0 || world.height <= 0 ||
        world.regions.size() != size_t(world.width) * world.height)
        throw std::invalid_argument("Invalid hydrology world");

    auto result = std::make_shared<GeneratedHydrology>();
    result->surveyWorkers = std::clamp(
        workerCount ? workerCount : std::thread::hardware_concurrency(), 1u,
        12u);
    result->topology = world.topology();
    result->field = SurfaceField::fromWorld(world);
    result->width = world.width;
    result->height = world.height;
    result->wrapX = world.wrap().enabled();
    result->wrapZ = world.wrap().wrapsZ();
    result->naturalProfiles = naturalRivers;
    result->boundedBanks = boundRivers;
    result->riverSediment = riverSediment;
    result->connectCoastalBasins = connectCoastalBasins;

    result->heightSeed = world.genSettings.height_seed;
    result->featureContext = world.featureContext;
    result->featureSeed = world.genSettings.feature_seed;
    result->generatorVersion = world.generatorVersion;
    result->oceanAcrossBasins =
        oceanAcrossBasins || result->connectedSphereOcean();
    // Landmark water owners (wetlands and salt pans) are selected
    // from the feature flags. A sphere enables the same field only from the
    // landmark generator version, so an older sphere save keeps its previous
    // uncarved water map and cannot inject a phantom bench or river clearance.
    const bool sphereSea = result->connectedSphereOcean();
    const bool sphereLandmarks =
        world.isSphere() &&
        world.generatorVersion >= WorldMeta::SphereLandmarksVersion;
    if (!world.isSphere() || sphereLandmarks)
        result->landmarks.buildWater(world);
    const auto& basin = features::profiles(world.featureContext.get()).basin;
    result->ground.reserve(world.regions.size());
    result->regions.resize(world.regions.size());
    {
        anym::measure::ScopedPhase phase("Hydrology/prepare ground",
                                         world.regions.size());
        for (const auto& region : world.regions) {
            // DEPRESSION records the result of hydrology. Replay its elevation
            // class when reconstructing the inputs that produced that result.
            const auto land = region.land == LandType::DEPRESSION
                                  ? elevationLandType(region.height)
                                  : region.land;
            const bool dryLand = !waterLand(land);
            // A sphere salt province is a dry pan, not a lake bed. Refuse
            // standing water there just like an arid desert region, while a
            // Torus keeps its established salt/depression replay.
            const bool sphereSaltPan =
                world.isSphere() &&
                world.generatorVersion >= WorldMeta::SphereLandmarksVersion &&
                region.hasOperation(TerrainOp::Pan) &&
                (sphereSea || region.land != LandType::DEPRESSION) &&
                region.landform_level_m > 0;
            const bool depressionSalt =
                world.generatorVersion >= WorldMeta::DepressionTerrainVersion &&
                region.land == LandType::DEPRESSION &&
                region.hasOperation(TerrainOp::Pan) &&
                region.landform_level_m > 0;
            const bool desert =
                sphereSaltPan ||
                (dryLand &&
                 region.temperature_c >= basin.desert_temperature_gte_c &&
                 region.humidity < basin.desert_humidity_lt);
            result->ground.push_back(
                {region.features,
                 int16_t(
                     std::clamp(region.land_height_m, 0, WORLD_HEIGHT_Y - 1)),
                 static_cast<int16_t>(depressionSalt ||
                                              (sphereSea && sphereSaltPan)
                                          ? region.landform_level_m
                                          : -1),
                 land, desert,
                 // Most hot, dry regions refuse standing lake water. The rare
                 // admitted region can hold a landmark lake; the flood fill
                 // treats a refused region as a spill boundary, so water never
                 // enters it and the lake surface stays below its bank.
                 !sphereSaltPan &&
                     (!desert ||
                      result->generatorVersion <
                          WorldMeta::SparseDesertWaterVersion ||
                      SoilGenerator::unit(
                          region.coord.x, region.coord.y,
                          result->featureSeed ^ basin.desert_salt) <
                          basin.desert_chance),
                 world.generatorVersion >= WorldMeta::GroundedSpringVersion
                     ? region.ravine
                     : uint16_t(0)});
        }
    }
    {
        anym::measure::ScopedPhase phase("Hydrology/ocean",
                                         world.regions.size());
        if (!result->buildOcean(world, cancelled)) return {};
    }
    {
        anym::measure::ScopedPhase phase("Hydrology/basins",
                                         world.regions.size());
        if (!result->buildBasins(world, cancelled)) return {};
    }
    {
        anym::measure::ScopedPhase phase("Hydrology/river beds",
                                         world.rivers.size());
        if ((carveRivers ||
             world.generatorVersion < WorldMeta::WideRiverVersion) &&
            !result->buildRiverBeds(world, cancelled))
            return {};
    }
    bool restored = false;
    {
        anym::measure::ScopedPhase phase("Hydrology/restore profiles");
        restored =
            carveRivers && !riverProfiles.empty() &&
            result->restoreRiverProfiles(riverProfiles, world.generatorVersion);
    }
    const bool buildRivers = carveRivers && !restored;
    {
        anym::measure::ScopedPhase phase("Hydrology/lake surveys",
                                         result->basins.size());
        if ((previewLakeCoverage || (buildRivers && !result->beds.empty() &&
                                     world.regions.size() >= 4096)) &&
            !result->prepareLakes(cancelled, previewLakeCoverage, buildRivers))
            return {};
    }
    if (buildRivers) {
        anym::measure::ScopedPhase phase("Hydrology/reach profiles",
                                         result->beds.size());
        if (!result->buildReaches(cancelled, naturalRivers, connectLakeOutlets))
            return {};
    }
    {
        anym::measure::ScopedPhase phase("Hydrology/index deltas");
        result->indexDeltas();
    }
    if (anym::measure::enabled()) {
        uint64_t entries = 0;
        for (const auto& [key, list] : result->riverIndex) {
            (void)key;
            entries += list.capacity();
        }
        anym::measure::count("hydrology river index buckets",
                             result->riverIndex.size());
        anym::measure::count("hydrology river index entries", entries);
        anym::measure::noteScalar("hydrology river index bytes",
                                  double(result->memoryUsage().indexes));
    }
    result->preparedLakes.clear();
    result->preparedLakes.rehash(0);
    result->reachOceanPaths.clear();
    result->reachOceanPaths.rehash(0);
    result->reachLakeMasks.clear();
    result->reachLakeMasks.rehash(0);
    result->reachLakeMaskBytes = 0;
    if (anym::measure::enabled()) {
        const auto stats = result->footprintStats();
        anym::measure::count("hydrology river checks", stats.riverChecks);
        anym::measure::count("hydrology reused river checks",
                             stats.reusedRiverChecks);
        anym::measure::count("hydrology footprint hits", stats.hits);
        anym::measure::count("hydrology footprint shared", stats.shared);
        anym::measure::count("hydrology footprint produced", stats.produced);
        anym::measure::count("hydrology footprint evictions", stats.evictions);
        anym::measure::count("hydrology lake surveys", stats.lakeSurveys);
        anym::measure::count("hydrology ocean surveys", stats.oceanSurveys);
        anym::measure::count("hydrology connected surveys",
                             stats.connectedSurveys);
        anym::measure::count("hydrology distinct reaches",
                             result->reaches.size());
        anym::measure::count("hydrology distinct spans", result->spans.size());
        anym::measure::count("hydrology basins", result->basins.size());
        anym::measure::snapshot("hydrology built",
                                result->memoryUsage().total());
    }
    return result;
}

int GeneratedHydrology::regionAt(int x, int z) const {
    if (isSphere()) {
        const auto image =
            topology.canonicalRegion(floorDiv(x, Side), floorDiv(z, Side));
        return image.canonicalZ * width + image.canonicalX;
    }
    const int period = width * Side;
    if (wrapZ) {
        z = int(WorldWrap::mod(z, height * Side));
    } else if (z < 0 || z >= height * Side) {
        return -1;
    }
    if (wrapX || x < 0 || x >= period) x = int(WorldWrap::mod(x, period));
    return z / Side * width + x / Side;
}

Vec2i GeneratedHydrology::canonicalTile(Vec2i tile) const {
    if (!isSphere()) return tile;
    const auto image = topology.canonicalTile(tile.x, tile.y);
    return {image.canonical.x, image.canonical.z};
}

Vec2i GeneratedHydrology::canonicalStep(Vec2i tile, Vec2i dir) const {
    if (!isSphere()) return {tile.x + dir.x, tile.y + dir.y};
    const TileImage from{TilePos{tile.x, 0, tile.y}, TilePos{tile.x, 0, tile.y},
                         SurfaceTurn::Identity};
    const auto next = topology.stepTile(from, dir.x, dir.y);
    return {next.canonical.x, next.canonical.z};
}

int GeneratedHydrology::spanDeltaX(int to, int from) const {
    if (isSphere()) return to - from;
    return int(WorldWrap::delta(to, from, width * Side));
}

int GeneratedHydrology::spanDeltaZ(int to, int from) const {
    if (isSphere()) return to - from;
    return int(WorldWrap::delta(to, from, wrapZ ? height * Side : 0));
}

Vec2i GeneratedHydrology::center(int region) const {
    return {region % width * Side + Side / 2, region / width * Side + Side / 2};
}

std::array<int, 9> GeneratedHydrology::shoreNeighborhood(int region) const {
    const int x = region % width;
    const int row = region - x;
    if (isSphere()) {
        std::array<int, 9> result;
        for (int dz = -1; dz <= 1; ++dz)
            for (int dx = -1; dx <= 1; ++dx) {
                const auto image = topology.canonicalRegion(
                    int64_t(x) + dx, int64_t(row / width) + dz);
                result[(dz + 1) * 3 + dx + 1] =
                    image.canonicalZ * width + image.canonicalX;
            }
        return result;
    }
    const int left = x > 0 ? x - 1 : width - 1;
    const int right = x + 1 < width ? x + 1 : 0;
    std::array<int, 9> result;
    for (int dz = -1; dz <= 1; ++dz) {
        int rz = row / width + dz;
        const int i = (dz + 1) * 3;
        if (wrapZ) {
            rz = int(WorldWrap::mod(rz, height));
        } else if (rz < 0 || rz >= height) {
            result[i] = result[i + 1] = result[i + 2] = -1;
            continue;
        }
        const int base = rz * width;
        result[i] = base + left;
        result[i + 1] = base + x;
        result[i + 2] = base + right;
    }
    return result;
}

int GeneratedHydrology::lakeSeedAt(int region, Vec2i tile) const {
    const int shore = regions[region].shore;
    if (shore != SharedShore) return shore;
    // A shore region can border several basins. Partition it by distance
    // to their core regions, with a stable tie break. Water still needs a
    // surveyed path from its seed on its own side of the partition.
    const int x = int(WorldWrap::mod(tile.x, Side)),
              z = int(WorldWrap::mod(tile.y, Side));
    const std::array<int, 3> dx{x + 1, 0, Side - x};
    const std::array<int, 3> dz{z + 1, 0, Side - z};
    const auto adjacent = shoreNeighborhood(region);
    auto nearest = std::pair{INT_MAX, -1};
    for (size_t k = 0; k < adjacent.size(); ++k) {
        const int i = adjacent[k];
        if (i < 0 || regions[i].body <= Sea) continue;
        const int distance = dx[k % 3] * dx[k % 3] + dz[k / 3] * dz[k / 3];
        nearest =
            std::min(nearest, std::pair{distance, int(regions[i].body) - 2});
    }
    return nearest.second;
}

std::array<int, 4> GeneratedHydrology::neighbors(int region) const {
    const int x = region % width, row = region / width * width;
    if (isSphere()) {
        const RegionImage from{x, region / width, x, region / width,
                               SurfaceTurn::Identity};
        const std::array<Vec2i, 4> steps{{{-1, 0}, {1, 0}, {0, -1}, {0, 1}}};
        std::array<int, 4> result{};
        for (size_t k = 0; k < steps.size(); ++k) {
            const auto next = topology.stepRegion(from, steps[k].x, steps[k].y);
            result[k] = next.canonicalZ * width + next.canonicalX;
        }
        return result;
    }
    const int north =
        wrapZ ? (region / width == 0 ? (height - 1) * width : region - width)
              : (region / width > 0 ? region - width : -1);
    const int south =
        wrapZ ? (region / width + 1 == height ? x : region + width)
              : (region + width < int(regions.size()) ? region + width : -1);
    return {row + (x > 0 ? x - 1 : width - 1),
            row + (x + 1 < width ? x + 1 : 0), north, south};
}

TerrainNeighborhood GeneratedHydrology::terrain(int region) const {
    TerrainNeighborhood data;
    data.featureContext = featureContext;
    data.center = {unsigned(region % width), unsigned(region / width)};
    data.width = width;
    data.height = height;
    data.height_seed = heightSeed;
    data.feature_seed = featureSeed;
    data.topology = topology;
    data.field = field;
    // Hydrology construction samples the same bounded landforms and final
    // ground rules as chunk generation, so its beds and outlets match. Older
    // saves keep the pre-landform sampling baseline they were generated
    // with; their terrain, water and reach IDs stay reproducible.
    data.generatorVersion =
        isSphere() ? generatorVersion
        : generatorVersion >= WorldMeta::LandformsVersion
            ? generatorVersion
            : (wrapZ ? WorldWrap::ZWrapGeneratorVersion : 0);
    if (isSphere()) {
        const bool sphereSea = connectedSphereOcean();
        for (int dz = -2; dz <= 2; ++dz)
            for (int dx = -2; dx <= 2; ++dx) {
                const auto image = topology.canonicalRegion(
                    int64_t(data.center.x) + dx, int64_t(data.center.y) + dz);
                const auto& source =
                    ground[size_t(image.canonicalZ) * width + image.canonicalX];
                auto& target = data.regions[(dz + 2) * 5 + dx + 2];
                target.turn = image.turn;
                target.region.coord = {unsigned(image.canonicalX),
                                       unsigned(image.canonicalZ)};
                target.region.land_height_m = source.y;
                target.region.features = source.features;
                target.region.ravine = source.ravine;
                target.region.land = !sphereSea && source.saltLevelY > 0
                                         ? LandType::DEPRESSION
                                         : source.land;
                if (source.saltLevelY > 0)
                    target.region.landform_level_m = source.saltLevelY;
            }
        return data;
    }
    for (int dz = -2; dz <= 2; ++dz)
        for (int dx = -2; dx <= 2; ++dx) {
            int rz = int(data.center.y) + dz;
            if (wrapZ) rz = int(WorldWrap::mod(rz, height));
            const int rx = int(WorldWrap::mod(int(data.center.x) + dx, width));
            const int cz = std::clamp(rz, 0, height - 1);
            const auto& source = ground[cz * width + rx];
            auto& target = data.regions[(dz + 2) * 5 + dx + 2].region;
            // The landform field derives each body from the region coordinate.
            // Without it every halo column would take the wrong stable body id.
            target.coord = {unsigned(rx), unsigned(cz)};
            target.land_height_m = source.y;
            target.features = source.features;
            target.ravine = source.ravine;
            target.land =
                source.saltLevelY > 0 ? LandType::DEPRESSION : source.land;
            if (source.saltLevelY > 0)
                target.landform_level_m = source.saltLevelY;
        }
    return data;
}

bool GeneratedHydrology::connectedSphereOcean() const {
    return isSphere() && generatorVersion >= WorldMeta::TerrainParityVersion;
}

std::vector<bool> GeneratedHydrology::sphereOceanRegions(
    const World& world, const std::function<bool()>& cancelled) {
    const int width = world.width;
    const auto topology = world.topology();
    std::vector<bool> examined(world.regions.size());
    std::vector<int> component, largest;
    const auto admit = [&](int i) {
        if (examined[i]) return;
        examined[i] = true;
        const auto& region = world.regions[i];
        if (region.land_height_m < SEA_LEVEL_Y &&
            waterLand(elevationLandType(region.height)))
            component.push_back(i);
    };
    for (int i = 0; i < int(world.regions.size()); ++i) {
        if (stopped(cancelled)) return {};
        if (examined[i]) continue;
        component.clear();
        admit(i);
        for (size_t j = 0; j < component.size(); ++j) {
            if (stopped(cancelled)) return {};
            const int current = component[j];
            for (const auto dir : Directions) {
                const auto next = topology.canonicalRegion(
                    current % width + dir.x, current / width + dir.y);
                admit(next.canonicalZ * width + next.canonicalX);
            }
        }
        if (component.size() > largest.size()) largest.swap(component);
    }
    std::vector<bool> sea(world.regions.size());
    for (int i : largest) sea[i] = true;
    return sea;
}

bool GeneratedHydrology::buildOcean(const World& world,
                                    const std::function<bool()>& cancelled) {
    if (isSphere()) {
        const bool connected = connectedSphereOcean();
        std::vector<int> shoreline;
        const auto sea = connected ? sphereOceanRegions(world, cancelled)
                                   : std::vector<bool>{};
        if (connected && sea.empty()) return false;
        for (int i = 0; i < int(regions.size()); ++i)
            if (connected ? sea[i] : ground[i].y < SEA_LEVEL_Y) {
                regions[i].ocean = true;
                regions[i].oceanSource = true;
            }
        std::vector<bool> possible(connected ? regions.size() : 0);
        for (int i = 0; i < int(regions.size()); ++i) {
            if (stopped(cancelled)) return false;
            const auto adjacent = shoreNeighborhood(i);
            if (regions[i].ocean || connected) {
                regions[i].deep = std::all_of(
                    adjacent.begin(), adjacent.end(),
                    [&](int j) { return ground[j].y < SEA_LEVEL_Y; });
            }
            regions[i].nearOcean =
                std::any_of(adjacent.begin(), adjacent.end(),
                            [&](int j) { return regions[j].ocean; });
            if (connected) {
                possible[i] = std::any_of(
                    adjacent.begin(), adjacent.end(),
                    [&](int j) { return ground[j].y < SEA_LEVEL_Y; });
                if (regions[i].ocean)
                    regions[i].possibleOcean = true;
                else if (regions[i].nearOcean && possible[i]) {
                    regions[i].possibleOcean = true;
                    shoreline.push_back(i);
                }
            } else {
                regions[i].possibleOcean = regions[i].nearOcean;
            }
        }
        // Keep only the coastal candidate band reachable from the sea. A
        // closed ring of dry regions rules out ocean before any tile surveys.
        for (size_t k = 0; k < shoreline.size(); ++k) {
            if (stopped(cancelled)) return false;
            for (int next : neighbors(shoreline[k])) {
                if (!possible[next] || regions[next].possibleOcean) continue;
                regions[next].possibleOcean = true;
                shoreline.push_back(next);
            }
        }
        return true;
    }
    const auto candidate = [&](int i) {
        return ground[i].y < SEA_LEVEL_Y && waterLand(ground[i].land);
    };
    std::deque<int> pending;
    for (int row : {0, height - 1})
        for (int x = 0; x < width; ++x) {
            const int i = row * width + x;
            if (candidate(i) && !regions[i].ocean) {
                regions[i].ocean = true;
                pending.push_back(i);
            }
        }
    while (!pending.empty()) {
        if (stopped(cancelled)) return false;
        const int i = pending.front();
        pending.pop_front();
        for (int next : neighbors(i)) {
            if (next < 0 || regions[next].ocean || !candidate(next)) continue;
            regions[next].ocean = true;
            pending.push_back(next);
        }
    }

    // An all-water 3x3 neighborhood stays submerged under the terrain
    // sampler's bounded coast warp. Every other center link needs an actual
    // face-connected path. Check the centerline as a conservative witness.
    for (int i = 0; i < int(regions.size()); ++i) {
        if (ground[i].y >= SEA_LEVEL_Y) continue;
        if (!oceanAcrossBasins && !regions[i].ocean) continue;
        const auto adjacent = shoreNeighborhood(i);
        regions[i].deep = std::all_of(
            adjacent.begin(), adjacent.end(),
            [&](int j) { return j < 0 || ground[j].y < SEA_LEVEL_Y; });
    }
    const auto line = [&](int i, Vec2i a, Vec2i dir, int steps) {
        if (regions[i].deep) return true;
        const SurveyTerrain sample(terrain(i));
        for (int n = 0; n <= steps; ++n) {
            if (!sample.belowSea({a.x + n * dir.x, a.y + n * dir.y}))
                return false;
        }
        return true;
    };
    const auto certify = [&](int i) {
        regions[i].oceanSource = true;
        pending.push_back(i);
    };
    for (int row : {0, height - 1})
        for (int x = 0; x < width; ++x) {
            if (stopped(cancelled)) return false;
            const int i = row * width + x;
            if (regions[i].ocean && !regions[i].oceanSource &&
                line(i, center(i), {0, row == 0 ? -1 : 1},
                     row == 0 ? Side / 2 : Side / 2 - 1))
                certify(i);
        }
    while (!pending.empty()) {
        if (stopped(cancelled)) return false;
        const int i = pending.front();
        pending.pop_front();
        const auto adjacent = neighbors(i);
        for (size_t d = 0; d < adjacent.size(); ++d) {
            const int next = adjacent[d];
            if (next < 0 || !regions[next].ocean || regions[next].oceanSource)
                continue;
            const auto dir = Directions[d];
            const bool positive = dir.x + dir.y > 0;
            if (line(i, center(i), dir, Side / 2 - positive) &&
                line(next, center(next), {-dir.x, -dir.y},
                     Side / 2 - !positive))
                certify(next);
        }
    }
    for (int i = 0; i < int(regions.size()); ++i) {
        if (!regions[i].ocean) continue;
        for (const int j : shoreNeighborhood(i))
            if (j >= 0) regions[j].nearOcean = true;
    }
    if (oceanAcrossBasins) {
        // A wholly above-sea 3x3 height neighborhood is dry under the
        // terrain sampler. Use the remaining regions only as candidates;
        // a tile-level survey still has to prove the actual connection.
        const auto admit = [&](int i) {
            if (i < 0 || regions[i].possibleOcean) return;
            for (const int j : shoreNeighborhood(i))
                if (j >= 0 && ground[j].y < SEA_LEVEL_Y) {
                    regions[i].possibleOcean = true;
                    pending.push_back(i);
                    return;
                }
        };
        for (int row : {0, height - 1})
            for (int x = 0; x < width; ++x) admit(row * width + x);
        while (!pending.empty()) {
            if (stopped(cancelled)) return false;
            const int i = pending.front();
            pending.pop_front();
            for (const int next : neighbors(i)) admit(next);
        }
    }
    return true;
}

bool GeneratedHydrology::buildBasins(const World& world,
                                     const std::function<bool()>& cancelled) {
    // Priority flood finds the minimum regional escape height. Stable queue
    // ordering also fixes the parent used for tied outlet saddles.
    const int count = int(regions.size());
    std::vector<int16_t> spill(count, -1);
    std::vector<int> parent(count, -1);
    std::vector<int> order;
    order.reserve(count);
    using Node = std::pair<int, int>;
    // Spill heights are bounded whole metres. Keep a min-heap of indices at
    // each height so tied outlets retain the same ordering.
    using HeightQueue =
        std::priority_queue<int, std::vector<int>, std::greater<>>;
    std::vector<HeightQueue> frontier(WORLD_HEIGHT_Y + 1);
    const auto insert = [&](int i, int y, int from) {
        spill[i] = int16_t(y);
        parent[i] = from;
        frontier[y].push(i);
    };
    const bool hasOpenEdge = !wrapZ && !connectedSphereOcean();
    bool seeded = false;
    for (int i = 0; i < count; ++i) {
        if (regions[i].oceanSource) {
            regions[i].body = Sea;
            insert(i, SeaY, -1);
            seeded = true;
        } else if (hasOpenEdge && (i / width == 0 || i / width == height - 1)) {
            insert(i, ground[i].y + 1, -1);
            seeded = true;
        }
    }
    // A closed land world has no map edge to drain through. If it also has
    // no ocean source, seed the lowest region so the priority flood still
    // yields deterministic catchment ranks instead of leaving every basin
    // unvisited.
    if (!hasOpenEdge && !seeded) {
        auto lowest = std::min_element(
            ground.begin(), ground.end(),
            [](const Ground& a, const Ground& b) { return a.y < b.y; });
        if (lowest != ground.end()) {
            const int i = int(lowest - ground.begin());
            if (spill[i] < 0) insert(i, ground[i].y + 1, -1);
        }
    }
    for (int y = 0; y <= WORLD_HEIGHT_Y; ++y) {
        auto& queue = frontier[y];
        while (!queue.empty()) {
            if (stopped(cancelled)) return false;
            const int i = queue.top();
            queue.pop();
            order.push_back(i);
            for (int next : neighbors(i))
                if (next >= 0 && spill[next] < 0)
                    insert(next, std::max(y, ground[next].y + 1), i);
        }
    }

    std::vector<bool> seen(count);
    std::vector<int> component;
    const bool sphereLowlands = connectedSphereOcean();
    const auto depressed = [&](int i) {
        return !regions[i].body && ground[i].y + 1 < spill[i];
    };
    for (int i = 0; i < count; ++i) {
        if (stopped(cancelled)) return false;
        if (seen[i] || !depressed(i)) continue;
        component.clear();
        component.push_back(i);
        seen[i] = true;
        int seed = -1;
        int outlet = -1;
        for (size_t k = 0; k < component.size(); ++k) {
            const int j = component[k];
            // A landlocked sphere basin can collect rain-fed water when its
            // floor is humid. Dry floors have no standing-water source.
            const bool lakeSource = sphereLowlands
                                        ? world.regions[j].humidity >= .40f
                                        : waterLand(ground[j].land);
            if ((ground[j].y >= SEA_LEVEL_Y || lakeSource) &&
                (seed < 0 || Node{ground[j].y, j} < Node{ground[seed].y, seed}))
                seed = j;
            const int from = parent[j];
            if (from >= 0 && (!depressed(from) || spill[from] != spill[i]) &&
                (outlet < 0 || from < outlet))
                outlet = from;
            for (int next : neighbors(j)) {
                if (next < 0 || seen[next] || spill[next] != spill[i] ||
                    !depressed(next))
                    continue;
                seen[next] = true;
                component.push_back(next);
            }
        }
        if (seed < 0) continue;
        // Generator 43 drops nearly every desert lake at the source: the
        // candidate region stays dry, so no footprint, label or map preview
        // claims water there. Rivers still cross the desert, but they no
        // longer end in a local lake unless the region admits standing water.
        if (generatorVersion >= WorldMeta::SparseDesertWaterVersion &&
            ground[seed].y >= SEA_LEVEL_Y && !ground[seed].desertWater)
            continue;
        const auto id = uint32_t(seed) + 2;
        const bool coastal = connectCoastalBasins &&
                             ground[seed].y < SEA_LEVEL_Y &&
                             std::any_of(
                                 component.begin(), component.end(),
                                 [&](int j) { return regions[j].nearOcean; });
        const bool nearLowland =
            generatorVersion >= WorldMeta::WideRiverVersion &&
            std::any_of(component.begin(), component.end(), [&](int j) {
                const auto adjacent = shoreNeighborhood(j);
                return std::any_of(
                    adjacent.begin(), adjacent.end(),
                    [&](int r) { return r >= 0 && ground[r].y < SEA_LEVEL_Y; });
            });
        basins.emplace(id, Basin{id, seed, outlet, spill[i], coastal,
                                 nearLowland, uint32_t(component.size())});
        for (int j : component) {
            regions[j].body = id;
            regions[j].shore = seed;
        }
    }
    // The height sampler shares corner heights with diagonal neighbors.
    // Include them in the search area, but admit tiles through faces only.
    for (int i = 0; i < count; ++i) {
        if (regions[i].body <= Sea) continue;
        const int seed = regions[i].shore;
        for (int next : shoreNeighborhood(i)) {
            if (next < 0 || regions[next].ocean || regions[next].body) continue;
            auto& shore = regions[next].shore;
            if (shore == -1)
                shore = seed;
            else if (shore != seed)
                shore = SharedShore;
        }
    }

    // Follow downhill into a body where possible, otherwise follow the
    // priority-flood outlet. The rank provides deterministic flat drainage.
    std::vector<int> rank(count);
    for (size_t i = 0; i < order.size(); ++i) rank[order[i]] = int(i);
    for (int i : order) {
        auto& region = regions[i];
        if (region.body) {
            region.catchment = region.body;
            continue;
        }
        int receiver = parent[i];
        for (int next : neighbors(i)) {
            if (next < 0 || ground[next].y >= ground[i].y ||
                (!regions[next].body && rank[next] >= rank[i]))
                continue;
            if (receiver < 0 ||
                Node{ground[next].y, next} < Node{ground[receiver].y, receiver})
                receiver = next;
        }
        if (receiver >= 0)
            region.catchment = regions[receiver].body
                                   ? regions[receiver].body
                                   : regions[receiver].catchment;
    }
    return true;
}

bool GeneratedHydrology::buildRiverBeds(
    const World& world, const std::function<bool()>& cancelled) {
    beds.reserve(world.rivers.size());
    // Coarse paths often share a downstream route. Cache their integer
    // region-center elevations while leaving fractional mouth points exact.
    std::vector<int16_t> centerGround(regions.size(), -1);
    int last = -1;
    TerrainNeighborhood data;
    for (const auto& river : world.rivers) {
        if (stopped(cancelled)) return false;
        auto& bed = beds.emplace_back();
        bed.reserve(river.path.size());
        for (const auto& [point, strength] : river.path) {
            if (!std::isfinite(point.x) || !std::isfinite(point.y)) continue;
            int x, z;
            if (isSphere()) {
                // Keep the oriented route in one signed unwrapped chart.
                // Region and terrain lookups canonicalize on their own.
                x = int(std::lround((double(point.x) + .5) * Side));
                z = int(std::lround((double(point.y) + .5) * Side));
            } else {
                // Preview integers represent region centers.
                x = int(WorldWrap::modf((double(point.x) + .5) * Side,
                                        width * Side));
                z = int((double(point.y) + .5) * Side);
                z = wrapZ ? int(WorldWrap::mod(z, height * Side))
                          : std::clamp(z, 0, height * Side - 1);
            }
            const int i = regionAt(x, z);
            const Vec2i canonical = canonicalTile({x, z});
            const bool centered = canonical.x % Side == Side / 2 &&
                                  canonical.y % Side == Side / 2;
            int y = centered ? centerGround[i] : -1;
            if (y < 0) {
                if (i != last) {
                    data = terrain(i);
                    last = i;
                }
                y = groundAt(data, {x, z});
                if (centered) centerGround[i] = int16_t(y);
            }
            bed.push_back({{x, z}, y, catchment(i), strength});
        }
    }
    return true;
}

GeneratedHydrology::Footprint GeneratedHydrology::refineLake(
    uint32_t body, const std::function<bool()>& cancelled) const {
    const auto& basin = basins.at(body);
    if (basin.coastal) {
        auto coast = refineCoastalBasin(basin, cancelled);
        if (stopped(cancelled)) return {};
        if (coast.ocean) return coast;
    }
    Footprint result;
    result.lake.sillY = basin.sillY;
    struct SearchRegion {
        SearchRegion(int region, TerrainNeighborhood data)
            : region(region), terrain(std::move(data)) {
            levels.fill(-1);
        }
        int region;
        SurveyTerrain terrain;
        std::array<int16_t, Area> levels;
        std::array<int16_t, Area> floors;
    };
    struct Visit {
        SearchRegion* cells;
        Vec2i tile;
    };
    std::unordered_map<int, SearchRegion> search;
    std::unordered_map<int, SurveyTerrain> exterior;
    const auto outsideGround = [&](int region, Vec2i tile) {
        auto it = exterior.find(region);
        if (it == exterior.end())
            it = exterior.try_emplace(region, terrain(region)).first;
        return it->second.ground(tile);
    };
    std::array<std::vector<Visit>, WORLD_HEIGHT_Y + 1> frontier;
    const auto index = [](Vec2i p) { return p.y % Side * Side + p.x % Side; };
    std::unordered_map<int, std::shared_ptr<const Footprint>> ocean;
    const auto reachesSea = [&](int region, Vec2i tile) {
        if (!oceanAcrossBasins || !canSurveyOcean(regions[region]))
            return false;
        auto& survey = ocean[region];
        if (!survey)
            survey = footprint(connectedSphereOcean() ? oceanKey(region, SeaY)
                                                      : uint64_t(region) << 1);
        return survey->masks.at(region).test(index(tile));
    };
    const auto seed = center(basin.seed);
    auto& start =
        search.try_emplace(basin.seed, basin.seed, terrain(basin.seed))
            .first->second;
    // Generator 36 admits the shoreline ring whose free volume sits in the
    // same cell as a ramp or partial solid. Earlier worlds keep the whole-cell
    // water barrier and its two-metre shore step.
    const int shore =
        generatorVersion >= WorldMeta::LandformWetlandVersion ? 1 : 2;
    const int minimum = start.terrain.ground(seed) + shore;
    if (minimum > basin.sillY ||
        (minimum <= SeaY && reachesSea(basin.seed, seed)))
        return {};
    start.levels[index(seed)] = int16_t(minimum);
    start.floors[index(seed)] = int16_t(minimum - 1);
    frontier[minimum].push_back({&start, seed});
    const int period = width * Side;
    const int depth = height * Side;
    const bool sphere = isSphere();
    const size_t maxLakeRegions =
        connectedSphereOcean() && ground[basin.seed].y < SEA_LEVEL_Y
            ? MaxSubseaLakeRegions
            : MaxLakeRegions;
    int searchLimit = basin.sillY;
    unsigned visitedTiles = 0;
    for (int level = minimum; level <= searchLimit; ++level) {
        auto& bucket = frontier[level];
        while (!bucket.empty() && level <= searchLimit) {
            if ((++visitedTiles % 512 == 0) && stopped(cancelled)) return {};
            const auto [cells, tile] = bucket.back();
            bucket.pop_back();
            for (const auto dir : Directions) {
                Vec2i next{tile.x + dir.x, tile.y + dir.y};
                if (sphere) {
                    if (next.x < 0 || next.x >= period || next.y < 0 ||
                        next.y >= depth)
                        next = canonicalStep(tile, dir);
                } else {
                    if (next.x < 0) next.x += period;
                    if (next.x == period) next.x = 0;
                    if (wrapZ) {
                        if (next.y < 0) next.y += depth;
                        if (next.y == depth) next.y = 0;
                    }
                }
                const bool sameRegion = tile.x / Side == next.x / Side &&
                                        tile.y / Side == next.y / Side &&
                                        next.y >= 0;
                const int i =
                    sameRegion ? cells->region : regionAt(next.x, next.y);
                if (i < 0) {
                    searchLimit = level - 1;
                    result.lake.sillY = searchLimit;
                    result.lake.outlet = tile;
                    break;
                }
                const bool dryBoundary =
                    generatorVersion >= WorldMeta::SparseDesertWaterVersion &&
                    ground[i].desert && !ground[i].desertWater;
                if (dryBoundary ||
                    ((!sameRegion || regions[i].shore == SharedShore) &&
                     (lakeSeedAt(i, next) != basin.seed ||
                      regions[i].oceanSource))) {
                    // A cell can spill only through a face with an occupied
                    // tile on both sides. Cap at the boundary below that tile.
                    const int escape =
                        std::max(level, outsideGround(i, next) + shore);
                    if (escape <= searchLimit) {
                        searchLimit = escape - 1;
                        result.lake.sillY = searchLimit;
                        result.lake.outlet = next;
                    }
                    continue;
                }
                auto* target = cells;
                if (!sameRegion) {
                    auto it = search.find(i);
                    if (it == search.end()) {
                        if (search.size() >= maxLakeRegions) {
                            // The work limit leaves this connection unknown.
                            // Keep only the fully surveyed lower levels.
                            const int threshold =
                                std::max(level, outsideGround(i, next) + shore);
                            searchLimit = std::min(searchLimit, threshold - 1);
                            continue;
                        }
                        it = search.try_emplace(i, i, terrain(i)).first;
                    }
                    target = &it->second;
                }
                const auto cell = index(next);
                auto& visited = target->levels[cell];
                if (visited >= 0) continue;
                const int bottom = target->terrain.ground(next) + shore;
                const int threshold = std::max(level, bottom);
                visited = int16_t(threshold);
                target->floors[cell] = int16_t(bottom - 1);
                if (threshold > searchLimit) continue;
                // One coarse region can hold both a lake and a separate
                // piece of coast. The surveyed sea is also an open spill.
                if (bottom <= SeaY && reachesSea(i, next)) {
                    searchLimit = threshold - 1;
                    result.lake.sillY = searchLimit;
                    result.lake.outlet = next;
                } else {
                    frontier[threshold].push_back({target, next});
                }
            }
        }
    }
    StorageCurve::Levels area{}, initial{};
    for (const auto& [i, cells] : search) {
        Mask mask;
        std::vector<int16_t> thresholds;
        for (int j = 0; j < Area; ++j) {
            const int level = cells.levels[j];
            if (level < minimum || level > searchLimit) continue;
            mask.set(j);
            if (thresholds.empty()) thresholds.resize(Area, -1);
            thresholds[j] = int16_t(level);
            const int floor = cells.floors[j];
            ++area[level];
            initial[level] += level - floor - 1;
        }
        if (!thresholds.empty()) {
            result.masks.emplace(i, mask);
            result.thresholds.emplace(i, std::move(thresholds));
        }
    }
    WaterVolume wetArea = 0;
    for (int y = 1; y <= WORLD_HEIGHT_Y; ++y) {
        result.storage[y] = result.storage[y - 1];
        if (y > searchLimit) continue;
        wetArea += area[y];
        result.storage[y] += (wetArea + initial[y]) * WaterUnitsPerBlock;
    }
    if (!result.masks.empty()) result.lake.surfaceY = searchLimit;
    return result;
}

GeneratedHydrology::Footprint GeneratedHydrology::refineCoastalBasin(
    const Basin& basin, const std::function<bool()>& cancelled) const {
    // Follow the basin's original submerged terrain to a surveyed ocean
    // tile. Using uncarved ground keeps nearby river cuts from flooding it.
    struct SampleRegion {
        explicit SampleRegion(TerrainNeighborhood input)
            : terrain(std::move(input)), sampler(terrain) {}
        TerrainNeighborhood terrain;
        TerrainSampler sampler;
        Mask seen;
        std::shared_ptr<const Footprint> survey;
    };
    Footprint result;
    const int period = width * Side;
    const int depth = height * Side;
    std::unordered_map<int, SampleRegion> surveyed;
    std::unordered_map<int, SampleRegion> coast;
    std::vector<Vec2i> wet;
    bool exceededBudget = false;
    const auto admit = [&](Vec2i tile) {
        const int i = regionAt(tile.x, tile.y);
        if (i < 0) return;
        const auto& region = regions[i];
        const int index = tile.y % Side * Side + tile.x % Side;
        if (!result.ocean && canSurveyOcean(region)) {
            if (region.deep && region.oceanSource) {
                result.ocean = true;
            } else {
                auto it = coast.find(i);
                if (it == coast.end())
                    it = coast.try_emplace(i, terrain(i)).first;
                auto& candidate = it->second;
                // A dry boundary cannot justify a full ocean survey.
                if (!candidate.survey &&
                    candidate.sampler.belowSea(tile.x, tile.y))
                    candidate.survey =
                        footprint(connectedSphereOcean() ? oceanKey(i, SeaY)
                                                         : uint64_t(i) << 1);
                if (candidate.survey)
                    result.ocean = candidate.survey->masks.at(i).test(index);
            }
        }
        if (region.oceanSource || lakeSeedAt(i, tile) != basin.seed) return;
        auto it = surveyed.find(i);
        if (it == surveyed.end()) {
            if (surveyed.size() == MaxLakeRegions) {
                exceededBudget = true;
                return;
            }
            it = surveyed.try_emplace(i, terrain(i)).first;
        }
        auto& cells = it->second;
        if (cells.seen.test(index)) return;
        cells.seen.set(index);
        if (generatorVersion >= WorldMeta::LandformWetlandVersion) {
            const int floor =
                int(std::floor(cells.sampler.surface(tile.x, tile.y)));
            if (floor + 1 > SeaY) return;
        } else if (!cells.sampler.belowSea(tile.x, tile.y)) {
            return;
        }
        result.masks[i].set(index);
        wet.push_back(tile);
    };
    admit(center(basin.seed));
    for (size_t k = 0; k < wet.size() && !exceededBudget; ++k) {
        if (k % 512 == 0 && stopped(cancelled)) return {};
        const auto tile = wet[k];
        for (const auto dir : Directions) {
            Vec2i next{tile.x + dir.x, tile.y + dir.y};
            if (isSphere()) {
                next = canonicalStep(tile, dir);
            } else {
                int z = next.y;
                if (wrapZ) {
                    if (z < 0) z += depth;
                    if (z == depth) z = 0;
                }
                int x = next.x;
                if (x < 0) x += period;
                if (x == period) x = 0;
                next = {x, z};
            }
            admit(next);
        }
    }
    if (!result.ocean || exceededBudget) return {};
    result.lake = {SeaY, SeaY, {}};
    return result;
}

GeneratedHydrology::Footprint GeneratedHydrology::refineOcean(int region,
                                                              int level) const {
    const auto c = center(region);
    const int period = width * Side;
    std::unordered_map<int, SurveyTerrain> neighborhoods;
    std::unordered_map<int, std::bitset<Area>> seen;
    std::vector<Vec2i> wet;
    Footprint result;
    Mask& mask = result.masks[region];
    if (isSphere()) {
        // A sphere has no separate land-locked sea: any column below the
        // queried level is part of the one global ocean. Fill the exact mask
        // directly so coastal projections and LOD queries have an answer.
        const auto local = terrain(region);
        const auto c = center(region);
        const int shore =
            generatorVersion >= WorldMeta::LandformWetlandVersion ? 1 : 2;
        const int x0 = c.x - Side / 2, z0 = c.y - Side / 2;
        SurveyTerrain sample(local);
        for (int z = 0; z < Side; ++z)
            for (int x = 0; x < Side; ++x)
                if (sample.ground({x0 + x, z0 + z}) + shore <= level)
                    mask.set(z * Side + x);
        result.lake = {SeaY, SeaY, {}};
        return result;
    }
    int admitted = 0;
    const bool lowered = level < SeaY;
    const int shore =
        generatorVersion >= WorldMeta::LandformWetlandVersion ? 1 : 2;
    const auto* thresholds = lowered ? &seaThresholds() : nullptr;
    const auto admit = [&](Vec2i tile, int i) {
        if (!canCrossOcean(regions[i])) return;
        auto& checked = seen[i];
        const int index = tile.y % Side * Side + tile.x % Side;
        if (checked.test(index)) return;
        checked.set(index);
        if (lowered ? (*thresholds)[i] > level : !regions[i].deep) {
            auto it = neighborhoods.find(i);
            if (it == neighborhoods.end())
                it = neighborhoods.try_emplace(i, terrain(i)).first;
            if (it->second.ground(tile) + shore > level) return;
        }
        wet.push_back(tile);
        if (i == region) {
            mask.set(index);
            ++admitted;
        }
    };
    for (int dz = -1; dz <= 1; ++dz)
        for (int dx = -1; dx <= 1; ++dx) {
            const int i = regionAt(c.x + dx * Side, c.y + dz * Side);
            if (i < 0 || !regions[i].ocean) continue;
            if (lowered ? (*thresholds)[i] <= level : regions[i].oceanSource)
                admit(center(i), i);
            const int row = i / width;
            if (!wrapZ && (row == 0 || row == height - 1))
                for (int x = i % width * Side; x < (i % width + 1) * Side; ++x)
                    admit({x, row == 0 ? 0 : height * Side - 1}, i);
        }
    for (size_t k = 0; k < wet.size() && admitted < Area; ++k) {
        const auto tile = wet[k];
        for (const auto dir : Directions) {
            const Vec2i next{int(WorldWrap::mod(tile.x + dir.x, period)),
                             tile.y + dir.y};
            const int i = regionAt(next.x, next.y);
            if (i >= 0 &&
                std::abs(WorldWrap::delta(i % width, region % width, width)) <=
                    1 &&
                std::abs(i / width - region / width) <= 1)
                admit(next, i);
        }
    }
    return result;
}

uint64_t GeneratedHydrology::oceanKey(int region, int level) const {
    if (oceanAcrossBasins)
        return ConnectedOcean | (uint64_t(level) << 32) |
               (uint64_t(region) << 1);
    return (level == SeaY ? 0 : uint64_t(level) << 32) |
           (uint64_t(region) << 1);
}

GeneratedHydrology::Footprint GeneratedHydrology::surveyConnectedOcean(
    int region, int level, std::optional<Vec2i> point, bool anyWet,
    size_t tileBudget, bool* aborted) const {
    size_t groundChecks = 0;
    const auto budgetStopped = [&] {
        return tileBudget && aborted && *aborted;
    };
    Footprint result;
    auto& mask = result.masks[region];
    if (!regions[region].possibleOcean) return result;
    const bool lowered = level < SeaY;
    const int shore =
        generatorVersion >= WorldMeta::LandformWetlandVersion ? 1 : 2;
    const auto* thresholds = lowered ? &seaThresholds() : nullptr;
    const auto index = [](Vec2i p) { return p.y % Side * Side + p.x % Side; };
    const int period = width * Side;
    const bool sphere = isSphere();
    const bool sphereSea = connectedSphereOcean();
    const bool hasOpenEdge = !wrapZ && !sphere;
    const auto canonical = [&](Vec2i p) {
        if (sphere) {
            if (p.x >= 0 && p.x < period && p.y >= 0 && p.y < height * Side)
                return p;
            return canonicalTile(p);
        }
        if (p.x < 0) p.x += period;
        if (p.x == period) p.x = 0;
        if (wrapZ) {
            if (p.y < 0) p.y += height * Side;
            if (p.y == height * Side) p.y = 0;
        }
        return p;
    };
    std::unordered_map<int, SurveyTerrain> neighborhoods;
    // Shared connectivity knowledge is copied per region on first touch, so
    // the per-tile search below never takes a lock; the results are merged
    // back once at the end. Concurrent surveys may redo a few tiles, never
    // wait for each other.
    struct LocalRegion {
        // Deep regions are traversed as graph nodes; allocating 6 KiB of
        // masks for every submerged region in a large sea made one survey
        // retain hundreds of megabytes. Only coastal tile regions need masks.
        struct Masks {
            Mask wet, dry, visiting;
        };
        std::unique_ptr<Masks> masks;
        DeepOcean deep = DeepOcean::Unknown;
        bool dirty = false;
    };
    std::unordered_map<int, LocalRegion> local;
    const auto localFor = [&](int i) -> LocalRegion& {
        auto [it, inserted] = local.try_emplace(i);
        if (!inserted) return it->second;
        auto& shard = oceanShardFor(i);
        std::lock_guard guard(shard.mutex);
        oceanShardAtLevel(shard, level);
        if ((lowered || !regions[i].deep)) {
            it->second.masks = std::make_unique<LocalRegion::Masks>();
            if (const auto known = shard.members.find(i);
                known != shard.members.end()) {
                it->second.masks->wet = known->second.wet;
                it->second.masks->dry = known->second.dry;
            }
        }
        if (const auto deep = shard.deep.find(i); deep != shard.deep.end())
            it->second.deep = deep->second;
        return it->second;
    };
    struct Visit {
        Vec2i tile;
        int region;
        bool deep;
    };
    // Retain only the active wavefront. A long search used to keep one
    // Visit for every submerged tile until it found the sea. Remember the
    // component as bits and record only the words that need committing.
    std::deque<Visit> pending;
    struct ChangedWord {
        int region;
        int word;
    };
    std::vector<ChangedWord> changed;
    std::unordered_set<int> discoveredDeep;
    const auto enqueue = [&](Vec2i tile, int i) {
        if (budgetStopped()) return false;
        if (i < 0 || !regions[i].possibleOcean) return false;
        const auto& r = regions[i];
        const bool edge =
            hasOpenEdge && (tile.y == 0 || tile.y == height * Side - 1);
        auto& known = localFor(i);
        if (!lowered && r.deep) {
            // All columns of a fully submerged region touch each other.
            // Traverse its perimeter once, even for a large inland basin.
            if (r.oceanSource || edge) return true;
            if (known.deep != DeepOcean::Unknown)
                return known.deep == DeepOcean::Wet;
            if (discoveredDeep.insert(i).second)
                pending.push_back({tile, i, true});
            return false;
        }
        auto& masks = *known.masks;
        const auto cell = index(tile);
        if (masks.wet.test(cell)) return true;
        if (masks.dry.test(cell)) return false;
        if (masks.visiting.test(cell)) return false;
        if (!lowered || (*thresholds)[i] > level) {
            auto it = neighborhoods.find(i);
            if (it == neighborhoods.end()) {
                // The terrain sampler is pure. Keep only a small working set
                // even when the wavefront crosses a whole inland sea.
                if (neighborhoods.size() >= 32) neighborhoods.clear();
                it = neighborhoods.try_emplace(i, terrain(i)).first;
            }
            if (tileBudget && aborted && ++groundChecks > tileBudget)
                *aborted = true;
            if (it->second.ground(tile) + shore > level) {
                masks.dry.set(cell);
                known.dirty = true;
                return false;
            }
        }
        pending.push_back({tile, i, false});
        const int word = cell / Mask::WordSize;
        if (!masks.visiting.bits[word]) changed.push_back({i, word});
        masks.visiting.set(cell);
        // The sphere ocean is seeded by a submerged regional component.
        // Each wet column inside it can seed the adjacent coastal fringe.
        return edge ||
               (lowered ? (*thresholds)[i] <= level
                        : r.oceanSource && (sphereSea || tile == center(i)));
    };

    const auto visit = [&](Vec2i start) {
        pending.clear();
        discoveredDeep.clear();
        if (tileBudget && aborted && *aborted) return false;
        bool connected = enqueue(start, region);
        while (!connected && !pending.empty() &&
               !(tileBudget && aborted && *aborted)) {
            const auto [tile, i, deep] = pending.front();
            pending.pop_front();
            const auto adjacent = [&](Vec2i p) {
                p = canonical(p);
                const int across = sphere ? p.y / Side * width + p.x / Side
                                          : regionAt(p.x, p.y);
                return enqueue(p, across);
            };
            if (deep) {
                // Uniform neighbors share a wet face. Visit the neighboring
                // region once and sample individual columns only at a shore.
                const int x = i % width * Side, z = i / width * Side;
                connected = hasOpenEdge && (z == 0 || z == (height - 1) * Side);
                const auto next = neighbors(i);
                for (size_t side = 0; !connected && side < next.size() &&
                                      !(tileBudget && aborted && *aborted);
                     ++side) {
                    const int across = next[side];
                    if (across < 0 || !regions[across].possibleOcean) continue;
                    if (regions[across].deep) {
                        connected = enqueue(center(across), across);
                        continue;
                    }
                    const auto edge = Directions[side];
                    for (int d = 0; !connected && d < Side &&
                                    !(tileBudget && aborted && *aborted);
                         ++d) {
                        Vec2i p{x + (edge.x < 0   ? -1
                                     : edge.x > 0 ? Side
                                                  : d),
                                z + (edge.y < 0   ? -1
                                     : edge.y > 0 ? Side
                                                  : d)};
                        connected = enqueue(canonical(p), across);
                    }
                }
            } else {
                for (const auto dir : Directions) {
                    if (tileBudget && aborted && *aborted) break;
                    if ((connected =
                             adjacent({tile.x + dir.x, tile.y + dir.y})))
                        break;
                }
            }
        }
        if (tileBudget && aborted && *aborted) return false;
        // Every queued node shares this visit's verdict. Only an exhausted
        // search certifies isolation. Recording it in the survey-local copy
        // lets the following visits short-circuit exactly as they did when
        // the shared maps were published eagerly.
        for (const auto& [i, word] : changed) {
            auto& known = local.at(i);
            auto& masks = *known.masks;
            auto& verdict = connected ? masks.wet : masks.dry;
            verdict.bits[word] |= masks.visiting.bits[word];
            masks.visiting.bits[word] = 0;
            known.dirty = true;
        }
        changed.clear();
        for (int i : discoveredDeep) {
            auto& known = localFor(i);
            known.dirty = true;
            known.deep = connected ? DeepOcean::Wet : DeepOcean::Dry;
        }
        return connected;
    };

    const int x0 = region % width * Side, z0 = region / width * Side;
    const auto abortedNow = [&] { return tileBudget && aborted && *aborted; };
    if (point) {
        if (visit(*point)) mask.set(index(*point));
    } else if (!lowered && regions[region].deep) {
        if (visit({x0, z0})) mask.bits.fill(UINT64_MAX);
    } else if (anyWet && !lowered && !regions[region].oceanSource) {
        // A region that is not an ocean source can only reach the sea
        // through a tile on its boundary. Checking that ring is exact and
        // avoids sampling all 16K tiles of each dry coastal region.
        bool found = false;
        const auto probe = [&](int lx, int lz) {
            if (abortedNow()) return;
            const Vec2i tile{x0 + lx, z0 + lz};
            if (visit(tile)) {
                mask.set(index(tile));
                found = true;
            }
        };
        for (int lx = 0; lx < Side && !found && !abortedNow(); ++lx) {
            probe(lx, 0);
            if (!found) probe(lx, Side - 1);
        }
        for (int lz = 1; lz < Side - 1 && !found && !abortedNow(); ++lz) {
            probe(0, lz);
            if (!found) probe(Side - 1, lz);
        }
    } else {
        bool found = false;
        for (int z = z0; z < z0 + Side && !found && !abortedNow(); ++z)
            for (int x = x0; x < x0 + Side && !abortedNow(); ++x)
                if (visit({x, z})) {
                    mask.set(index({x, z}));
                    if (anyWet) {
                        found = true;
                        break;
                    }
                }
    }
    if (abortedNow()) return {};
    // Publish once, one lock per region. A proven wet path always wins over a
    // dry verdict, which keeps concurrent surveys consistent without ordering
    // them.
    for (const auto& [i, known] : local) {
        if (!known.dirty) continue;
        auto& shard = oceanShardFor(i);
        std::lock_guard guard(shard.mutex);
        oceanShardAtLevel(shard, level);
        if (known.deep != DeepOcean::Unknown) {
            if (known.deep == DeepOcean::Wet || !shard.deep.contains(i))
                shard.deep[i] = known.deep;
            continue;
        }
        const auto& masks = *known.masks;
        // Enforce the limit on the shard being written, including surveys
        // that start elsewhere and cross many shards.
        if (shard.members.size() >= MaxOceanMembership / OceanShards &&
            !shard.members.contains(i))
            shard.members.clear();
        auto& target = shard.members[i];
        for (size_t word = 0; word < target.wet.bits.size(); ++word) {
            target.wet.bits[word] |= masks.wet.bits[word];
            target.dry.bits[word] |=
                masks.dry.bits[word] & ~target.wet.bits[word];
        }
    }
    return result;
}

bool GeneratedHydrology::surveyedOceanAt(int region, Vec2i tile) const {
    if (isSphere() && !connectedSphereOcean()) {
        const auto canonical = canonicalTile(tile);
        const int index = canonical.y % Side * Side + canonical.x % Side;
        return footprint(oceanKey(region, SeaY))->masks.at(region).test(index);
    }
    const auto key = oceanKey(region, SeaY);
    const int index = tile.y % Side * Side + tile.x % Side;
    Cached ready;
    {
        std::lock_guard lock(cacheMutex);
        if (const auto it = cache.find(key); it != cache.end())
            ready = it->second.value;
    }
    if (ready.valid()) return ready.get()->masks.at(region).test(index);
    return surveyConnectedOcean(region, SeaY, tile)
        .masks.at(region)
        .test(index);
}

bool GeneratedHydrology::oceanConnectedAt(int region, Vec2i tile) const {
    if (isSphere()) return surveyedOceanAt(region, tile);
    // River derivation runs before the hydrology snapshot is published.
    // Reuse a full survey if an earlier outlet already needed one.
    const auto key = uint64_t(region) << 1;
    const int index = tile.y % Side * Side + tile.x % Side;
    const auto surveyed = [&] {
        return footprint(key)->masks.at(region).test(index);
    };
    if (cache.contains(key)) return surveyed();
    if (reachOceanPaths.size() > MaxReachOceanPaths) reachOceanPaths.clear();
    auto& certified = reachOceanPaths[region];
    if (certified.test(index)) return true;
    const int localX = tile.x % Side, localZ = tile.y % Side;
    if ((localX > 0 && certified.test(index - 1)) ||
        (localX < Side - 1 && certified.test(index + 1)) ||
        (localZ > 0 && certified.test(index - Side)) ||
        (localZ < Side - 1 && certified.test(index + Side))) {
        certified.set(index);
        return true;
    }
    std::vector<uint16_t> visitedWet;

    // Search from the mouth toward the same sources used by refineOcean.
    // A matching path proves membership without filling the whole window.
    const auto adjacent = shoreNeighborhood(region);
    const int period = width * Side;
    const int rx = region % width, rz = region / width;
    struct Source {
        Vec2i center;
        int openZ;
        bool certified;
    };
    std::vector<Source> sources;
    for (const int i : adjacent) {
        if (i < 0 || !regions[i].ocean || !canCrossOcean(regions[i])) continue;
        const int row = i / width;
        const int openZ = wrapZ               ? -1
                          : row == 0          ? 0
                          : row == height - 1 ? height * Side - 1
                                              : -1;
        if (regions[i].oceanSource || openZ >= 0)
            sources.push_back({center(i), openZ, regions[i].oceanSource});
    }
    if (sources.empty()) return false;

    std::array<std::bitset<Area>, 9> seen;
    std::unordered_map<int, SurveyTerrain> neighborhoods;
    struct Visit {
        int distance;
        Vec2i tile;
        bool operator>(const Visit& other) const {
            return distance > other.distance;
        }
    };
    std::priority_queue<Visit, std::vector<Visit>, std::greater<>> pending;
    const auto enqueue = [&](Vec2i p) {
        const int i = regionAt(p.x, p.y);
        if (i < 0 || !canCrossOcean(regions[i])) return;
        int dx = i % width - rx;
        if (dx < -width / 2) dx += width;
        if (dx >= width - width / 2) dx -= width;
        const int dz = i / width - rz;
        if (std::abs(dx) > 1 || std::abs(dz) > 1) return;
        auto& checked = seen[(dz + 1) * 3 + dx + 1];
        const int local = p.y % Side * Side + p.x % Side;
        if (checked.test(local)) return;
        checked.set(local);
        int distance = INT_MAX;
        for (const auto& source : sources) {
            const int distanceX = std::abs(p.x - source.center.x);
            const int x = std::min(distanceX, period - distanceX);
            if (source.certified)
                distance =
                    std::min(distance, x + std::abs(p.y - source.center.y));
            if (source.openZ >= 0)
                distance = std::min(distance, std::max(0, x - Side / 2) +
                                                  std::abs(p.y - source.openZ));
        }
        pending.push({distance, p});
    };
    enqueue(tile);
    constexpr int ProbeBudget = 1024;
    for (int count = 0; count < ProbeBudget && !pending.empty(); ++count) {
        const auto p = pending.top().tile;
        pending.pop();
        const int i = regionAt(p.x, p.y);
        const auto& r = regions[i];
        if (!r.deep && p != tile) {
            auto it = neighborhoods.find(i);
            if (it == neighborhoods.end())
                it = neighborhoods.try_emplace(i, terrain(i)).first;
            if (!it->second.belowSea(p)) continue;
        }
        const auto local = p.y % Side * Side + p.x % Side;
        const int row = i / width;
        if ((i == region && certified.test(local)) ||
            (r.oceanSource && (r.deep || p == center(i))) ||
            (r.ocean && !wrapZ &&
             (row == 0 ? p.y == 0
                       : row == height - 1 && p.y == height * Side - 1))) {
            certified.set(index);
            for (const auto cell : visitedWet) certified.set(cell);
            return true;
        }
        if (i == region) visitedWet.push_back(uint16_t(local));
        for (const auto dir : Directions) {
            Vec2i next{p.x + dir.x, p.y + dir.y};
            if (next.x < 0) next.x += period;
            if (next.x == period) next.x = 0;
            if (wrapZ) next.y = int(WorldWrap::mod(next.y, height * Side));
            enqueue(next);
        }
    }
    return !pending.empty() && surveyed();
}

void GeneratedHydrology::retainOutletLake(uint32_t body) {
    if (outletLakes.contains(body) || outletLakeBytes >= OutletLakeBudget)
        return;
    // Compact masks already handle build-time probes and inlet tracing.
    // Defer the full storage curve when it did not fit the batch budget.
    const auto key = (uint64_t(body) << 1) | 1;
    if (reachLakeMasks.contains(body) && !cache.contains(key)) return;
    const auto lake = footprint(key);
    const size_t cost = sizeof(Footprint) + 128 +
                        lake->masks.size() * (sizeof(Mask) + 128) +
                        lake->thresholds.size() * Area * sizeof(int16_t);
    if (outletLakeBytes + cost > OutletLakeBudget) return;
    outletLakes.emplace(body, lake);
    outletLakeBytes += cost;
}

GeneratedHydrology::FootprintStats GeneratedHydrology::footprintStats() const {
    FootprintStats stats;
    stats.riverChecks = riverChecks;
    stats.reusedRiverChecks = reusedRiverChecks;
    stats.hits = statHits.load(std::memory_order_relaxed);
    stats.shared = statShared.load(std::memory_order_relaxed);
    stats.produced = statProduced.load(std::memory_order_relaxed);
    stats.evictions = statEvictions.load(std::memory_order_relaxed);
    stats.refused = statRefused.load(std::memory_order_relaxed);
    stats.lakeSurveys = statLakeSurveys.load(std::memory_order_relaxed);
    stats.lakeNanos = statLakeNanos.load(std::memory_order_relaxed);
    stats.oceanSurveys = statOceanSurveys.load(std::memory_order_relaxed);
    stats.oceanNanos = statOceanNanos.load(std::memory_order_relaxed);
    stats.connectedSurveys =
        statConnectedSurveys.load(std::memory_order_relaxed);
    stats.connectedNanos = statConnectedNanos.load(std::memory_order_relaxed);
    std::lock_guard lock(cacheMutex);
    stats.cacheEntries = cache.size();
    stats.cacheBytes = cacheBytes;
    return stats;
}

GeneratedHydrology::MemoryUsage GeneratedHydrology::memoryUsage() const {
    MemoryUsage usage;
    usage.ground = uint64_t(ground.capacity()) * sizeof(Ground);
    usage.regions = uint64_t(regions.capacity()) * sizeof(RegionWater);
    usage.basins =
        uint64_t(basins.size()) * (sizeof(Basin) + sizeof(void*) * 2 + 32);
    usage.beds = uint64_t(beds.capacity()) * sizeof(std::vector<RiverBed>);
    for (const auto& bed : beds)
        usage.beds += uint64_t(bed.capacity()) * sizeof(RiverBed);
    usage.reaches = uint64_t(reaches.capacity()) * sizeof(Reach);
    for (const auto& reach : reaches)
        usage.reaches += uint64_t(reach.falls.capacity()) * sizeof(Waterfall);
    usage.spans = uint64_t(spans.capacity()) * sizeof(Span);
    usage.deltas = uint64_t(deltas.capacity()) * sizeof(DeltaFan);
    for (const auto& fan : deltas)
        usage.deltas += uint64_t(fan.outlets.capacity()) * sizeof(DeltaOutlet);
    const auto mapBytes = [](size_t entries, size_t valueSize) {
        return uint64_t(entries) * (valueSize + sizeof(void*) * 2 + 32);
    };
    usage.indexes =
        mapBytes(springRock.size(), sizeof(int)) +
        mapBytes(riverGrade.size(), sizeof(uint16_t)) +
        mapBytes(riverCeilings.size(), sizeof(int)) +
        mapBytes(deltaIndex.size(), sizeof(std::vector<uint32_t>)) +
        mapBytes(riverIndex.size(), sizeof(std::vector<uint32_t>)) +
        mapBytes(signedRiverIndex.size(), sizeof(std::vector<uint32_t>)) +
        uint64_t(deltaRegions.capacity()) * sizeof(uint8_t);
    for (const auto& [key, list] : riverIndex) {
        (void)key;
        usage.indexes += uint64_t(list.capacity()) * sizeof(uint32_t);
    }
    for (const auto& [key, list] : signedRiverIndex) {
        (void)key;
        usage.indexes += uint64_t(list.capacity()) * sizeof(uint32_t);
    }
    for (const auto& [key, list] : deltaIndex) {
        (void)key;
        usage.indexes += uint64_t(list.capacity()) * sizeof(uint32_t);
    }
    usage.lakeInflows = uint64_t(lakeInflows.capacity()) * sizeof(LakeInflow) +
                        mapBytes(lakeInflowTiles.size(), sizeof(size_t));
    usage.preparedLakes = mapBytes(preparedLakes.size(),
                                   sizeof(std::shared_ptr<const Footprint>));
    {
        std::lock_guard lock(cacheMutex);
        usage.cache = mapBytes(cache.size(), sizeof(CacheEntry)) + cacheBytes;
    }
    usage.cache += mapBytes(reachLakeMasks.size(), sizeof(ReachLakeMask)) +
                   mapBytes(reachOceanPaths.size(), sizeof(Mask)) +
                   reachLakeMaskBytes + outletLakeBytes +
                   uint64_t(oceanThreshold.capacity()) * sizeof(int16_t);
    return usage;
}

// Evicts published surveys oldest first until the cache fits its budget. An
// in-flight survey is left alone: its callers are already waiting on it.
void GeneratedHydrology::trimCacheLocked() const {
    while (!cacheOrder.empty() && (cacheBytes > FootprintBudget ||
                                   cache.size() > MaxFootprintEntries)) {
        const uint64_t key = cacheOrder.front();
        cacheOrder.pop_front();
        const auto it = cache.find(key);
        if (it == cache.end()) continue;
        if (it->second.value.wait_for(std::chrono::seconds(0)) !=
            std::future_status::ready) {
            cacheOrder.push_back(key);
            // Only in-flight entries are left, so nothing can be evicted.
            if (cacheOrder.size() >= cache.size()) break;
            continue;
        }
        cacheBytes -= std::min(cacheBytes, it->second.bytes);
        cache.erase(it);
        ++statEvictions;
    }
}

std::shared_ptr<const GeneratedHydrology::Footprint>
GeneratedHydrology::footprint(uint64_t key) const {
    if (key & 1) {
        const auto body = uint32_t(key >> 1);
        if (const auto it = outletLakes.find(body); it != outletLakes.end())
            return it->second;
        if (const auto it = preparedLakes.find(body); it != preparedLakes.end())
            return it->second;
    }
    std::optional<std::promise<std::shared_ptr<const Footprint>>> producer;
    Cached value;
    {
        std::lock_guard lock(cacheMutex);
        const auto it = cache.find(key);
        if (it != cache.end()) {
            if (it->second.value.wait_for(std::chrono::seconds(0)) ==
                std::future_status::ready)
                ++statHits;
            else
                ++statShared;
            value = it->second.value;
        } else {
            producer.emplace();
            value = producer->get_future().share();
            // Always register, even when over budget: without an entry every
            // concurrent caller would run the same survey again.
            cacheOrder.push_back(key);
            cache.emplace(key, CacheEntry{value, ++cacheClock, 0});
            ++statProduced;
            trimCacheLocked();
        }
    }
    if (producer) {
        const auto started = std::chrono::steady_clock::now();
        const bool lake = key & 1;
        const bool connected = !lake && (key & ConnectedOcean);
        try {
            auto built = std::make_shared<const Footprint>(
                lake ? refineLake(uint32_t(key >> 1))
                : connected
                    ? surveyConnectedOcean(int(uint32_t(key) >> 1),
                                           int((key & ~ConnectedOcean) >> 32))
                    : refineOcean(int(uint32_t(key) >> 1),
                                  key >> 32 ? int(key >> 32) : SeaY));
            const auto elapsed =
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - started)
                    .count();
            if (lake) {
                statLakeSurveys.fetch_add(1, std::memory_order_relaxed);
                statLakeNanos.fetch_add(uint64_t(elapsed),
                                        std::memory_order_relaxed);
            } else if (connected) {
                statConnectedSurveys.fetch_add(1, std::memory_order_relaxed);
                statConnectedNanos.fetch_add(uint64_t(elapsed),
                                             std::memory_order_relaxed);
            } else {
                statOceanSurveys.fetch_add(1, std::memory_order_relaxed);
                statOceanNanos.fetch_add(uint64_t(elapsed),
                                         std::memory_order_relaxed);
            }
            producer->set_value(built);
            std::lock_guard lock(cacheMutex);
            if (const auto it = cache.find(key); it != cache.end()) {
                // The masks dominate; lake footprints also carry a per-tile
                // threshold table.
                const size_t bytes =
                    sizeof(Footprint) +
                    built->masks.size() * (sizeof(Mask) + 64) +
                    built->thresholds.size() * (Area * sizeof(int16_t) + 64);
                it->second.bytes = std::max<size_t>(bytes, 4096);
                cacheBytes += it->second.bytes;
                trimCacheLocked();
            }
        } catch (...) {
            producer->set_exception(std::current_exception());
            std::lock_guard lock(cacheMutex);
            if (const auto it = cache.find(key); it != cache.end()) {
                cache.erase(it);
                ++statRefused;
            }
        }
    }
    return value.get();
}

bool GeneratedHydrology::prepareLakes(const std::function<bool()>& cancelled,
                                      std::vector<uint16_t>* coverage,
                                      bool forRivers) {
    // A route's detailed spline stays close to its coarse segments. Prefetch
    // their nearby lakes, and keep the on-demand path for any others.
    std::unordered_set<uint32_t> nearRoutes;
    if (forRivers) {
        std::vector<bool> surveyed(regions.size());
        for (const auto& bed : beds) {
            if (stopped(cancelled)) return false;
            for (const auto& point : bed) {
                const int owner = regionAt(point.tile.x, point.tile.y);
                if (surveyed[owner]) continue;
                surveyed[owner] = true;
                for (const int i : shoreNeighborhood(owner)) {
                    if (i < 0) continue;
                    const int shore = regions[i].shore;
                    if (shore >= 0) {
                        nearRoutes.insert(uint32_t(shore) + 2);
                    } else if (shore == SharedShore) {
                        for (const int neighbor : shoreNeighborhood(i))
                            if (neighbor >= 0 && regions[neighbor].body > Sea)
                                nearRoutes.insert(regions[neighbor].body);
                    }
                }
            }
        }
    }
    std::vector<uint32_t> ids;
    ids.reserve(coverage ? basins.size() : nearRoutes.size());
    if (coverage) {
        // A continental atlas cannot resolve small local upland lakes.
        // Refine their existing exact masks on drill-down or world entry.
        const bool continental =
            generatorVersion >= WorldMeta::WideRiverVersion &&
            std::max(width, height) >= 512;
        for (const auto& [id, basin] : basins)
            if (!continental || basin.regionCount >= 6 || basin.nearLowland ||
                nearRoutes.contains(id))
                ids.push_back(id);
        anym::measure::count("lake surveys deferred",
                             basins.size() - ids.size());
    } else {
        ids.assign(nearRoutes.begin(), nearRoutes.end());
    }
    // Process neighboring lakes near each other to reuse shoreline surveys.
    std::sort(ids.begin(), ids.end());
    if (coverage) coverage->assign(regions.size(), 0);
    if (ids.empty()) return true;

    struct Survey {
        std::shared_ptr<const Footprint> full;
        std::vector<std::pair<int, uint16_t>> counts;
    };
    size_t fullBytes = 0;
    const auto count = std::min<size_t>(ids.size(), surveyWorkers);
    BS::thread_pool workers(count);
    // Publish a bounded batch at a time. A large world can have thousands of
    // basins; keeping every survey's counts and compact mask alive until the
    // last job finishes made queued results a whole-world allocation even
    // though only the retained budgets below are allowed to persist.
    constexpr size_t Batch = 64;
    for (size_t first = 0; first < ids.size(); first += Batch) {
        if (stopped(cancelled)) return false;
        const size_t last = std::min(ids.size(), first + Batch);
        std::vector<Survey> surveys(last - first);
        try {
            auto jobs = workers.submit_loop(
                first, last,
                [&](size_t k) {
                    if (stopped(cancelled)) return;
                    const auto id = ids[k];
                    auto lake = refineLake(id, cancelled);
                    auto& survey = surveys[k - first];
                    if (coverage && (!lake.ocean ||
                                     generatorVersion <
                                         WorldMeta::DrainageNetworkVersion)) {
                        for (const auto& [region, mask] : lake.masks) {
                            uint16_t wet = 0;
                            for (const auto word : mask.bits)
                                wet += std::popcount(word);
                            survey.counts.emplace_back(region, wet);
                        }
                    }
                    if (nearRoutes.contains(id))
                        survey.full =
                            std::make_shared<const Footprint>(std::move(lake));
                },
                count * 4);
            jobs.wait();
            jobs.get();
        } catch (...) {
            workers.wait();
            throw;
        }
        if (stopped(cancelled)) return false;
        anym::measure::count("hydrology survey batches");
        for (size_t k = first; k < last; ++k) {
            auto& survey = surveys[k - first];
            if (survey.full) {
                const auto& lake = *survey.full;
                const size_t masks = lake.masks.size() * (sizeof(Mask) + 64);
                const size_t full =
                    sizeof(Footprint) + masks +
                    lake.thresholds.size() * Area * sizeof(int16_t);
                if (full <= PreparedLakeBudget - fullBytes) {
                    fullBytes += full;
                    preparedLakes.emplace(ids[k], std::move(survey.full));
                } else {
                    const size_t bytes = sizeof(ReachLakeMask) + masks;
                    if (bytes <= ReachLakeMaskBudget - reachLakeMaskBytes) {
                        reachLakeMaskBytes += bytes;
                        reachLakeMasks.emplace(
                            ids[k],
                            ReachLakeMask{lake.lake, lake.ocean, lake.masks});
                    }
                }
            }
            if (coverage)
                for (const auto& [region, wet] : survey.counts) {
                    auto& total = (*coverage)[region];
                    total = uint16_t(std::min<int>(total + wet, Area));
                }
        }
    }
    return true;
}

uint32_t GeneratedHydrology::candidateBody(int region) const {
    return regions[region].body;
}

bool GeneratedHydrology::mayHaveStandingWater(int region) const {
    const auto& water = regions[region];
    return water.shore != -1 || water.oceanSource || canProjectOcean(water);
}

void GeneratedHydrology::computeOceanRegions() const {
    // Equivalent to surveyConnectedOcean(region, SeaY, {}, true) for every
    // region at once, but only the connected sea component is explored.
    // Deep regions traverse as uniform nodes; non-deep regions are flooded
    // through their wet tiles. Wetness samples are batched across a worker
    // pool so a large coastal shelf does not run on one core.
    const int shore =
        generatorVersion >= WorldMeta::LandformWetlandVersion ? 1 : 2;
    regionOcean.assign(regions.size(), 0);
    const int period = width * Side;
    const int atlasDepth = height * Side;
    const auto canonical = [&](Vec2i p) {
        if (p.x >= 0 && p.x < period && p.y >= 0 && p.y < atlasDepth) return p;
        return canonicalTile(p);
    };
    struct SampleRequest {
        int region;
        Vec2i tile;
    };
    struct WorkerCache {
        std::unordered_map<int, std::unique_ptr<SurveyTerrain>> terrains;
    };
    const unsigned workerCount =
        std::clamp<unsigned>(surveyWorkers ? surveyWorkers : 1, 1, 12);
    BS::thread_pool pool(workerCount);
    std::vector<WorkerCache> caches(workerCount);
    std::vector<uint8_t> wetFlags;
    const auto sampleBatch = [&](const std::vector<SampleRequest>& requests) {
        wetFlags.assign(requests.size(), 0);
        if (requests.empty()) return;
        const size_t parts = std::min<size_t>(workerCount, requests.size());
        std::vector<std::future<void>> futures;
        futures.reserve(parts);
        for (size_t part = 0; part < parts; ++part) {
            const size_t begin = requests.size() * part / parts;
            const size_t finish = requests.size() * (part + 1) / parts;
            futures.push_back(pool.submit_task([&, part, begin, finish] {
                auto& cache = caches[part].terrains;
                for (size_t k = begin; k < finish; ++k) {
                    const auto& request = requests[k];
                    auto it = cache.find(request.region);
                    if (it == cache.end()) {
                        if (cache.size() >= 64) cache.clear();
                        it = cache
                                 .try_emplace(request.region,
                                              std::make_unique<SurveyTerrain>(
                                                  terrain(request.region)))
                                 .first;
                    }
                    wetFlags[k] =
                        it->second->ground(canonical(request.tile)) + shore <=
                        SeaY;
                }
            }));
        }
        for (auto& future : futures) future.get();
    };
    struct WetTile {
        int region;
        Vec2i tile;
    };
    std::unordered_map<int, Mask> seen;
    std::deque<WetTile> wetQueue;
    std::vector<int> deepQueue;
    std::vector<uint8_t> deepQueued(regions.size(), 0);
    const auto connectDeep = [&](int region) {
        if (region < 0 || region >= int(regions.size()) ||
            !regions[region].deep || !regions[region].possibleOcean)
            return;
        regionOcean[region] = 1;
        if (!deepQueued[region]) {
            deepQueued[region] = 1;
            deepQueue.push_back(region);
        }
    };
    const auto markCandidate = [&](int region, Vec2i tile,
                                   std::vector<SampleRequest>& batch) {
        if (region < 0 || region >= int(regions.size()) ||
            !regions[region].possibleOcean || regions[region].deep ||
            regions[region].oceanSource)
            return;
        auto [it, inserted] = seen.try_emplace(region);
        const Vec2i p = canonical(tile);
        const int index = p.y % Side * Side + p.x % Side;
        if (it->second.test(index)) return;
        it->second.set(index);
        batch.push_back({region, p});
    };
    for (int i = 0; i < int(regions.size()); ++i) {
        if (!regions[i].oceanSource) continue;
        regionOcean[i] = 1;
        if (regions[i].deep) connectDeep(i);
    }
    // Seed paths leaving non-deep source regions. A source region acts as a
    // sink in the survey, so its interior is never flooded; only the shared
    // boundary needs a wet pair with a non-source neighbor.
    struct PairCheck {
        int sourceRegion;
        Vec2i sourceTile;
        int across;
        Vec2i acrossTile;
        bool acrossDeep;
    };
    std::vector<PairCheck> pairs;
    const int pairBatch = 4096;
    const auto flushPairs = [&] {
        if (pairs.empty()) return;
        std::vector<SampleRequest> requests;
        requests.reserve(pairs.size() * 2);
        for (const auto& pair : pairs) {
            requests.push_back({pair.sourceRegion, pair.sourceTile});
            if (!pair.acrossDeep)
                requests.push_back({pair.across, pair.acrossTile});
        }
        sampleBatch(requests);
        size_t at = 0;
        for (const auto& pair : pairs) {
            const bool sourceWet = wetFlags[at++];
            bool acrossWet = true;
            if (!pair.acrossDeep) acrossWet = wetFlags[at++];
            if (!sourceWet || !acrossWet) continue;
            if (pair.acrossDeep) {
                connectDeep(pair.across);
                continue;
            }
            auto [it, inserted] = seen.try_emplace(pair.across);
            const int index =
                pair.acrossTile.y % Side * Side + pair.acrossTile.x % Side;
            if (it->second.test(index)) continue;
            it->second.set(index);
            regionOcean[pair.across] = 1;
            wetQueue.push_back({pair.across, pair.acrossTile});
        }
        pairs.clear();
    };
    for (int i = 0; i < int(regions.size()); ++i) {
        if (!regions[i].oceanSource || regions[i].deep) continue;
        const int x = i % width * Side, z = i / width * Side;
        const auto next = neighbors(i);
        for (size_t side = 0; side < next.size(); ++side) {
            const int across = next[side];
            if (across < 0 || !regions[across].possibleOcean) continue;
            if (regions[across].oceanSource) continue;
            const auto edge = Directions[side];
            for (int d = 0; d < Side; ++d) {
                const Vec2i inside{x + (edge.x < 0   ? 0
                                        : edge.x > 0 ? Side - 1
                                                     : d),
                                   z + (edge.y < 0   ? 0
                                        : edge.y > 0 ? Side - 1
                                                     : d)};
                const Vec2i outside{x + (edge.x < 0   ? -1
                                         : edge.x > 0 ? Side
                                                      : d),
                                    z + (edge.y < 0   ? -1
                                         : edge.y > 0 ? Side
                                                      : d)};
                pairs.push_back({i, inside, across, canonical(outside),
                                 regions[across].deep});
                if (int(pairs.size()) >= pairBatch) flushPairs();
            }
        }
    }
    flushPairs();
    constexpr size_t ExpandBatch = 4096;
    for (;;) {
        std::vector<SampleRequest> batch;
        while (!deepQueue.empty()) {
            const int i = deepQueue.back();
            deepQueue.pop_back();
            const int x = i % width * Side, z = i / width * Side;
            const auto next = neighbors(i);
            for (size_t side = 0; side < next.size(); ++side) {
                const int across = next[side];
                if (across < 0 || !regions[across].possibleOcean) continue;
                if (regions[across].deep) {
                    connectDeep(across);
                    continue;
                }
                if (regions[across].oceanSource) continue;
                const auto edge = Directions[side];
                for (int d = 0; d < Side; ++d) {
                    const Vec2i p{x + (edge.x < 0   ? -1
                                       : edge.x > 0 ? Side
                                                    : d),
                                  z + (edge.y < 0   ? -1
                                       : edge.y > 0 ? Side
                                                    : d)};
                    markCandidate(across, p, batch);
                }
            }
        }
        size_t expanded = 0;
        while (!wetQueue.empty() && expanded < ExpandBatch) {
            const auto current = wetQueue.front();
            wetQueue.pop_front();
            ++expanded;
            for (const auto dir : Directions) {
                const auto p =
                    canonical({current.tile.x + dir.x, current.tile.y + dir.y});
                const int across = p.y / Side * width + p.x / Side;
                if (across < 0 || across >= int(regions.size()) ||
                    !regions[across].possibleOcean)
                    continue;
                if (regions[across].deep)
                    connectDeep(across);
                else if (!regions[across].oceanSource)
                    markCandidate(across, p, batch);
            }
        }
        if (batch.empty()) {
            if (deepQueue.empty() && wetQueue.empty()) break;
            continue;
        }
        sampleBatch(batch);
        for (size_t k = 0; k < batch.size(); ++k) {
            if (!wetFlags[k]) continue;
            const auto& request = batch[k];
            regionOcean[request.region] = 1;
            wetQueue.push_back({request.region, request.tile});
        }
    }
    oceanRegionsReady.store(true, std::memory_order_release);
}

bool GeneratedHydrology::regionHasOcean(int region) const {
    const auto& water = regions[region];
    if (water.oceanSource) return true;
    if (isSphere() && !connectedSphereOcean())
        return water.nearOcean && water.possibleOcean;
    if (!canProjectOcean(water)) return false;
    const auto key = oceanKey(region, SeaY);
    const auto containsWater = [&](const Footprint& survey) {
        const auto it = survey.masks.find(region);
        return it != survey.masks.end() &&
               std::any_of(it->second.bits.begin(), it->second.bits.end(),
                           [](uint64_t word) { return word != 0; });
    };
    if (isSphere() && connectedSphereOcean()) {
        if (oceanRegionsReady.load(std::memory_order_acquire))
            return regionOcean[region] != 0;
        Cached ready;
        {
            std::lock_guard lock(cacheMutex);
            if (const auto it = cache.find(key); it != cache.end())
                ready = it->second.value;
        }
        if (ready.valid()) return containsWater(*ready.get());
        bool aborted = false;
        const bool found = containsWater(
            surveyConnectedOcean(region, SeaY, {}, true, 4000000, &aborted));
        if (!aborted) return found;
        std::call_once(oceanRegionsOnce, [this] { computeOceanRegions(); });
        return regionOcean[region] != 0;
    }
    if (!oceanAcrossBasins) return containsWater(*footprint(key));
    Cached ready;
    {
        std::lock_guard lock(cacheMutex);
        if (const auto it = cache.find(key); it != cache.end())
            ready = it->second.value;
    }
    if (ready.valid()) return containsWater(*ready.get());
    // The map label needs one connected wet tile. A partial search still
    // publishes its proven connectivity, but never caches an incomplete mask.
    return containsWater(surveyConnectedOcean(region, SeaY, {}, true));
}

bool GeneratedHydrology::hasLandmarkWater(int x0, int z0, int x1,
                                          int z1) const {
    if (!landmarks.any()) return false;
    for (int z = z0; z < z1; ++z)
        for (int x = x0; x < x1; ++x)
            if (landmarks.waterAt(x, z, -1, false).wet()) return true;
    return false;
}

std::vector<uint16_t> GeneratedHydrology::refinedLakeCoverage(
    const std::function<bool()>& cancelled) const {
    std::vector<uint32_t> ids;
    ids.reserve(basins.size());
    for (const auto& [id, basin] : basins) ids.push_back(id);
    std::sort(ids.begin(), ids.end());
    std::vector<std::atomic<uint32_t>> counts(regions.size());
    std::atomic<size_t> next = 0;
    std::atomic_bool stop = false;
    const auto work = [&] {
        for (size_t k; !stop && (k = next++) < ids.size();) {
            if (stopped(cancelled)) {
                stop = true;
                break;
            }
            const auto lake = footprint((uint64_t(ids[k]) << 1) | 1);
            if (lake->ocean &&
                generatorVersion >= WorldMeta::DrainageNetworkVersion)
                continue;
            for (const auto& [region, mask] : lake->masks) {
                uint32_t wet = 0;
                for (const auto word : mask.bits) wet += std::popcount(word);
                counts[region] += wet;
            }
        }
    };
    const unsigned threads =
        std::clamp(std::thread::hardware_concurrency(), 1u, 8u);
    std::vector<std::thread> pool;
    for (unsigned i = 1; i < threads; ++i) pool.emplace_back(work);
    work();
    for (auto& thread : pool) thread.join();
    if (stop) return {};
    std::vector<uint16_t> result(regions.size());
    for (size_t i = 0; i < counts.size(); ++i)
        result[i] = uint16_t(std::min<uint32_t>(counts[i], Area));
    return result;
}

uint32_t GeneratedHydrology::catchment(int region) const {
    return regions[region].catchment;
}

const GeneratedHydrology::Basin* GeneratedHydrology::basin(uint32_t id) const {
    const auto it = basins.find(id);
    return it == basins.end() ? nullptr : &it->second;
}

GeneratedHydrology::Lake GeneratedHydrology::lake(uint32_t id) const {
    if (const auto cached = reachLakeMasks.find(id);
        cached != reachLakeMasks.end())
        return cached->second.lake;
    return basin(id) ? footprint((uint64_t(id) << 1) | 1)->lake : Lake{};
}

int GeneratedHydrology::ceiling(int region) const {
    const auto& r = regions[region];
    const auto channel = riverCeilings.find(region);
    int top = channel != riverCeilings.end() ? channel->second : -1;
    if (r.nearOcean || canProjectOcean(r)) top = std::max(top, SEA_LEVEL_Y);
    const auto include = [&](const Basin& basin) {
        top = std::max(top, basin.sillY - 1);
        if (basin.coastal) top = std::max(top, SEA_LEVEL_Y);
    };
    if (r.shore == SharedShore) {
        for (int i : shoreNeighborhood(region))
            if (i >= 0)
                if (const auto* b = basin(regions[i].body)) include(*b);
    } else if (r.shore >= 0) {
        include(basins.at(uint32_t(r.shore) + 2));
    }
    if (landmarks.any())
        top = std::max(top,
                       landmarks.regionCeiling(region % width, region / width));
    return top;
}

bool GeneratedHydrology::needsRefinement(int x0, int z0, int x1, int z1) const {
    for (int z = z0; z < z1; z += Side - z % Side)
        for (int x = x0; x < x1; x += Side - WorldWrap::mod(x, Side)) {
            const int i = regionAt(x, z);
            if (i < 0) continue;
            const auto& r = regions[i];
            if (r.shore != -1 ||
                (canProjectOcean(r) && !(r.deep && r.oceanSource)))
                return true;
        }
    return false;
}

int GeneratedHydrology::waterCeilingAt(int x, int z) const {
    if (isSphere()) {
        const auto canonical = canonicalTile({x, z});
        x = canonical.x;
        z = canonical.y;
    }
    const int i = regionAt(x, z);
    int top = i < 0 ? -1 : ceiling(i) + 1;
    if (landmarks.any())
        top = std::max(top, landmarks.ceilingAt(double(x), double(z)) + 1);
    return top;
}

WaterSurface GeneratedHydrology::certifiedSeaAt(int x, int z) const {
    if (isSphere()) {
        const auto canonical = canonicalTile({x, z});
        x = canonical.x;
        z = canonical.y;
    }
    const int i = regionAt(x, z);
    if (i >= 0 && regions[i].deep && regions[i].oceanSource) return {SeaY, Sea};
    return {};
}

WaterSurface GeneratedHydrology::previewWaterAt(int x, int z, int groundY,
                                                bool surveyLakes,
                                                bool* resolved) const {
    if (resolved) *resolved = true;
    if (isSphere()) {
        const auto canonical = canonicalTile({x, z});
        x = canonical.x;
        z = canonical.y;
    } else if (wrapZ) {
        z = int(WorldWrap::mod(z, height * Side));
    }
    if (isSphere() && !connectedSphereOcean() && groundY < SEA_LEVEL_Y)
        return {SeaY, Sea};
    const auto channel = riverAt(x, z);
    const int i = regionAt(x, z);
    if (i < 0) return {};
    const auto& r = regions[i];
    WaterSurface standing;
    bool complete = true;
    const auto ready = [&](uint64_t key) -> std::shared_ptr<const Footprint> {
        Cached cached;
        {
            std::lock_guard lock(cacheMutex);
            const auto it = cache.find(key);
            if (it == cache.end()) return {};
            cached = it->second.value;
        }
        if (cached.wait_for(std::chrono::seconds(0)) !=
            std::future_status::ready)
            return {};
        return cached.get();
    };
    const int index = z % Side * Side + int(WorldWrap::mod(x, Side));
    const auto contains = [&](const Footprint& wet) {
        const auto mask = wet.masks.find(i);
        return mask != wet.masks.end() && mask->second.test(index);
    };
    if (r.deep && r.oceanSource) {
        standing = {SeaY, Sea};
    } else if (canProjectOcean(r)) {
        // Low elevation alone doesn't connect a column to the ocean.
        // The first LOD pass must not guess while the survey is pending.
        if (const auto sea = ready(oceanKey(i, SeaY))) {
            if (contains(*sea)) standing = {SeaY, Sea};
        } else {
            complete = false;
        }
    }
    if (!standing.wet() && r.shore != -1) {
        const int seed = lakeSeedAt(i, {x, z});
        if (seed >= 0) {
            const uint32_t id = uint32_t(seed) + 2;
            const auto retained = outletLakes.find(id);
            const auto key = (uint64_t(id) << 1) | 1;
            const auto lake = retained != outletLakes.end() ? retained->second
                              : surveyLakes                 ? footprint(key)
                                                            : ready(key);
            if (lake) {
                if (contains(*lake))
                    standing = {lake->lake.surfaceY, lake->ocean ? Sea : id};
            } else {
                complete = false;
            }
        }
    }
    if (!standing.wet() && landmarks.any())
        standing = landmarks.waterAt(
            double(x), double(z), groundY,
            channel &&
                channel->distance <=
                    channel->radius + GeneratedHydrology::RiverBankWidth);
    if (channel && channel->distance <= channel->radius &&
        (!boundedBanks || !standing.wet()) &&
        channel->water.surfaceY > standing.surfaceY &&
        channel->water.depth(groundY) > 0 &&
        (generatorVersion < WorldMeta::GroundedSpringVersion ||
         groundY >= channel->bedY - 2) &&
        channel->water.depth(groundY) <= MaxRiverDepth)
        return channel->water;
    if (resolved) *resolved = complete || standing.wet();
    return standing;
}

WaterSurface GeneratedHydrology::waterAt(int x, int z, int groundY) const {
    if (isSphere()) {
        const auto canonical = canonicalTile({x, z});
        x = canonical.x;
        z = canonical.y;
    } else if (wrapZ) {
        z = int(WorldWrap::mod(z, height * Side));
    }
    const auto channel = riverAt(x, z);
    if (groundY < 0 && channel) return sampleRiverColumn(x, z).second;
    const auto standing = standingWaterAt(x, z, groundY);
    if (channel && channel->distance <= channel->radius &&
        (!boundedBanks || !standing.wet()) &&
        channel->water.surfaceY > standing.surfaceY &&
        channel->water.surfaceY > groundY + 1 &&
        (generatorVersion < WorldMeta::GroundedSpringVersion ||
         groundY >= channel->bedY - 2) &&
        channel->water.depth(groundY) <= MaxRiverDepth)
        return channel->water;
    return standing;
}

bool GeneratedHydrology::needsLocalGround(int x, int z) const {
    if (!landmarks.any()) return false;
    if (isSphere()) {
        const auto tile = canonicalTile({x, z});
        return landmarks.needsLocalGround(tile.x, tile.y);
    }
    if (wrapZ) z = int(WorldWrap::mod(z, height * Side));
    x = int(WorldWrap::mod(x, periodX()));
    return landmarks.needsLocalGround(double(x), double(z));
}

bool GeneratedHydrology::wetAtPoint(int x, int z) const {
    if (isSphere()) {
        const auto canonical = canonicalTile({x, z});
        x = canonical.x;
        z = canonical.y;
    } else if (wrapZ) {
        z = int(WorldWrap::mod(z, height * Side));
    }
    const int region = regionAt(x, z);
    if (region < 0) return false;
    if (!isSphere())
        x = int(WorldWrap::mod(x, periodX()));
    else {
        const auto canonical = canonicalTile({x, z});
        x = canonical.x;
        z = canonical.y;
    }
    if (riverAt(x, z)) return sampleRiverColumn(x, z).second.wet();
    const auto& water = regions[region];
    if (water.deep && water.oceanSource) return true;
    if (water.shore == -1 && !canProjectOcean(water) &&
        !(isSphere() && landmarks.needsLocalGround(x, z)))
        return false;
    const auto data = terrain(region);
    return standingWaterAt(x, z, groundAt(data, {x, z}), OceanQuery::Point)
        .wet();
}

WaterSurface GeneratedHydrology::standingWaterAt(int x, int z, int groundY,
                                                 OceanQuery query) const {
    if (isSphere()) {
        const auto canonical = canonicalTile({x, z});
        x = canonical.x;
        z = canonical.y;
        if (!connectedSphereOcean() && groundY < SEA_LEVEL_Y)
            return {SeaY, Sea};
    } else if (wrapZ) {
        z = int(WorldWrap::mod(z, height * Side));
    }
    const int i = regionAt(x, z);
    if (i < 0) return {};
    const auto& r = regions[i];
    if (r.deep && r.oceanSource) return {SeaY, Sea};
    const bool probeOutlet = query == OceanQuery::Outlet;
    const int index = z % Side * Side + int(WorldWrap::mod(x, Side));
    if ((probeOutlet ? canSurveyOcean(r) : canProjectOcean(r)) &&
        (generatorVersion >= WorldMeta::LandformWetlandVersion
             ? groundY <= SEA_LEVEL_Y
             : groundY < SEA_LEVEL_Y) &&
        (probeOutlet ? oceanConnectedAt(i, {x, z})
         : query == OceanQuery::Point && oceanAcrossBasins
             ? surveyedOceanAt(i, {x, z})
             : footprint(oceanKey(i, SeaY))->masks.at(i).test(index)))
        return {SeaY, Sea};
    if (const int seed = lakeSeedAt(i, {x, z}); seed >= 0) {
        const uint32_t id = uint32_t(seed) + 2;
        const auto& basin = basins.at(id);
        const int shoreFloor =
            generatorVersion >= WorldMeta::LandformWetlandVersion ? 0 : 1;
        if (groundY + shoreFloor >= basin.sillY &&
            !(basin.coastal && groundY < SEA_LEVEL_Y))
            goto after_lake;
        const ReachLakeMask* compact = nullptr;
        std::shared_ptr<const Footprint> wet;
        if (probeOutlet) {
            const auto cached = reachLakeMasks.find(id);
            if (cached != reachLakeMasks.end()) compact = &cached->second;
        }
        if (!compact) {
            wet = footprint((uint64_t(id) << 1) | 1);
            if (probeOutlet) {
                const size_t bytes = sizeof(ReachLakeMask) +
                                     wet->masks.size() * (sizeof(Mask) + 64);
                if (bytes <= ReachLakeMaskBudget - reachLakeMaskBytes) {
                    auto [it, inserted] = reachLakeMasks.try_emplace(
                        id, ReachLakeMask{wet->lake, wet->ocean, wet->masks});
                    if (inserted) reachLakeMaskBytes += bytes;
                    compact = &it->second;
                }
            }
        }
        const auto& masks = compact ? compact->masks : wet->masks;
        if (const auto it = masks.find(i);
            it != masks.end() && it->second.test(index))
            return {compact ? compact->lake.surfaceY : wet->lake.surfaceY,
                    (compact ? compact->ocean : wet->ocean) ? Sea : id};
    }
after_lake:
    // River construction may not use a landmark pocket as an outlet lake:
    // pockets are shallow side water that follows the reach, not receivers.
    if (landmarks.any() && query != OceanQuery::Outlet) {
        const auto channel = riverAt(x, z);
        const bool bank =
            channel && channel->distance <=
                           channel->radius + GeneratedHydrology::RiverBankWidth;
        const auto pocket =
            landmarks.waterAt(double(x), double(z), groundY, bank);
        if (pocket.wet()) return pocket;
    }
    return {};
}

void GeneratedHydrology::Mask::set(int index) {
    bits[index / WordSize] |= uint64_t(1) << (index % WordSize);
}

void GeneratedHydrology::Mask::reset(int index) {
    bits[index / WordSize] &= ~(uint64_t(1) << (index % WordSize));
}

bool GeneratedHydrology::Mask::test(int index) const {
    return (bits[index / WordSize] >> (index % WordSize)) & 1;
}

bool GeneratedHydrology::Mask::matches(int x0, int z0, int x1, int z1,
                                       bool wet) const {
    for (int x = x0; x < x1;) {
        const int word = x / WordSize;
        const int next = std::min(x1, (word + 1) * WordSize);
        const uint64_t mask = (~uint64_t(0) << (x % WordSize)) &
                              (~uint64_t(0) >> ((word + 1) * WordSize - next));
        for (int z = z0; z < z1; ++z)
            if ((bits[z * (Side / WordSize) + word] & mask) != (wet ? mask : 0))
                return false;
        x = next;
    }
    return true;
}

bool GeneratedHydrology::uniformWater(int x0, int z0, int x1, int z1,
                                      uint32_t expectedBody,
                                      bool certifiedOnly) const {
    for (int z = z0; z < z1;) {
        const int depth = std::min(z1 - z, Side - z % Side);
        for (int x = x0; x < x1;) {
            const int localX = int(WorldWrap::mod(x, Side));
            const int span = std::min(x1 - x, Side - localX);
            const int i = regionAt(x, z);
            if (i < 0) return expectedBody == 0;
            if (isSphere() && landmarks.any() &&
                landmarks.pocket(landforms::LandmarkBodyBase + uint32_t(i) * 4))
                return false;
            const auto& r = regions[i];
            const auto matches = [&](const Mask& mask, bool wet) {
                return mask.matches(localX, z % Side, localX + span,
                                    z % Side + depth, wet);
            };
            if (r.deep && r.oceanSource) {
                if (expectedBody != Sea) return false;
            } else if (certifiedOnly) {
                if (expectedBody) return false;
            } else {
                bool seaMatches = false;
                if (canProjectOcean(r)) {
                    const auto sea = footprint(oceanKey(i, SeaY));
                    if (expectedBody == Sea)
                        seaMatches = matches(sea->masks.at(i), true);
                    else if (!matches(sea->masks.at(i), false))
                        return false;
                }
                if (expectedBody == Sea && !seaMatches) {
                    if (r.shore < 0) return false;
                    const auto& basin = basins.at(uint32_t(r.shore) + 2);
                    if (!basin.coastal) return false;
                    const auto coast = footprint((uint64_t(basin.id) << 1) | 1);
                    const auto mask = coast->masks.find(i);
                    if (!coast->ocean || mask == coast->masks.end() ||
                        !matches(mask->second, true))
                        return false;
                } else if (expectedBody != Sea) {
                    const auto lakeMatches = [&](uint32_t id) {
                        const auto lake = footprint((uint64_t(id) << 1) | 1);
                        const auto mask = lake->masks.find(i);
                        if (expectedBody == id && lake->ocean) return false;
                        const bool wet = expectedBody == id;
                        return mask == lake->masks.end()
                                   ? !wet
                                   : matches(mask->second, wet);
                    };
                    if (expectedBody) {
                        if (!basin(expectedBody) || !lakeMatches(expectedBody))
                            return false;
                    } else if (r.shore == SharedShore) {
                        std::array<uint32_t, 9> seen{};
                        size_t count = 0;
                        for (int next : shoreNeighborhood(i)) {
                            if (next < 0) continue;
                            const uint32_t id = regions[next].body;
                            if (id <= Sea ||
                                std::find(seen.begin(), seen.begin() + count,
                                          id) != seen.begin() + count)
                                continue;
                            if (!lakeMatches(id)) return false;
                            seen[count++] = id;
                        }
                    } else if (r.shore >= 0 &&
                               !lakeMatches(uint32_t(r.shore) + 2)) {
                        return false;
                    }
                }
            }
            x += span;
        }
        z += depth;
    }
    return true;
}

const std::vector<int16_t>& GeneratedHydrology::seaThresholds() const {
    std::call_once(seaThresholdsOnce, [&] {
        // Certify a connected coarse interior without scanning every tile.
        // Each deep region is below the maximum neighboring regional height,
        // or the shelf's seabed ceiling. Mixed coasts are surveyed on demand.
        std::vector<int16_t> bounds(regions.size(), SeaY);
        std::array<std::vector<int>, SeaY> frontier;
        oceanThreshold.assign(regions.size(), SeaY);
        for (int i = 0; i < int(regions.size()); ++i) {
            if (!regions[i].deep || !regions[i].oceanSource) continue;
            int depth = 0;
            const auto c = center(i);
            for (int dz = -1; dz <= 1; ++dz)
                for (int dx = -1; dx <= 1; ++dx) {
                    int zz = c.y + dz * Side;
                    if (!isSphere())
                        zz = wrapZ ? int(WorldWrap::mod(zz, height * Side))
                                   : std::clamp(zz, 0, height * Side - 1);
                    const int j = regionAt(c.x + dx * Side, zz);
                    depth = std::max(depth, ground[j].y + 2);
                }
            bounds[i] = int16_t(std::min(SeaY, depth));
            if (bounds[i] == SeaY) continue;
            if (wrapZ || connectedSphereOcean() || i / width == 0 ||
                i / width == height - 1) {
                oceanThreshold[i] = bounds[i];
                frontier[bounds[i]].push_back(i);
            }
        }
        for (int level = 0; level < SeaY; ++level)
            for (size_t k = 0; k < frontier[level].size(); ++k) {
                const int i = frontier[level][k];
                for (const int j : neighbors(i)) {
                    if (j < 0 || bounds[j] == SeaY) continue;
                    const int threshold = std::max<int>(bounds[j], level);
                    if (threshold >= oceanThreshold[j]) continue;
                    oceanThreshold[j] = int16_t(threshold);
                    frontier[threshold].push_back(j);
                }
            }
    });
    return oceanThreshold;
}

bool GeneratedHydrology::uniformLoweredSea(int x0, int z0, int x1, int z1,
                                           int level) const {
    if (level <= 0) return false;
    const auto& thresholds = seaThresholds();
    for (int z = z0; z < z1; z += Side - WorldWrap::mod(z, Side))
        for (int x = x0; x < x1; x += Side - WorldWrap::mod(x, Side)) {
            const int i = regionAt(x, z);
            if (i < 0 || thresholds[i] > level) return false;
        }
    return true;
}

StorageCurve GeneratedHydrology::storageCurve(uint32_t body) const {
    if (body != Sea) {
        if (basin(body))
            return StorageCurve(footprint((uint64_t(body) << 1) | 1)->storage);
        if (const auto* pocket = landmarks.pocket(body)) {
            if (isSphere()) {
                // A sphere wetland owns a mosaic of shallow columns with
                // different natural tops. Count the actual generated volume
                // once per canonical column, excluding reaches and lakes.
                const auto* owner = landmarks.ownerForBody(body);
                const int rx = int(owner->region.x), rz = int(owner->region.y);
                const auto local = terrain(rz * width + rx);
                const TerrainSampler sampler(local);
                StorageCurve::Levels storage{};
                for (int z = rz * Side; z < (rz + 1) * Side; ++z)
                    for (int x = rx * Side; x < (rx + 1) * Side; ++x) {
                        if (!landmarks.needsLocalGround(x, z)) continue;
                        const int floor =
                            int(std::floor(carve(x, z, sampler.surface(x, z))));
                        const auto water = standingWaterAt(x, z, floor);
                        if (water.body != body) continue;
                        for (int y = floor + 1; y < water.surfaceY; ++y)
                            storage[y + 1] += water.fillAt(y, floor);
                    }
                for (int y = 1; y <= WORLD_HEIGHT_Y; ++y)
                    storage[y] += storage[y - 1];
                return StorageCurve(std::move(storage));
            }
            const int floor = std::max(0, pocket->bedY);
            const int top = std::min(WORLD_HEIGHT_Y, pocket->levelY);
            if (top > floor) {
                const auto area = WaterVolume(std::max(
                    1.0, 3.141592653589793 * pocket->radius * pocket->radius));
                return StorageCurve::constantArea(area, floor, top);
            }
        }
        return StorageCurve({});
    }

    // Deep regions contribute their full area at the sampled regional depth.
    // Along the shelf, sample a regular lattice only in coastal candidates.
    // The open ocean dominates the budget. Small inland lakes use tile data.
    constexpr int stride = Side / 4;
    const auto& thresholds = seaThresholds();
    StorageCurve::Levels areas{}, initial{}, storage{};
    const auto admit = [&](int floor, int connection, WaterVolume weight) {
        const int first = std::max(floor + 1, connection);
        if (first > SeaY) return;
        areas[first] += weight;
        initial[first] += weight * (first - floor - 1);
    };
    for (int i = 0; i < int(regions.size()); ++i) {
        const auto& r = regions[i];
        if (r.deep && r.oceanSource) {
            const int floor = std::clamp(ground[i].y + 1, 1, SeaY - 1);
            admit(floor, thresholds[i], Area);
        } else if (r.oceanSource) {
            const auto local = terrain(i);
            const auto c = center(i);
            const int x0 = c.x - Side / 2, z0 = c.y - Side / 2;
            int link = SeaY;
            for (int n : neighbors(i))
                if (n >= 0) link = std::min<int>(link, thresholds[n]);
            // The coast samples approximate wetted area below the
            // region's certified connection at the original sea level.
            for (int z = stride / 2; z < Side; z += stride)
                for (int x = stride / 2; x < Side; x += stride)
                    admit(groundAt(local, {x0 + x, z0 + z}) + 1, link,
                          stride * stride);
        }
    }
    WaterVolume area = 0;
    for (int y = 1; y <= WORLD_HEIGHT_Y; ++y) {
        area += areas[y];
        storage[y] = storage[y - 1] +
                     (y <= SeaY ? (area + initial[y]) * WaterUnitsPerBlock : 0);
    }
    return StorageCurve(std::move(storage));
}

bool GeneratedHydrology::connectedAt(uint32_t body, int x, int z,
                                     int level) const {
    if (isSphere()) {
        const auto canonical = canonicalTile({x, z});
        x = canonical.x;
        z = canonical.y;
    } else if (wrapZ) {
        z = int(WorldWrap::mod(z, height * Side));
    }
    const int i = regionAt(x, z);
    if (body == Sea) {
        if (i < 0 || level <= 0) return false;
        level = std::min(level, SeaY);
        // SeaY is also the threshold table's "not certified" sentinel.
        // At full tide only a known deep source can skip the shore survey.
        if (level == SeaY ? regions[i].deep && regions[i].oceanSource
                          : seaThresholds()[i] <= level)
            return true;
        const auto survey = footprint(oceanKey(i, level));
        return survey->masks.at(i).test(z % Side * Side +
                                        WorldWrap::mod(x, Side));
    }
    if (landmarks.pocket(body)) {
        if (isSphere()) {
            const auto channel = riverAt(x, z);
            if (channel &&
                channel->distance <=
                    channel->radius + GeneratedHydrology::RiverBankWidth)
                return false;
        }
        return landmarks.connectedAt(body, x, z, level);
    }
    if (i < 0 || !basin(body)) return false;
    const auto wet = footprint((uint64_t(body) << 1) | 1);
    const auto it = wet->thresholds.find(i);
    if (it == wet->thresholds.end()) return false;
    const int threshold = it->second[z % Side * Side + WorldWrap::mod(x, Side)];
    return threshold >= 0 && threshold <= level;
}

bool GeneratedHydrology::mayContainBody(uint32_t body, int x0, int z0, int x1,
                                        int z1) const {
    if (landmarks.pocket(body))
        return landmarks.mayContainBody(body, x0, z0, x1, z1, width);
    for (int z = std::max(0, z0); z < z1; z += Side - z % Side)
        for (int x = x0; x < x1; x += Side - WorldWrap::mod(x, Side)) {
            const int i = regionAt(x, z);
            if (i < 0) continue;
            const auto& r = regions[i];
            if (body == Sea) {
                if (r.oceanSource || canProjectOcean(r) ||
                    (connectCoastalBasins && r.shore != -1))
                    return true;
            } else if (r.shore == SharedShore) {
                for (const int next : shoreNeighborhood(i))
                    if (next >= 0 && regions[next].body == body) return true;
            } else if (r.shore >= 0 && uint32_t(r.shore) + 2 == body) {
                return true;
            }
        }
    return false;
}
