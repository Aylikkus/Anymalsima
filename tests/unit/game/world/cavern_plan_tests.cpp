#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include "generation/perlin_noise.hpp"
#include "test.hpp"
#include "world/generation/caves/cave_plan.hpp"
#include "world/generation/height_profile.hpp"
#include "world/generation/region.hpp"
#include "world/topology/surface_topology.hpp"
#include "world/world.hpp"

namespace {

World macroWorld(uint64_t seed, int regions, bool sphere) {
    World world{};
    auto settings = WorldGenSettings::fromSeed(seed);
    settings.width = regions;
    settings.height = regions;
    if (sphere) settings.setShape(WorldShape::SphereOctahedral);
    world.width = regions;
    world.height = regions;
    world.genSettings = settings;
    if (sphere) world.setShape(WorldShape::SphereOctahedral);
    world.generatorVersion = 95;
    world.regions.resize(size_t(regions) * size_t(regions));
    PerlinNoise noise(settings.height_seed);
    for (int z = 0; z < regions; ++z)
        for (int x = 0; x < regions; ++x) {
            auto& r = world.regions[size_t(z) * regions + x];
            r = {};
            r.coord = {unsigned(x), unsigned(z)};
            float h = noise.getHeight(x, z, regions, regions);
            h = h < .5f ? h / .5f * .495f : .505f + (h - .5f) / .5f * .495f;
            r.height = h;
            r.land = elevationLandType(h);
            r.land_height_m = HeightProfile::heightToY(h);
            r.land_height_sea_m = r.land_height_m - SEA_LEVEL_Y;
        }
    return world;
}

caves::CaveTerrain flatTerrain(int surfaceY = 420) {
    return [surfaceY](int64_t, int64_t) {
        caves::CaveColumn column;
        column.surfaceY = surfaceY;
        column.waterTopY = -1;
        column.hillside = true;
        return column;
    };
}

SurfaceTopology testTopology(bool sphere, int regions = 16) {
    if (sphere)
        return SurfaceTopology::forSphere(regions * WorldWrap::RegionSize);
    return SurfaceTopology::fromWorld(WorldShape::Torus, 0, regions, regions,
                                      95);
}

caves::CavePlanner flatPlanner(bool sphere, uint64_t seed = 4242,
                               int regions = 16, int surfaceY = 420) {
    return caves::CavePlanner(testTopology(sphere, regions), regions, regions,
                              seed, flatTerrain(surfaceY));
}

int nodeRegionX(const caves::CaveNode& node) {
    return int((node.id >> 36) & 0xffff);
}
int nodeRegionZ(const caves::CaveNode& node) {
    return int((node.id >> 20) & 0xffff);
}

bool sameNode(const caves::CaveNode& a, const caves::CaveNode& b) {
    return a.id == b.id && a.kind == b.kind && a.regionX == b.regionX &&
           a.regionZ == b.regionZ && a.x == b.x && a.z == b.z &&
           a.centerY == b.centerY && a.minY == b.minY && a.maxY == b.maxY &&
           a.surfaceY == b.surfaceY && a.radius == b.radius &&
           a.verticalRadius == b.verticalRadius && a.seed == b.seed;
}

bool sameConnection(const caves::CaveConnection& a,
                    const caves::CaveConnection& b) {
    return a.id == b.id && a.fromId == b.fromId && a.toId == b.toId &&
           a.ownerRegionX == b.ownerRegionX &&
           a.ownerRegionZ == b.ownerRegionZ && a.fromX == b.fromX &&
           a.fromZ == b.fromZ && a.toX == b.toX && a.toZ == b.toZ &&
           a.fromY == b.fromY && a.toY == b.toY && a.minY == b.minY &&
           a.maxY == b.maxY && a.radius == b.radius && a.length == b.length &&
           a.dirX == b.dirX && a.dirZ == b.dirZ && a.seed == b.seed;
}

bool samePlan(const caves::CaveChunkPlan& a, const caves::CaveChunkPlan& b) {
    if (a.minY != b.minY || a.maxY != b.maxY ||
        a.nodes.size() != b.nodes.size() ||
        a.connections.size() != b.connections.size())
        return false;
    for (size_t i = 0; i < a.nodes.size(); ++i)
        if (!sameNode(a.nodes[i], b.nodes[i])) return false;
    for (size_t i = 0; i < a.connections.size(); ++i)
        if (!sameConnection(a.connections[i], b.connections[i])) return false;
    return true;
}

bool benchClose(double a, double b, double tolerance) {
    return std::abs(a - b) <= tolerance;
}

}  // namespace

