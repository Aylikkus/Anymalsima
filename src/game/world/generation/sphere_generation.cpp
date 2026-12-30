#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <functional>
#include <limits>
#include <queue>
#include <span>
#include <vector>

#include "core/measurement.hpp"
#include "core/profiling.hpp"
#include "world/generation/feature_trace.hpp"
#include "world/generation/features/regional.hpp"
#include "world/generation/height_profile.hpp"
#include "world/generation/ice_grave.hpp"
#include "world/generation/landforms.hpp"
#include "world/generation/landmark_topology.hpp"
#include "world/generation/terrain_sampler.hpp"
#include "world/generation/world_generator.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/preview/preview_river_clip.hpp"
#include "world/save/world_meta.hpp"
#include "world/topology/surface_field.hpp"

namespace {

BiomeType biomeFor(float temperatureC) {
    if (temperatureC < -10) return BiomeType::POLAR;
    if (temperatureC < 0) return BiomeType::TUNDRA;
    if (temperatureC < 15) return BiomeType::TEMPERATE;
    if (temperatureC < 25) return BiomeType::SUBTROPICAL;
    if (temperatureC < 35) return BiomeType::TROPICAL;
    return BiomeType::SCORCHING;
}

RiverFlowDirection flowFromStep(int dx, int dz) {
    if (dx == 0 && dz == -1) return RiverFlowDirection::N;
    if (dx == 1 && dz == -1) return RiverFlowDirection::NE;
    if (dx == 1 && dz == 0) return RiverFlowDirection::E;
    if (dx == 1 && dz == 1) return RiverFlowDirection::SE;
    if (dx == 0 && dz == 1) return RiverFlowDirection::S;
    if (dx == -1 && dz == 1) return RiverFlowDirection::SW;
    if (dx == -1 && dz == 0) return RiverFlowDirection::W;
    if (dx == -1 && dz == -1) return RiverFlowDirection::NW;
    return RiverFlowDirection::NO;
}

// A cliff ridge may span its whole 3x3 cell. The Torus pass removes cells
// that touch generated water after hydrology; this is the same rule on the
// canonical sphere atlas. The ridge fades before the cell edge, so the cell's
// own canonical regions are its complete footprint and no per-axis wrap is
// needed.
void removeWetSphereCliffs(World& world, std::span<const uint16_t> lakeCoverage,
                           const std::function<bool()>& shouldCancel) {
    const int w = world.width, h = world.height;
    const size_t count = size_t(std::max(w, 0)) * size_t(std::max(h, 0));
    if (w <= 0 || h <= 0 || lakeCoverage.size() != count) return;
    constexpr int Side = WorldWrap::RegionSize;
    const auto pocketFeatures =
        FeatureMask::SWAMP | FeatureMask::MARSH | FeatureMask::OASIS;
    const auto wetFeatures =
        pocketFeatures | FeatureMask::LAKE | FeatureMask::DELTA;
    const bool continental =
        world.generatorVersion >= WorldMeta::WideRiverVersion &&
        std::max(w, h) > 512;
    const auto wetAt = [&](int x, int z) {
        if (x < 0 || z < 0 || x >= w || z >= h) return false;
        const size_t i = size_t(z) * size_t(w) + size_t(x);
        const Region& region = world.regions[i];
        const int tx = int(region.coord.x) * Side;
        const int tz = int(region.coord.y) * Side;
        if (region.land_height_m < SEA_LEVEL_Y ||
            region.river.flow != RiverFlowDirection::NO ||
            region.hasFeature(wetFeatures) || lakeCoverage[i] != 0)
            return true;
        if (!world.hydrology) return false;
        if (continental)
            return world.hydrology->mayHaveStandingWater(int(i)) ||
                   world.hydrology->regionHasOcean(int(i));
        return world.hydrology->hasChannel(tx, tz, tx + Side, tz + Side) ||
               world.hydrology->regionHasOcean(int(i));
    };
    for (Region& region : world.regions) {
        if (shouldCancel()) return;
        if (!region.hasFeature(FeatureMask::CLIFF)) continue;
        const auto cell = landforms::cliffCellAt(int(region.coord.x),
                                                 int(region.coord.y), w, h);
        bool wet = false;
        for (int z = cell.startZ; z < cell.endZ && !wet; ++z)
            for (int x = cell.startX; x < cell.endX && !wet; ++x)
                wet = wetAt(x, z);
        if (wet) region.removeFeature(FeatureMask::CLIFF);
    }
}

// Badlands and salt flats partition the canonical atlas into clipped cells.
// Selecting a cell once and stamping its cover keeps both aliases of a
// seam-crossing owner on the same canonical record.
//
void selectSphereClusterFamily(World& world, landforms::ClusterFamily family,
                               const std::function<bool()>& shouldCancel) {
    const int w = world.width, h = world.height;
    if (w <= 0 || h <= 0 || world.regions.size() != size_t(w) * size_t(h))
        return;
    const SurfaceTopology topology = world.topology();
    if (!topology.isSphere()) return;
    const SurfaceField field = SurfaceField::fromWorld(world);
    const uint32_t seed = uint32_t(world.genSettings.feature_seed);
    const bool salt = family == landforms::ClusterFamily::SaltFlats;
    const int cellRegions =
        salt ? landforms::SaltFlatsCellRegions : landforms::BadlandsCellRegions;
    for (int cz = 0; cz < h; cz += cellRegions) {
        if (shouldCancel()) return;
        for (int cx = 0; cx < w; cx += cellRegions) {
            const landforms::seam::RegionCell cell =
                landforms::seam::canonicalCellAt(cx, cz, cellRegions,
                                                 cellRegions, w, h);
            if (!cell.valid()) continue;
            const int64_t repX = cell.startX + cell.sizeX / 2;
            const int64_t repZ = cell.startZ + cell.sizeZ / 2;
            const auto cluster =
                landforms::clusterAtSphere(family, repX, repZ, seed, topology);
            if (!cluster.active || !cluster.fitsSphere(w, h)) continue;
            const Region& centre =
                world.regions[size_t(repZ) * size_t(w) + size_t(repX)];
            if (!landforms::siteEligible(centre)) continue;
            if (centre.land != LandType::PLAINS &&
                centre.land != LandType::HILLS)
                continue;
            const double x = (repX + .5) * WorldWrap::RegionSize;
            const double z = (repZ + .5) * WorldWrap::RegionSize;
            // Dry provinces use the prevailing climate before local
            // proximity to water raises the regional humidity.
            if (field.humidity(topology.directionAt(x, z)) >= .50f) continue;
            if (salt) {
                if (centre.temperature_c <= 10) continue;
                // A salt pan never opens on top of a badlands province. Both
                // footprints are compared through the seam kernel so a pair
                // meeting across an atlas edge still resolves once.
                const auto badlands = landforms::clusterAtSphere(
                    landforms::ClusterFamily::Badlands, repX, repZ, seed,
                    topology);
                if (badlands.active && badlands.fitsSphere(w, h)) {
                    const double gap = landforms::seam::ownerDistance(
                        topology, cluster.centerX, cluster.centerZ,
                        badlands.centerX, badlands.centerZ);
                    const double reach =
                        std::max(cluster.radiusX, cluster.radiusZ) +
                        std::max(badlands.radiusX, badlands.radiusZ);
                    if (gap < reach) continue;
                }
                // The pan is one solid disc. A river or water region whose
                // square the disc reaches would leave a wall or a wet hole;
                // the cell corners outside the footprint do not matter.
                bool blocked = false;
                for (int z = cell.startZ;
                     z < cell.startZ + cell.sizeZ && !blocked; ++z)
                    for (int x = cell.startX;
                         x < cell.startX + cell.sizeX && !blocked; ++x) {
                        if (!cluster.coversRegionCenter(x, z)) continue;
                        const Region& member =
                            world.regions[size_t(z) * size_t(w) + size_t(x)];
                        blocked = member.river.flow != RiverFlowDirection::NO ||
                                  member.land == LandType::DEEP_WATER ||
                                  member.land == LandType::WATER ||
                                  member.land == LandType::SHORE;
                    }
                if (blocked) continue;
            }
            for (int z = cell.startZ; z < cell.startZ + cell.sizeZ; ++z)
                for (int x = cell.startX; x < cell.startX + cell.sizeX; ++x) {
                    Region& member =
                        world.regions[size_t(z) * size_t(w) + size_t(x)];
                    const bool clusterLand =
                        member.land != LandType::DEEP_WATER &&
                        member.land != LandType::WATER &&
                        member.land != LandType::SHORE;
                    const bool clusterClimate = !member.hasFeature(
                        FeatureMask::ICE_GRAVE | FeatureMask::ICE_SHEET |
                        FeatureMask::GLACIER);
                    const bool riverRegion =
                        member.river.flow != RiverFlowDirection::NO;
                    if (!clusterLand || !clusterClimate || riverRegion)
                        continue;
                    // Match the Torus membership rule: only a region whose
                    // centre the footprint reaches takes the province flag.
                    if (!cluster.coversRegionCenter(x, z)) continue;
                    if (salt) {
                        if (!member.hasFeature(FeatureMask::BADLANDS))
                            member.addFeature(FeatureMask::SALT_FLATS);
                    } else {
                        member.addFeature(FeatureMask::BADLANDS);
                    }
                }
        }
    }
}

// One flat salt-pan level per province, read from the lowest actual base
// height in the cell and stored on every member region. Persisting it in
// `landform_level_m` lets a chunk halo or a distant LOD patch reconstruct the
// same datum without reaching the reference region.
void resolveSphereSaltPanLevels(World& world,
                                const std::function<bool()>& shouldCancel) {
    const int w = world.width, h = world.height;
    if (w <= 0 || h <= 0 || world.regions.size() != size_t(w) * size_t(h))
        return;
    const SurfaceTopology topology = world.topology();
    if (!topology.isSphere()) return;
    const uint32_t seed = uint32_t(world.genSettings.feature_seed);
    std::vector<uint8_t> done(world.regions.size(), 0);
    std::vector<int> levels(world.regions.size(),
                            std::numeric_limits<int>::min());
    // Resolve every province level before lowering any region height, so a
    // neighbouring pan's already-lowered interior cannot pull the next pan
    // below its original base.
    for (int rz = 0; rz < h; ++rz) {
        if (shouldCancel()) return;
        for (int rx = 0; rx < w; ++rx) {
            const size_t index = size_t(rz) * size_t(w) + size_t(rx);
            if (done[index]) continue;
            if (!world.regions[index].hasFeature(FeatureMask::SALT_FLATS))
                continue;
            const auto cluster = landforms::clusterAtSphere(
                landforms::ClusterFamily::SaltFlats, rx, rz, seed, topology);
            if (!cluster.active || !cluster.fitsSphere(w, h)) continue;
            for (int z = cluster.cellStartZ;
                 z < cluster.cellStartZ + cluster.cellSizeZ; ++z)
                for (int x = cluster.cellStartX;
                     x < cluster.cellStartX + cluster.cellSizeX; ++x) {
                    if (x < 0 || z < 0 || x >= w || z >= h) continue;
                    done[size_t(z) * size_t(w) + size_t(x)] = 1;
                }
            int lowest = std::numeric_limits<int>::max();
            // "Actual base height" is the continuous terrain the pan is cut
            // into, not the region's macro ceiling. Sample the uncarved base
            // over the whole cell so a high plateau region cannot raise the
            // pan above its own floor.
            const auto baseData = TerrainNeighborhood::baseCapture(
                world,
                Vec2u{unsigned(cluster.referenceRegionX),
                      unsigned(cluster.referenceRegionZ)},
                false);
            const TerrainSampler base(baseData, false, true);
            for (int z = cluster.cellStartZ;
                 z < cluster.cellStartZ + cluster.cellSizeZ; ++z)
                for (int x = cluster.cellStartX;
                     x < cluster.cellStartX + cluster.cellSizeX; ++x) {
                    if (x < 0 || z < 0 || x >= w || z >= h) continue;
                    for (double dz : {.25, .75})
                        for (double dx : {.25, .75})
                            lowest = std::min(
                                lowest,
                                int(std::floor(base.baseHeight(
                                    (x + dx) * WorldWrap::RegionSize,
                                    (z + dz) * WorldWrap::RegionSize))));
                }
            if (lowest == std::numeric_limits<int>::max()) continue;
            levels[size_t(cluster.cellStartZ) * size_t(w) +
                   size_t(cluster.cellStartX)] = std::max(1, lowest - 4);
        }
    }
    // Apply the stored datum to every member and lower fully internal region
    // heights. Boundary regions keep their original height so the outer high
    // ground still reports the real maximum and the rim can be a cliff.
    for (int rz = 0; rz < h; ++rz) {
        if (shouldCancel()) return;
        for (int rx = 0; rx < w; ++rx) {
            Region& member = world.regions[size_t(rz) * size_t(w) + size_t(rx)];
            if (!member.hasFeature(FeatureMask::SALT_FLATS)) continue;
            const auto cluster = landforms::clusterAtSphere(
                landforms::ClusterFamily::SaltFlats, rx, rz, seed, topology);
            if (!cluster.active || !cluster.fitsSphere(w, h)) continue;
            const int level = levels[size_t(cluster.cellStartZ) * size_t(w) +
                                     size_t(cluster.cellStartX)];
            if (level == std::numeric_limits<int>::min()) continue;
            member.landform_level_m = level;
            const double tx0 = double(rx) * WorldWrap::RegionSize;
            const double tz0 = double(rz) * WorldWrap::RegionSize;
            const double tx1 = tx0 + WorldWrap::RegionSize;
            const double tz1 = tz0 + WorldWrap::RegionSize;
            const bool inside = cluster.distanceAt(tx0, tz0, 0, 0) <= .98 &&
                                cluster.distanceAt(tx1, tz0, 0, 0) <= .98 &&
                                cluster.distanceAt(tx0, tz1, 0, 0) <= .98 &&
                                cluster.distanceAt(tx1, tz1, 0, 0) <= .98;
            if (!inside) continue;
            member.land_height_m = level;
            member.land_height_sea_m = level - SEA_LEVEL_Y;
        }
    }
}

}  // namespace

