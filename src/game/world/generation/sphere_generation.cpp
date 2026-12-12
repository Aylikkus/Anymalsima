#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <functional>
#include <limits>
#include <queue>
#include <vector>

#include "core/measurement.hpp"
#include "core/profiling.hpp"
#include "world/generation/height_profile.hpp"
#include "world/generation/landforms.hpp"
#include "world/generation/world_generator.hpp"
#include "world/hydrology/generated_hydrology.hpp"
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

bool isMarine(const Region& region) {
    return region.land_height_m < SEA_LEVEL_Y &&
           (region.land == LandType::DEEP_WATER ||
            region.land == LandType::WATER || region.land == LandType::SHORE);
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
                r.water_distance = r.land_height_m < SEA_LEVEL_Y ? 0 : INT_MAX;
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

    // 2) Distance to water over the joint-parity region graph. This is the
    // global BFS that must not clamp at an atlas edge or wrap X and Z
    // independently.
    {
        anym::measure::ScopedPhase phase("World generation/sphere water BFS",
                                         size_t(count));
        std::queue<int> queue;
        for (int i = 0; i < count; ++i)
            if (world.regions[size_t(i)].water_distance == 0) queue.push(i);
        constexpr std::array<std::pair<int, int>, 4> Steps{
            {{1, 0}, {-1, 0}, {0, 1}, {0, -1}}};
        while (!queue.empty() && !shouldCancel()) {
            const int current = queue.front();
            queue.pop();
            const int cx = current % w, cz = current / w;
            const int distance = world.regions[size_t(current)].water_distance;
            for (const auto [dx, dz] : Steps) {
                const int next = neighbor(cx, cz, dx, dz);
                auto& region = world.regions[size_t(next)];
                if (region.water_distance > distance + 1) {
                    region.water_distance = distance + 1;
                    queue.push(next);
                }
            }
        }
    }
    if (shouldCancel()) return {};

    // 3) Climate. Latitude is the sphere direction's Y, not the atlas row,
    // so both poles are cold all the way around the atlas boundary. Seasonal
    // sign and amplitude are derived from the same signed latitude later.
    {
        anym::measure::ScopedPhase phase("World generation/sphere climate",
                                         size_t(count));
        parallelRows(0, h, shouldCancel, [&](int z) {
            for (int x = 0; x < w; ++x) {
                Region& r = world.regions[size_t(z) * w + x];
                const auto direction = sphere_octahedral::directionFromAtlas(
                    (x + .5) * RegionTiles, (z + .5) * RegionTiles, int(atlas));
                const double baseHumidity = field.humidity(direction);
                const double water =
                    r.water_distance == 0
                        ? 1.0
                        : std::exp(-double(r.water_distance) / 48.0);
                r.humidity = float(
                    std::clamp(baseHumidity * .55 + water * .55, 0.0, 1.0));
                r.temperature = float(field.temperatureNorm(direction));
                r.temperature_c =
                    settings.min_temp_c +
                    (settings.max_temp_c - settings.min_temp_c) * r.temperature;
                r.biome = biomeFor(r.temperature_c);
            }
        });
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
            if (!isMarine(world.regions[size_t(i)])) continue;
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
                receiverStepX[size_t(next)] = dx;
                receiverStepZ[size_t(next)] = dz;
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
            if (!isMarine(world.regions[size_t(receiver[size_t(mouth)])]))
                continue;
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
                const int next = trunk[k];
                const int dx = int(WorldWrap::delta(next % w, previous % w, w));
                const int dz = int(WorldWrap::delta(next / w, previous / w, h));
                x += dx;
                z += dz;
                const RegionImage image = topology.canonicalRegion(
                    int64_t(std::llround(x)), int64_t(std::llround(z)));
                river.frames.push_back(image.turn == SurfaceTurn::Rotate180
                                           ? uint8_t(1)
                                           : uint8_t(0));
                river.path.emplace_back(Vec2{float(x), float(z)},
                                        float(drainageArea[size_t(next)]));
                minX = std::min(minX, float(x));
                minZ = std::min(minZ, float(z));
                maxX = std::max(maxX, float(x));
                maxZ = std::max(maxZ, float(z));
            }
            river.bounds = {minX, minZ, maxX - minX, maxZ - minZ};
            world.rivers.push_back(std::move(river));
        }
    }

    // 5) Ordinary latitude-driven biomes and features. There is deliberately
    // no Torus Ice Grave band and no atlas-row polar feature; both poles use
    // the same cold climate, sea ice, snow and buildable terrain.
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
                const bool water = isMarine(r);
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
                if (r.temperature_c < -5.f &&
                    (r.land == LandType::MOUNTAINS || r.land == LandType::PEAK))
                    r.addFeature(FeatureMask::GLACIER);
                if (r.land == LandType::PLAINS && r.water_distance == 1 &&
                    r.temperature_c > -5.f)
                    r.addFeature(FeatureMask::BEACH);

                if (r.water_distance == 0 || r.temperature_c < -10.f ||
                    r.humidity < .2f)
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

    // 5b) Shared landmark selection. This runs after the baseline biome and
    // river passes and before hydrology, exactly like the Torus feature pass.
    // Broad relief and volcano families are enabled; other families keep their
    // Torus-only gates until their terrain and hydrology paths land together.
    if (world.generatorVersion >= WorldMeta::SphereLandmarksVersion) {
        anym::measure::ScopedPhase phase("World generation/sphere landmarks",
                                         size_t(count));
        generateSphereLandmarks(settings, assets, shouldCancel);
        if (shouldCancel()) return {};
    }

    // 6) Deterministic basins, lakes and carved reaches. The oriented coarse
    // paths above are the drainage graph; hydrology refines them into the
    // same width, depth, water-table and lake-footprint model a torus uses.
    // Route geometry stays in a signed unwrapped chart internally and is
    // published as canonical spans, so a reach crossing an octahedral seam
    // appears on both sides of the atlas.
    if (progress)
        progress(preview_stage::milestone(PreviewStageKind::Hydrology));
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

    // 7) Publish the majority water classification the map preview and
    // regional labels read. Sea already covers whole marine regions; a lake
    // changes the label only once it covers a meaningful part of one.
    world.previewWater.assign(size_t(count), 0);
    {
        constexpr uint32_t RegionArea =
            WorldWrap::RegionSize * WorldWrap::RegionSize;
        parallelRows(0, h, shouldCancel, [&](int z) {
            for (int x = 0; x < w; ++x) {
                const size_t i = size_t(z) * size_t(w) + size_t(x);
                Region& region = world.regions[i];
                const bool sea = region.land_height_m < SEA_LEVEL_Y;
                if (!sea && lakeCoverage[i] >= RegionArea / 8) {
                    region.addFeature(FeatureMask::LAKE);
                    if (region.hasFeature(FeatureMask::DESERT_DUNES))
                        region.addFeature(FeatureMask::OASIS);
                }
                world.previewWater[i] =
                    sea || lakeCoverage[i] >= RegionArea / 2;
            }
        });
    }
    if (shouldCancel()) return {};

    if (progress)
        progress(preview_stage::capture(world, PreviewStageKind::Waterways,
                                        progress.maxCellsX,
                                        progress.maxCellsY));
    if (progress)
        progress(preview_stage::capture(world, PreviewStageKind::Biomes,
                                        progress.maxCellsX,
                                        progress.maxCellsY));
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
    (void)settings;
    (void)assets;
    World& world = tempWorld;
    const int w = world.width, h = world.height;
    if (w <= 0 || h <= 0) return;
    if (world.generatorVersion < WorldMeta::SphereLandmarksVersion) return;

    const uint32_t seed = uint32_t(world.genSettings.feature_seed);

    // Broad relief sites span a full 3x3 region square. The shared selector
    // reads only the region's own rolls and the seam-safe river square, so a
    // worker never depends on another row's feature writes.
    parallelRows(0, h, shouldCancel, [&](int z) {
        for (int x = 0; x < w; ++x) {
            Region& region = world.regions[size_t(z) * size_t(w) + size_t(x)];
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

    // Volcanoes are selected after the broad relief families, matching the
    // Torus feature order. The roll and size are stable hashes of the
    // canonical region, so a province footprint that crosses an atlas seam
    // resolves to one owner key on both sides.
    parallelRows(0, h, shouldCancel, [&](int z) {
        for (int x = 0; x < w; ++x) {
            Region& region = world.regions[size_t(z) * size_t(w) + size_t(x)];
            if (!landforms::siteEligible(region)) continue;
            if (!landforms::volcanoSiteSelected(x, z, seed)) continue;
            region.addFeature(FeatureMask::VOLCANO);
        }
    });
    if (shouldCancel()) return;

    // A volcano owns its summit and rim: no competing crater, basin, dune or
    // bench cut may reshape the vent block. Keep the same conflict mask as the
    // Torus feature pass.
    for (auto& region : world.regions) {
        if (!region.hasFeature(FeatureMask::VOLCANO)) continue;
        region.removeFeature(FeatureMask::CRATER | FeatureMask::DESERT_DUNES |
                             FeatureMask::SALT_FLATS | FeatureMask::BADLANDS |
                             FeatureMask::PLATEAU | FeatureMask::RAVINE |
                             FeatureMask::CLIFF);
    }

    // A small atlas can miss every rare crater roll. The shared fallback
    // scans canonical region IDs and evaluates each candidate through the
    // seam-aware river and overlap helpers, so the chosen site is the same
    // physical crater a Torus with the same rolls would take.
    landforms::selectMissingCrater(world, shouldCancel);
}