TEST(cavern_plan_density_field_and_seed_stream) {
    const caves::Seeds seeds = caves::seedsFor(12345);
    EQUAL(seeds.density, caves::streamSeed(12345, caves::SeedStream::Density),
          "density stream seed");
    EQUAL(seeds.layout, caves::streamSeed(12345, caves::SeedStream::Layout),
          "layout stream seed");
    EQUAL(seeds.entrance, caves::streamSeed(12345, caves::SeedStream::Entrance),
          "entrance stream seed");
    EQUAL(seeds.connection,
          caves::streamSeed(12345, caves::SeedStream::Connection),
          "connection stream seed");
    CHECK(seeds.density != seeds.layout && seeds.density != seeds.entrance &&
          seeds.density != seeds.connection && seeds.layout != seeds.entrance &&
          seeds.layout != seeds.connection &&
          seeds.entrance != seeds.connection);
    CHECK(caves::seedsFor(12346).density != seeds.density);

    const SurfaceTopology torus = testTopology(false, 8);
    caves::CaveDensityField torusField(torus, 12345);
    const int periodX = torus.tilesX();
    const int periodZ = torus.tilesZ();
    for (int i = 0; i < 64; ++i) {
        const double x = 13.25 + i * 17.5;
        const double z = 9.75 + i * 13.25;
        const double value = torusField.at(x, z);
        CHECK(value >= 0 && value <= 1);
        CHECK(benchClose(value, torusField.at(x + periodX, z), 1e-12));
        CHECK(benchClose(value, torusField.at(x, z + periodZ), 1e-12));
        CHECK(benchClose(torusField.at(-0.001, z), torusField.at(0.001, z),
                         0.02));
    }
    CHECK(torusField.threshold() > 0 && torusField.threshold() < 1);
    CHECK(!benchClose(torusField.at(123.5, 77.25),
                      caves::CaveDensityField(torus, 12346).at(123.5, 77.25),
                      1e-12));

    const SurfaceTopology sphere = testTopology(true, 8);
    caves::CaveDensityField sphereField(sphere, 12345);
    for (int i = 0; i < 64; ++i) {
        const double z = 11.5 + i * 15.25;
        const double x = 7.5 + i * 13.75;
        const double value = sphereField.at(x, z);
        CHECK(value >= 0 && value <= 1);
        // The sphere field is continuous across the signed outer edges.
        CHECK(benchClose(sphereField.at(-0.001, z), sphereField.at(0.001, z),
                         0.02));
        CHECK(benchClose(sphereField.at(x, -0.001), sphereField.at(x, 0.001),
                         0.02));
        CHECK(benchClose(value, sphereField.at(x, z), 0.0));
    }
}