World WorldGenerator::generateSphere(const WorldGenSettings& settings,
                                     IAssets* assets,
                                     const std::function<bool()>& shouldCancel,
                                     const PreviewStageSink& progress) {
    ANYM_PROFILE_ZONE_NAMED("World generation/GenerateSphere");
    World& world = tempWorld;
    const int w = world.width, h = world.height;
    const int count = w * h;
    if (w <= 0 || h <= 0) return {};
    const SurfaceTopology topology = world.topology();
    if (!topology.valid())
        throw std::runtime_error("invalid sphere atlas topology");
    const SurfaceField field = SurfaceField::fromWorld(world);
    world.regions.resize(size_t(count));
    world.min_temp_c = settings.min_temp_c;
    world.max_temp_c = settings.max_temp_c;
    world.hydrology.reset();

    constexpr double RegionTiles = WorldWrap::RegionSize;
    const double atlas = double(w) * RegionTiles;

    if (progress)
        progress(preview_stage::waterFrame(unsigned(w), unsigned(h), 0,
                                           WorldShape::SphereOctahedral));

    // 1) Deterministic height and crust. Every scalar is evaluated at the
    // region centre's shared sphere direction, so both sides of an atlas seam
    // describe the same surface.
    {
        anym::measure::ScopedPhase phase("World generation/sphere height",
                                         size_t(count));
        parallelRows(0, h, shouldCancel, [&](int z) {
            for (int x = 0; x < w; ++x) {
                Region& r = world.regions[size_t(z) * w + x];
                r = {};
                r.coord = {unsigned(x), unsigned(z)};
                const auto direction = sphere_octahedral::directionFromAtlas(
                    (x + .5) * RegionTiles, (z + .5) * RegionTiles, int(atlas));
                r.height = float(field.elevation(direction));
                r.land = elevationLandType(r.height);
                r.crust = r.height < .45f   ? CrustType::OCEANIC
                          : r.height > .55f ? CrustType::CONTINENTAL
                                            : CrustType::TRANSITIONAL;
                r.land_height_m = HeightProfile::heightToY(r.height);
                r.land_height_sea_m = r.land_height_m - SEA_LEVEL_Y;
                r.water_distance = INT_MAX;
                r.features = FeatureMask::None;
                r.vegetation = VegetationType::NONE;
                r.energy = 0;
            }
        });
    }
    if (shouldCancel()) return {};
    if (progress)
        progress(preview_stage::capture(world, PreviewStageKind::Relief,
                                        progress.maxCellsX,
                                        progress.maxCellsY));

    const auto neighbor = [&](int x, int z, int dx, int dz) {
        const RegionImage from{x, z, x, z, SurfaceTurn::Identity};
        const RegionImage image = topology.stepRegion(from, dx, dz);
        return image.canonicalZ * w + image.canonicalX;
    };

    const auto ocean =
        GeneratedHydrology::sphereOceanRegions(world, shouldCancel);
    if (ocean.empty() || shouldCancel()) return {};

    // 2) Route distance across the octahedral atlas. Open sea supplies
    // moisture to basin floors. Nearby low ground also moderates the climate
    // on slopes, since valley floors can collect seasonal water.
    {
        std::vector<int> lowlandDistance(size_t(count), INT_MAX);
        {
            anym::measure::ScopedPhase phase(
                "World generation/sphere water BFS", size_t(count));
            constexpr std::array<std::pair<int, int>, 4> Steps{
                {{1, 0}, {-1, 0}, {0, 1}, {0, -1}}};
            const auto floodDistance = [&](auto&& at, auto&& source) {
                std::queue<int> queue;
                for (int i = 0; i < count; ++i) {
                    if (!source(i)) continue;
                    at(i) = 0;
                    queue.push(i);
                }
                while (!queue.empty() && !shouldCancel()) {
                    const int i = queue.front();
                    queue.pop();
                    for (const auto [dx, dz] : Steps) {
                        const int next = neighbor(i % w, i / w, dx, dz);
                        if (at(next) <= at(i) + 1) continue;
                        at(next) = at(i) + 1;
                        queue.push(next);
                    }
                }
            };
            floodDistance(
                [&](int i) -> int& { return world.regions[i].water_distance; },
                [&](int i) { return ocean[i]; });
            floodDistance([&](int i) -> int& { return lowlandDistance[i]; },
                          [&](int i) {
                              return world.regions[i].land_height_m <
                                     SEA_LEVEL_Y;
                          });
        }
        if (shouldCancel()) return {};

        // 3) Climate. Latitude is the sphere direction's Y, not the atlas row,
        // so both poles are cold all the way around the atlas boundary.
        // Seasonal sign and amplitude are derived from the same signed latitude
        // later.
        {
            anym::measure::ScopedPhase phase("World generation/sphere climate",
                                             size_t(count));
            parallelRows(0, h, shouldCancel, [&](int z) {
                for (int x = 0; x < w; ++x) {
                    Region& r = world.regions[size_t(z) * w + x];
                    const auto direction =
                        sphere_octahedral::directionFromAtlas(
                            (x + .5) * RegionTiles, (z + .5) * RegionTiles,
                            int(atlas));
                    const double baseHumidity = field.humidity(direction);
                    // Scale maritime influence with atlas size so the same
                    // climate can have a dry interior at every resolution.
                    const int distance =
                        r.land_height_m < SEA_LEVEL_Y
                            ? r.water_distance
                            : lowlandDistance[size_t(z) * w + x];
                    const double maritime =
                        std::exp(-double(distance) / std::max(1.0, w * .035));
                    r.humidity =
                        float(std::lerp(.65 * baseHumidity, 1.0, maritime));
                    r.temperature = float(field.temperatureNorm(direction));
                    r.temperature_c =
                        settings.min_temp_c +
                        (settings.max_temp_c - settings.min_temp_c) *
                            r.temperature;
                    r.biome = biomeFor(r.temperature_c);
                }
            });
        }
    }
    if (shouldCancel()) return {};
    if (progress)
        progress(preview_stage::capture(world, PreviewStageKind::Climate,
                                        progress.maxCellsX,
                                        progress.maxCellsY));

    // 4) Coarse oriented drainage. A priority flood resolves depressions once
    // on the canonical region graph; every edge carries the unwrapped step
    // that produced it, so the flow direction is meaningful across a seam.
    std::vector<int> receiver(size_t(count), -1);
    std::vector<int8_t> receiverStepX(size_t(count), 0);
    std::vector<int8_t> receiverStepZ(size_t(count), 0);
    std::vector<int> mainUpstream(size_t(count), -1);
    std::vector<uint32_t> drainageArea(size_t(count), 1);
    std::vector<int> order;
    order.reserve(size_t(count));
    {
        anym::measure::ScopedPhase phase("World generation/sphere drainage",
                                         size_t(count));
        const float infinity = std::numeric_limits<float>::infinity();
        std::vector<float> spill(size_t(count), infinity);
        std::vector<char> settled(size_t(count), 0);
        using Entry = std::pair<float, int>;
        std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>>
            frontier;
        for (int i = 0; i < count; ++i) {
            if (!ocean[size_t(i)]) continue;
            spill[size_t(i)] = float(world.regions[size_t(i)].land_height_m);
            frontier.emplace(spill[size_t(i)], i);
        }
        if (frontier.empty()) {
            // A world with no sea starts from its lowest region.
            int lowest = 0;
            for (int i = 1; i < count; ++i)
                if (world.regions[size_t(i)].land_height_m <
                    world.regions[size_t(lowest)].land_height_m)
                    lowest = i;
            spill[size_t(lowest)] =
                float(world.regions[size_t(lowest)].land_height_m);
            frontier.emplace(spill[size_t(lowest)], lowest);
        }
        constexpr std::array<std::pair<int, int>, 8> Steps{{{0, -1},
                                                            {1, 0},
                                                            {0, 1},
                                                            {-1, 0},
                                                            {-1, -1},
                                                            {1, -1},
                                                            {1, 1},
                                                            {-1, 1}}};
        while (!frontier.empty() && !shouldCancel()) {
            const auto [level, current] = frontier.top();
            frontier.pop();
            if (settled[size_t(current)]) continue;
            settled[size_t(current)] = 1;
            order.push_back(current);
            const int cx = current % w, cz = current / w;
            for (const auto [dx, dz] : Steps) {
                const int next = neighbor(cx, cz, dx, dz);
                if (settled[size_t(next)]) continue;
                const float nextSpill = std::max(
                    level, float(world.regions[size_t(next)].land_height_m));
                if (nextSpill >= spill[size_t(next)]) continue;
                spill[size_t(next)] = nextSpill;
                receiver[size_t(next)] = current;
                const auto upstream =
                    topology.canonicalRegion(cx + dx, cz + dz);
                const int reverse =
                    upstream.turn == SurfaceTurn::Rotate180 ? 1 : -1;
                receiverStepX[size_t(next)] = int8_t(reverse * dx);
                receiverStepZ[size_t(next)] = int8_t(reverse * dz);
                frontier.emplace(nextSpill, next);
            }
        }
        if (shouldCancel()) return {};
        // Upstream-to-downstream accumulation. `order` is increasing spill, so
        // walking it backwards visits sources before sinks.
        for (auto it = order.rbegin(); it != order.rend(); ++it) {
            const int current = *it;
            const int down = receiver[size_t(current)];
            if (down < 0) continue;
            drainageArea[size_t(down)] += drainageArea[size_t(current)];
            const int upstream = mainUpstream[size_t(down)];
            if (upstream < 0 ||
                drainageArea[size_t(current)] > drainageArea[size_t(upstream)])
                mainUpstream[size_t(down)] = current;
        }
    }
    anym::measure::snapshot("after sphere drainage",
                            world.memoryUsage().total());

    // Set flow directions only on retained reaches. A region that merely
    // drains is not a visible river.
    const uint32_t riverArea = std::max<uint32_t>(2, uint32_t(count) / 1024u);
    for (int i = 0; i < count; ++i) {
        if (receiver[size_t(i)] < 0) continue;
        if (drainageArea[size_t(i)] < riverArea) continue;
        world.regions[size_t(i)].river.flow =
            flowFromStep(receiverStepX[size_t(i)], receiverStepZ[size_t(i)]);
        world.regions[size_t(i)].river.strength =
            float(drainageArea[size_t(i)]);
    }

    // Publish one trunk polyline per sea/lake mouth. Points stay in a signed
    // unwrapped chart anchored at the source, with a per-point image frame.
    {
        anym::measure::ScopedPhase phase("World generation/sphere rivers",
                                         size_t(count));
        for (int mouth = 0; mouth < count; ++mouth) {
            if (receiver[size_t(mouth)] < 0) continue;
            if (!ocean[size_t(receiver[size_t(mouth)])]) continue;
            if (drainageArea[size_t(mouth)] < riverArea) continue;
            std::vector<int> trunk{mouth};
            int current = mouth;
            while (mainUpstream[size_t(current)] >= 0) {
                current = mainUpstream[size_t(current)];
                trunk.push_back(current);
                if (trunk.size() > size_t(count)) break;
            }
            std::reverse(trunk.begin(), trunk.end());
            if (trunk.size() < 2) continue;
            trunk.push_back(receiver[size_t(mouth)]);
            RiverPolyline river;
            double x = trunk.front() % w;
            double z = trunk.front() / w;
            river.path.emplace_back(Vec2{float(x), float(z)},
                                    float(drainageArea[size_t(trunk.front())]));
            river.frames.push_back(0);
            float minX = float(x), minZ = float(z);
            float maxX = minX, maxZ = minZ;
            for (size_t k = 1; k < trunk.size(); ++k) {
                const int previous = trunk[k - 1];
                const auto from =
                    topology.canonicalRegion(int64_t(x), int64_t(z));
                const int sign = from.turn == SurfaceTurn::Rotate180 ? -1 : 1;
                const auto image = topology.stepRegion(
                    from, sign * receiverStepX[size_t(previous)],
                    sign * receiverStepZ[size_t(previous)]);
                x = double(image.unwrappedX);
                z = double(image.unwrappedZ);
                river.frames.push_back(image.turn == SurfaceTurn::Rotate180
                                           ? uint8_t(1)
                                           : uint8_t(0));
                const int flowRegion = k + 1 == trunk.size() ? mouth : trunk[k];
                river.path.emplace_back(
                    Vec2{float(x), float(z)},
                    float(drainageArea[size_t(flowRegion)]));
                minX = std::min(minX, float(x));
                minZ = std::min(minZ, float(z));
                maxX = std::max(maxX, float(x));
                maxZ = std::max(maxZ, float(z));
            }
            river.bounds = {minX, minZ, maxX - minX, maxZ - minZ};
            world.rivers.push_back(std::move(river));
        }
    }

    preview_river_clip::Inputs clips;
    clips.generation = progress.generationId;
    clips.cancel = progress.riverClipCancel;
    if (progress.publishRiverClips && !clips.stopped() && !shouldCancel()) {
        try {
            preview_river_clip::select(
                clips, world, progress.maxCellsX, progress.maxCellsY,
                [&](size_t i) { return bool(ocean[i]); });
        } catch (...) {
            clips.crops.clear();
        }
    }
    if (progress)
        progress(preview_stage::capture(world, PreviewStageKind::Waterways,
                                        progress.maxCellsX,
                                        progress.maxCellsY));

    feature_trace::capture(world, "rivers");
    // 5) Ordinary latitude-driven biomes, features and the sphere Ice Grave
    // polar caps. The Torus band layout is replaced by caps around the atlas
    // centre and four corners; eligibility uses each region's own baseline
    // temperature, and the ordinary biome and features stay untouched.
    {
        anym::measure::ScopedPhase phase("World generation/sphere features",
                                         size_t(count));
        parallelRows(0, h, shouldCancel, [&](int z) {
            for (int x = 0; x < w; ++x) {
                Region& r = world.regions[size_t(z) * w + x];
                const auto direction = sphere_octahedral::directionFromAtlas(
                    (x + .5) * RegionTiles, (z + .5) * RegionTiles, int(atlas));
                const double feature = field.sphereValue(
                    direction, 11.5, uint32_t(settings.feature_seed));
                const bool iceGraveCandidate =
                    ice_grave::candidateSphereRegion(x, z, w) &&
                    ice_grave::eligible(r.temperature_c);
                if (iceGraveCandidate) r.addFeature(FeatureMask::ICE_GRAVE);
                const bool water = ocean[size_t(z) * w + x];
                if (water) {
                    if (r.temperature_c < -5.f)
                        r.addFeature(FeatureMask::SEA_ICE);
                    if (r.temperature_c < -15.f)
                        r.addFeature(FeatureMask::ICE_SHEET);
                    if (r.temperature_c > 20.f)
                        r.addFeature(FeatureMask::CORAL_REEF);
                    r.vegetation = VegetationType::NONE;
                    continue;
                }
                if (r.temperature_c < -5.f && r.humidity < .6f)
                    r.addFeature(FeatureMask::PERMAFROST);
                if (r.land == LandType::PLAINS && r.water_distance == 1 &&
                    r.temperature_c > -5.f)
                    r.addFeature(FeatureMask::BEACH);

                if (iceGraveCandidate || r.water_distance == 0 ||
                    r.temperature_c < -10.f || r.humidity < .2f)
                    r.vegetation = VegetationType::NONE;
                else if (r.humidity < .4f)
                    r.vegetation = VegetationType::GRASS;
                else if (r.humidity < .6f)
                    r.vegetation = VegetationType::SHRUB;
                else if (r.humidity < .8f || r.temperature_c < 20.f)
                    r.vegetation = VegetationType::FOREST;
                else
                    r.vegetation = VegetationType::RAINFOREST;

                if (r.temperature_c >= 18.f && r.humidity < .3f &&
                    (r.land == LandType::PLAINS || r.land == LandType::HILLS) &&
                    feature > .35) {
                    r.addFeature(FeatureMask::DESERT_DUNES);
                    r.vegetation = VegetationType::NONE;
                }
                if (r.vegetation == VegetationType::FOREST) {
                    if (feature > .6f && feature < .7f)
                        r.addFeature(FeatureMask::CLEARING);
                    else if (r.humidity > .7f)
                        r.addFeature(FeatureMask::DENSE_FOREST);
                }
            }
        });
    }
    if (shouldCancel()) return {};

    features::publishExtensions(world, features::Stage::Regional, shouldCancel,
                                ocean);
    feature_trace::capture(world, "climate");
    // 5b) Shared landmark selection. This runs after the baseline biome and
    // river passes and before hydrology, exactly like the Torus feature pass.
    if (world.generatorVersion >= WorldMeta::SphereLandmarksVersion) {
        anym::measure::ScopedPhase phase("World generation/sphere landmarks",
                                         size_t(count));
        generateSphereLandmarks(settings, assets, shouldCancel);
        if (shouldCancel()) return {};
    }
    if (progress)
        progress(preview_stage::capture(world, PreviewStageKind::Biomes,
                                        progress.maxCellsX,
                                        progress.maxCellsY));

    // 6) Deterministic basins, lakes and carved reaches. The oriented coarse
    // paths above are the drainage graph; hydrology refines them into the
    // same width, depth, water-table and lake-footprint model a torus uses.
    // Route geometry stays in a signed unwrapped chart internally and is
    // published as canonical spans, so a reach crossing an octahedral seam
    // appears on both sides of the atlas.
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
        anym::measure::ScopedPhase phase("World generation/sphere hydrology",
                                         size_t(count));
        ANYM_PROFILE_ZONE_NAMED("World generation/SphereHydrology");
        world.hydrology =
            GeneratedHydrology::build(world, shouldCancel, true, true, true,
                                      true, true, true, true, &lakeCoverage);
        if (!world.hydrology || lakeCoverage.size() != world.regions.size() ||
            shouldCancel())
            return {};
    }

    // Cliffs are a roof-only pass over the carved surface, so removing a cell
    // that touches generated water does not require rebuilding hydrology.
    feature_trace::capture(world, "hydrology", lakeCoverage);
    removeWetSphereCliffs(world, lakeCoverage, shouldCancel);
    feature_trace::capture(world, "wet_veto", lakeCoverage);
    if (shouldCancel()) return {};

    // 7) Apply the same standing-water and lowland labels as Torus.
    landforms::relabelDeltas(world);
    feature_trace::capture(world, "deltas", lakeCoverage);
    classifyStandingWater(lakeCoverage, shouldCancel);
    feature_trace::capture(world, "standing_water", lakeCoverage);
    if (shouldCancel()) return {};

    if (progress)
        progress(preview_stage::capture(world, PreviewStageKind::Final,
                                        progress.maxCellsX,
                                        progress.maxCellsY));
    anym::measure::count("generation regions", world.regions.size());
    anym::measure::snapshot("sphere generation complete",
                            world.memoryUsage().total());
    return std::move(world);
}