TEST(cavern_region_candidates_depth_ranges_and_ids) {
    for (bool sphere : {false, true}) {
        auto planner = flatPlanner(sphere, 4242, 24, 420);
        std::set<uint64_t> ids;
        int kinds[3] = {0, 0, 0};
        bool emptyRegion = false;
        bool multiKindRegion = false;
        const auto reference = planner.regionPlan(0, 0);
        for (int z = 0; z < 24; ++z) {
            for (int x = 0; x < 24; ++x) {
                const caves::CaveRegionPlan plan = planner.regionPlan(x, z);
                CHECK(plan.nodes.size() <=
                      size_t(caves::tuning::ChamberSlots +
                             caves::tuning::JunctionSlots + 1));
                if (plan.nodes.empty()) emptyRegion = true;
                bool kindSeen[3] = {false, false, false};
                for (const auto& node : plan.nodes) {
                    CHECK(ids.insert(node.id).second);
                    CHECK(node.regionX == x && node.regionZ == z);
                    CHECK(node.minY >= caves::MinCarveY);
                    CHECK(node.minY <= node.centerY);
                    CHECK(node.centerY <= node.maxY);
                    CHECK(node.radius > 0);
                    CHECK(node.x >= x * WorldWrap::RegionSize &&
                          node.x <= (x + 1) * WorldWrap::RegionSize);
                    CHECK(node.z >= z * WorldWrap::RegionSize &&
                          node.z <= (z + 1) * WorldWrap::RegionSize);
                    if (node.kind == caves::CaveNodeKind::Entrance) {
                        EQUAL(node.surfaceY, 420, "entrance surface");
                        EQUAL(node.maxY, 420, "entrance mouth bound");
                        CHECK(node.minY < node.surfaceY);
                    } else {
                        CHECK(node.maxY <= 420 - caves::RoofKeep);
                    }
                    CHECK(node.radius <= caves::tuning::ChamberRadiusMax ||
                          node.kind != caves::CaveNodeKind::Chamber);
                    ++kinds[int(node.kind)];
                    kindSeen[int(node.kind)] = true;
                }
                multiKindRegion |=
                    int(kindSeen[0]) + int(kindSeen[1]) + int(kindSeen[2]) >= 2;
            }
        }
        CHECK(emptyRegion);
        CHECK(!ids.empty());
        CHECK(kinds[0] > 0 && kinds[1] > 0 && kinds[2] > 0);
        CHECK(multiKindRegion);
        CHECK(caves::CaveNodeKind::Chamber != caves::CaveNodeKind::Junction);
        CHECK(planner.regionPlan(0, 0).nodes.size() == reference.nodes.size());
        for (size_t i = 0; i < reference.nodes.size(); ++i)
            CHECK(sameNode(reference.nodes[i],
                           planner.regionPlan(0, 0).nodes[i]));
        CHECK(planner.regionPlan(-1, 0).empty());
        CHECK(planner.regionPlan(24, 0).empty());
        CHECK(planner.regionPlan(0, 24).empty());
    }
}

TEST(cavern_connections_have_one_owner_across_seams) {
    for (bool sphere : {false, true}) {
        auto planner = flatPlanner(sphere, 777, 20, 460);
        std::map<uint64_t, std::pair<int, int>> ownerOf;
        bool seamEdge = false;
        int connectionCount = 0;
        for (int z = 0; z < 20; ++z) {
            for (int x = 0; x < 20; ++x) {
                for (const auto& connection :
                     planner.connectionsOwnedBy(x, z)) {
                    ++connectionCount;
                    EQUAL(connection.ownerRegionX, x, "owner region x");
                    EQUAL(connection.ownerRegionZ, z, "owner region z");
                    const auto fromKey =
                        std::pair<int, int>((connection.fromId >> 36) & 0xffff,
                                            (connection.fromId >> 20) & 0xffff);
                    const auto toKey =
                        std::pair<int, int>((connection.toId >> 36) & 0xffff,
                                            (connection.toId >> 20) & 0xffff);
                    CHECK(fromKey == std::make_pair(x, z));
                    CHECK(fromKey < toKey);
                    CHECK(ownerOf
                              .emplace(connection.id, std::pair<int, int>(x, z))
                              .second);
                    CHECK(connection.minY >= caves::MinCarveY);
                    CHECK(connection.minY <= connection.maxY);
                    CHECK(connection.radius > 0);
                    CHECK(connection.length > 0);
                    CHECK(connection.length <=
                          caves::tuning::MaxLinkDistance + 1e-9);
                    if (connection.length > 0) {
                        CHECK(benchClose(
                            std::hypot(connection.dirX, connection.dirZ), 1.0,
                            1e-9));
                    }
                    const PointImage image =
                        planner.topology().nearestPointImage(
                            connection.toX, connection.toZ, connection.fromX,
                            connection.fromZ);
                    const double dx = image.x - connection.fromX;
                    const double dz = image.z - connection.fromZ;
                    const double horizontal = std::hypot(dx, dz);
                    CHECK(horizontal > 0);
                    CHECK(benchClose(connection.dirX, dx / horizontal, 1e-9));
                    CHECK(benchClose(connection.dirZ, dz / horizontal, 1e-9));
                    const double raw =
                        std::hypot(connection.toX - connection.fromX,
                                   connection.toZ - connection.fromZ);
                    if (raw > connection.length + 1.0) seamEdge = true;
                }
            }
        }
        CHECK(connectionCount > 0);
        CHECK(seamEdge);
        CHECK(ownerOf.size() == size_t(connectionCount));

        // A chunk in an empty region still receives nearby owner connections.
        bool emptyRegionQueryFound = false;
        for (int z = 0; z < 20 && !emptyRegionQueryFound; ++z) {
            for (int x = 0; x < 20 && !emptyRegionQueryFound; ++x) {
                if (!planner.regionPlan(x, z).empty()) continue;
                for (int dz = 0; dz < 8 && !emptyRegionQueryFound; ++dz) {
                    for (int dx = 0; dx < 8 && !emptyRegionQueryFound; ++dx) {
                        const auto plan =
                            planner.queryChunk(x * 8 + dx, z * 8 + dz);
                        if (plan.nodes.empty() && !plan.connections.empty())
                            emptyRegionQueryFound = true;
                    }
                }
            }
        }
        if (sphere) {
            CHECK(emptyRegionQueryFound);
        } else {
            CHECK(emptyRegionQueryFound);
        }
    }
}

TEST(cavern_chunk_query_skips_slabs_and_is_worker_independent) {
    auto planner = flatPlanner(false, 909, 12, 500);
    int64_t sampleX = -1, sampleZ = -1;
    caves::CaveChunkPlan full;
    for (int cz = 0; cz < 12 * 8 && full.empty(); ++cz) {
        for (int cx = 0; cx < 12 * 8 && full.empty(); ++cx) {
            const auto plan = planner.queryChunk(cx, cz);
            if (!plan.empty()) {
                full = plan;
                sampleX = cx;
                sampleZ = cz;
            }
        }
    }
    CHECK(!full.empty());
    CHECK(full.minY <= full.maxY);
    CHECK(full.minY >= caves::MinCarveY);
    CHECK(full.maxY < WORLD_HEIGHT_Y);
    CHECK(full.overlapsSlab(full.minY, full.maxY));
    CHECK(full.overlapsSlab(full.minY, full.minY));
    CHECK(full.overlapsSlab(full.maxY, full.maxY));
    if (full.minY > caves::MinCarveY)
        CHECK(!full.overlapsSlab(0, full.minY - 1));
    if (full.maxY + 1 < WORLD_HEIGHT_Y)
        CHECK(!full.overlapsSlab(full.maxY + 1, WORLD_HEIGHT_Y - 1));
    const auto above =
        planner.queryChunk(sampleX, sampleZ, full.maxY + 1, WORLD_HEIGHT_Y - 1);
    CHECK(above.empty());
    const auto below =
        planner.queryChunk(sampleX, sampleZ, 0, caves::MinCarveY - 1);
    CHECK(below.empty());
    const auto fullAgain = planner.queryChunk(
        sampleX, sampleZ, caves::MinCarveY, WORLD_HEIGHT_Y - 1);
    CHECK(samePlan(full, fullAgain));
    const auto slabMatches = [&](int y0, int y1) {
        const auto slab = planner.queryChunk(sampleX, sampleZ, y0, y1);
        size_t nodes = 0, connections = 0;
        for (const auto& node : full.nodes)
            if (node.maxY >= y0 && node.minY <= y1) ++nodes;
        for (const auto& connection : full.connections)
            if (connection.maxY >= y0 && connection.minY <= y1) ++connections;
        if (slab.nodes.size() != nodes ||
            slab.connections.size() != connections)
            return false;
        if (slab.empty()) return true;
        for (const auto& node : slab.nodes)
            if (node.maxY < y0 || node.minY > y1) return false;
        for (const auto& connection : slab.connections)
            if (connection.maxY < y0 || connection.minY > y1) return false;
        return true;
    };
    CHECK(slabMatches(caves::MinCarveY, full.minY));
    CHECK(slabMatches(full.minY, full.maxY));
    CHECK(slabMatches(full.maxY, full.maxY));
    CHECK(slabMatches(caves::MinCarveY, caves::MinCarveY + 40));
    CHECK(slabMatches(full.maxY - 40, full.maxY));
    CHECK(slabMatches(full.maxY + 1, WORLD_HEIGHT_Y - 1));

    struct Query {
        int64_t x = 0;
        int64_t z = 0;
    };
    std::vector<Query> queries;
    for (int z = 0; z < 12 * 8; z += 3)
        for (int x = 0; x < 12 * 8; x += 3) queries.push_back({x, z});
    std::vector<caves::CaveChunkPlan> reference(queries.size());
    for (size_t i = 0; i < queries.size(); ++i)
        reference[i] = planner.queryChunk(queries[i].x, queries[i].z);

    // Reverse order on one thread.
    std::vector<caves::CaveChunkPlan> reversed(queries.size());
    for (size_t i = queries.size(); i-- > 0;)
        reversed[i] = planner.queryChunk(queries[i].x, queries[i].z);
    for (size_t i = 0; i < queries.size(); ++i)
        CHECK(samePlan(reference[i], reversed[i]));

    // Different worker counts over the same queries.
    for (int workers : {1, 2, 4, 8}) {
        std::vector<caves::CaveChunkPlan> parallel(queries.size());
        std::vector<std::thread> threads;
        const int total = int(queries.size());
        for (int worker = 0; worker < workers; ++worker) {
            const int begin = total * worker / workers;
            const int end = total * (worker + 1) / workers;
            threads.emplace_back([&, begin, end, worker] {
                if (worker % 2 == 0) {
                    for (int i = begin; i < end; ++i)
                        parallel[i] =
                            planner.queryChunk(queries[i].x, queries[i].z);
                } else {
                    for (int i = end; i-- > begin;)
                        parallel[i] =
                            planner.queryChunk(queries[i].x, queries[i].z);
                }
            });
        }
        for (auto& thread : threads) thread.join();
        for (size_t i = 0; i < queries.size(); ++i)
            CHECK(samePlan(reference[i], parallel[i]));
    }

    // Region plans and owned connections are also independent of call order.
    caves::CavePlanner fresh = flatPlanner(false, 909, 12, 500);
    std::vector<caves::CaveRegionPlan> forwardPlans(144);
    std::vector<caves::CaveRegionPlan> reversePlans(144);
    std::vector<std::vector<caves::CaveConnection>> forwardConnections(144);
    std::vector<std::vector<caves::CaveConnection>> reverseConnections(144);
    for (int z = 0; z < 12; ++z)
        for (int x = 0; x < 12; ++x) {
            const size_t index = size_t(z * 12 + x);
            forwardPlans[index] = planner.regionPlan(x, z);
            forwardConnections[index] = planner.connectionsOwnedBy(x, z);
        }
    for (int z = 11; z >= 0; --z)
        for (int x = 11; x >= 0; --x) {
            const size_t index = size_t(z * 12 + x);
            reversePlans[index] = fresh.regionPlan(x, z);
            reverseConnections[index] = fresh.connectionsOwnedBy(x, z);
        }
    for (size_t i = 0; i < forwardPlans.size(); ++i) {
        EQUAL(forwardPlans[i].nodes.size(), reversePlans[i].nodes.size(),
              "region node count");
        for (size_t j = 0; j < forwardPlans[i].nodes.size(); ++j)
            CHECK(sameNode(forwardPlans[i].nodes[j], reversePlans[i].nodes[j]));
        EQUAL(forwardConnections[i].size(), reverseConnections[i].size(),
              "region connection count");
        for (size_t j = 0; j < forwardConnections[i].size(); ++j)
            CHECK(sameConnection(forwardConnections[i][j],
                                 reverseConnections[i][j]));
    }
}