void WorldGenerator::generateSphereLandmarks(
    const WorldGenSettings& settings, IAssets* assets,
    const std::function<bool()>& shouldCancel) {
    World& world = tempWorld;
    const int w = world.width, h = world.height;
    if (w <= 0 || h <= 0) return;
    if (world.generatorVersion < WorldMeta::SphereLandmarksVersion) return;

    const uint32_t seed = uint32_t(world.genSettings.feature_seed);

    // Clustered dry provinces run before the broad relief families, matching
    // the Torus feature order. A canonical clipped cell owns one cluster; the
    // same cell is recovered from either atlas image of a seam-crossing
    // province. A salt pan is selected first and a badlands province second,
    // exactly like the Torus pass.
    selectSphereClusterFamily(world, landforms::ClusterFamily::SaltFlats,
                              shouldCancel);
    if (shouldCancel()) return;
    feature_trace::capture(world, "salt");
    selectSphereClusterFamily(world, landforms::ClusterFamily::Badlands,
                              shouldCancel);
    if (shouldCancel()) return;

    feature_trace::capture(world, "badlands");
    // Broad relief sites span a full 3x3 region square. The shared selector
    // reads only the region's own rolls and the seam-safe river square, so a
    // worker never depends on another row's feature writes. A clustered dry
    // province owns its square and suppresses a competing bench or bowl.
    parallelRows(0, h, shouldCancel, [&](int z) {
        for (int x = 0; x < w; ++x) {
            Region& region = world.regions[size_t(z) * size_t(w) + size_t(x)];
            if (region.hasFeature(FeatureMask::BADLANDS |
                                  FeatureMask::SALT_FLATS))
                continue;
            const auto site = landforms::reliefSiteAt(world, x, z);
            if (!site.candidate) continue;
            if (landforms::reliefOverlapsSelected(world, x, z, site.footprint,
                                                  false))
                continue;
            region.addFeature(site.kind == landforms::LandmarkKind::Crater
                                  ? FeatureMask::CRATER
                                  : FeatureMask::PLATEAU);
        }
    });
    if (shouldCancel()) return;

    feature_trace::capture(world, "relief");
    // Volcanoes are selected after the broad relief families, matching the
    // Torus feature order. The roll and size are stable hashes of the
    // canonical region, so a province footprint that crosses an atlas seam
    // resolves to one owner key on both sides.
    parallelRows(0, h, shouldCancel, [&](int z) {
        for (int x = 0; x < w; ++x) {
            Region& region = world.regions[size_t(z) * size_t(w) + size_t(x)];
            if (!landforms::siteEligible(region) ||
                region.hasFeature(FeatureMask::CRATER | FeatureMask::PLATEAU))
                continue;
            if (!landforms::volcanoSiteSelected(x, z, seed)) continue;
            region.addFeature(FeatureMask::VOLCANO);
        }
    });
    if (shouldCancel()) return;

    feature_trace::capture(world, "volcanoes");
    selectSphereWetlands(settings, assets, shouldCancel);
    feature_trace::capture(world, "wetlands");
    if (shouldCancel()) return;

    // A small atlas can miss every rare crater roll. The shared fallback
    // scans canonical region IDs and evaluates each candidate through the
    // seam-aware river and overlap helpers, so the chosen site is the same
    // physical crater a Torus with the same rolls would take.
    landforms::selectMissingCrater(world, shouldCancel);
    feature_trace::capture(world, "fallback");
    if (shouldCancel()) return;
    landforms::excludeVolcanoesOnRelief(world);
    feature_trace::capture(world, "volcano_veto");

    // Bounded ravine lines run after every other surface family except cliffs,
    // exactly as on a Torus. Canonical six-region cells are clipped at the
    // atlas edge and every member stores one selector; a strip near a seam is
    // sampled through its signed image by the terrain field.
    landforms::selectRavines(world, shouldCancel);
    feature_trace::capture(world, "ravines");
    if (shouldCancel()) return;

    // One cliff landmark per canonical 3x3-region cell, after every other
    // surface family exactly like the Torus feature pass. The canonical cell
    // containing a region is the owner; the final partial cell is clipped, so
    // the union still covers each region once. A ridge in a clipped edge cell
    // may reach an atlas seam, where the sampler reconstructs its rotated
    // signed image from the same canonical owner.
    for (int cz = 0; cz < h; cz += TerrainTuning::CliffCellRegions)
        for (int cx = 0; cx < w; cx += TerrainTuning::CliffCellRegions) {
            const auto cell = landforms::cliffCellAt(cx, cz, w, h);
            if (!cell.valid()) continue;
            const Region& center =
                world.regions[size_t(cell.centerZ) * size_t(w) +
                              size_t(cell.centerX)];
            if (center.land == LandType::DEEP_WATER ||
                center.land == LandType::WATER ||
                center.land == LandType::SHORE ||
                center.river.flow != RiverFlowDirection::NO ||
                center.hasFeature(FeatureMask::SWAMP) ||
                center.hasFeature(FeatureMask::MARSH) ||
                center.hasFeature(FeatureMask::OASIS) ||
                center.hasFeature(FeatureMask::LAKE) ||
                center.hasFeature(FeatureMask::DELTA))
                continue;
            bool blocked = false;
            for (int z = cell.startZ; z < cell.endZ && !blocked; ++z)
                for (int x = cell.startX; x < cell.endX && !blocked; ++x) {
                    const Region& member =
                        world.regions[size_t(z) * size_t(w) + size_t(x)];
                    blocked = member.land == LandType::DEEP_WATER ||
                              member.land == LandType::WATER ||
                              member.land == LandType::SHORE ||
                              member.land_height_m < SEA_LEVEL_Y ||
                              member.river.flow != RiverFlowDirection::NO ||
                              member.hasFeature(
                                  FeatureMask::SWAMP | FeatureMask::MARSH |
                                  FeatureMask::OASIS | FeatureMask::LAKE |
                                  FeatureMask::DELTA) ||
                              member.hasFeature(FeatureMask::BADLANDS) ||
                              member.hasFeature(FeatureMask::SALT_FLATS) ||
                              member.hasFeature(FeatureMask::PLATEAU) ||
                              member.hasFeature(FeatureMask::CRATER) ||
                              member.hasFeature(FeatureMask::VOLCANO) ||
                              member.hasFeature(FeatureMask::RAVINE) ||
                              member.hasFeature(FeatureMask::ICE_SHEET) ||
                              member.hasFeature(FeatureMask::GLACIER);
                }
            if (blocked) continue;
            if (!landforms::cliffSiteSelected(cell.startX, cell.startZ, seed))
                continue;
            world
                .regions[size_t(cell.centerZ) * size_t(w) +
                         size_t(cell.centerX)]
                .addFeature(FeatureMask::CLIFF);
        }

    feature_trace::capture(world, "cliffs");
    landforms::selectGlaciers(world, shouldCancel);
    feature_trace::capture(world, "glaciers");
    if (shouldCancel()) return;

    // One shared flat datum per salt province, from the lowest base ground in
    // the cell. The level is persisted on every member and also lowers fully
    // internal region heights, so hydrology and distant LOD replay the same
    // pan without re-sampling the reference region.
    resolveSphereSaltPanLevels(world, shouldCancel);
    feature_trace::capture(world, "salt_heights");
}