TEST(cavern_fixed_seed_statistics_and_examples) {
    struct Stats {
        int landRegions = 0;
        int caveRegions = 0;
        int entrances = 0;
        int minY = std::numeric_limits<int>::max();
        int maxY = std::numeric_limits<int>::min();
        std::vector<int> depths;
        int clusterX = -1, clusterZ = -1, clusterSize = 0;
        int emptyX = -1, emptyZ = -1;
        int mixedKindRegions = 0;
    };
    for (bool sphere : {false, true}) {
        for (uint64_t seed : {42ull, 20261212ull}) {
            auto world = macroWorld(seed, 96, sphere);
            auto planner = caves::CavePlanner::forWorld(world);
            Stats stats;
            const int regions = world.width * world.height;
            for (int z = 0; z < world.height; ++z) {
                for (int x = 0; x < world.width; ++x) {
                    const auto& region =
                        world.regions[size_t(z) * world.width + x];
                    if (region.land_height_m > SEA_LEVEL_Y) ++stats.landRegions;
                    const auto plan = planner.regionPlan(x, z);
                    if (plan.nodes.empty()) {
                        if (stats.emptyX < 0) {
                            stats.emptyX = x;
                            stats.emptyZ = z;
                        }
                        continue;
                    }
                    ++stats.caveRegions;
                    if (int(plan.nodes.size()) > stats.clusterSize) {
                        stats.clusterSize = int(plan.nodes.size());
                        stats.clusterX = x;
                        stats.clusterZ = z;
                    }
                    bool kindSeen[3] = {false, false, false};
                    for (const auto& node : plan.nodes) {
                        kindSeen[int(node.kind)] = true;
                        stats.minY = std::min(stats.minY, node.centerY);
                        stats.maxY = std::max(stats.maxY, node.centerY);
                        stats.depths.push_back(node.centerY);
                        if (node.kind == caves::CaveNodeKind::Entrance)
                            ++stats.entrances;
                        CHECK(node.minY >= caves::MinCarveY);
                        CHECK(node.maxY <= WORLD_HEIGHT_Y - 1);
                    }
                    if (int(kindSeen[0]) + int(kindSeen[1]) +
                            int(kindSeen[2]) >=
                        2)
                        ++stats.mixedKindRegions;
                }
            }
            CHECK(stats.landRegions > regions / 10);
            CHECK(stats.caveRegions > 0 && stats.caveRegions < regions);
            CHECK(stats.entrances > 0);
            CHECK(stats.clusterSize >= 2);
            CHECK(stats.emptyX >= 0);
            CHECK(stats.mixedKindRegions > 0);
            CHECK(stats.minY >= caves::MinCarveY);
            CHECK(stats.maxY <= WORLD_HEIGHT_Y - 1);
            std::sort(stats.depths.begin(), stats.depths.end());
            CHECK(!stats.depths.empty());
            const int p10 = stats.depths[stats.depths.size() / 10];
            const int p50 = stats.depths[stats.depths.size() / 2];
            const int p90 = stats.depths[stats.depths.size() * 9 / 10];
            CHECK(p10 < p50 && p50 < p90);
            const double caveShare =
                double(stats.caveRegions) / double(regions);
            const double entrancesPerLand =
                double(stats.entrances) / double(stats.landRegions);
            CHECK(caveShare > 0.05 && caveShare < 0.6);
            CHECK(entrancesPerLand > 0.0 && entrancesPerLand < 0.25);
            std::cout << (sphere ? "sphere" : "torus") << " seed=" << seed
                      << " caveShare=" << caveShare
                      << " entrancesPerLand=" << entrancesPerLand
                      << " depthP10=" << p10 << " depthP50=" << p50
                      << " depthP90=" << p90 << " cluster=" << stats.clusterX
                      << "," << stats.clusterZ << " nodes=" << stats.clusterSize
                      << " empty=" << stats.emptyX << "," << stats.emptyZ
                      << " mixedKindRegions=" << stats.mixedKindRegions << "\n";
        }
    }
}
