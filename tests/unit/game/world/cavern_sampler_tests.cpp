#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <iostream>
#include <limits>
#include <map>
#include <set>
#include <thread>
#include <tuple>
#include <vector>

#include "test.hpp"
#include "world/generation/caves/cave_plan.hpp"
#include "world/generation/caves/cave_sampler.hpp"
#include "world/topology/surface_topology.hpp"
#include "world/world.hpp"

namespace {

caves::CaveTerrain flatTerrain(int surfaceY = 420) {
    return [surfaceY](int64_t, int64_t) {
        caves::CaveColumn column;
        column.surfaceY = surfaceY;
        column.waterTopY = -1;
        column.hillside = true;
        return column;
    };
}

SurfaceTopology testTopology(bool sphere, int regions) {
    if (sphere)
        return SurfaceTopology::forSphere(regions * WorldWrap::RegionSize);
    return SurfaceTopology::fromWorld(WorldShape::Torus, 0, regions, regions,
                                      95);
}

caves::CavePlanner plannerFor(bool sphere, int regions, uint64_t seed,
                              caves::CaveTerrain terrain) {
    return caves::CavePlanner(testTopology(sphere, regions), regions, regions,
                              seed, std::move(terrain));
}

class FieldCache {
   public:
    explicit FieldCache(const caves::CaveSampler& source) : sampler(source) {}

    const caves::CaveChunkField& field(int64_t x, int64_t z) {
        const TileImage tile = sampler.topology().canonicalTile(x, z);
        const int64_t cx = tile.canonical.x / 16;
        const int64_t cz = tile.canonical.z / 16;
        const uint64_t key = (uint64_t(uint32_t(cx)) << 32) | uint32_t(cz);
        auto found = fields.find(key);
        if (found == fields.end())
            found = fields.emplace(key, sampler.buildChunk(cx, cz)).first;
        return found->second;
    }

    const caves::CaveColumnAir& column(int64_t x, int64_t z) {
        const TileImage tile = sampler.topology().canonicalTile(x, z);
        return field(x, z).column(tile.canonical.x, tile.canonical.z);
    }

    const caves::CaveSampler& sampler;
    std::map<uint64_t, caves::CaveChunkField> fields;
};

std::vector<caves::CaveNode> entranceNodes(const caves::CavePlanner& planner) {
    std::vector<caves::CaveNode> entrances;
    for (int rz = 0; rz < planner.heightRegions(); ++rz)
        for (int rx = 0; rx < planner.widthRegions(); ++rx)
            for (const auto& node : planner.regionPlan(rx, rz).nodes)
                if (node.kind == caves::CaveNodeKind::Entrance)
                    entrances.push_back(node);
    return entrances;
}

struct WalkResult {
    bool reached = false;
    int deepest = std::numeric_limits<int>::max();
    int visited = 0;
    std::set<std::tuple<int64_t, int64_t, int>> floors;
};

bool walkableFloor(const caves::CaveColumnAir& col,
                   const caves::CaveColumn& terrain, int floor) {
    if (floor < caves::MinCarveY || floor > terrain.surfaceY) return false;
    for (const auto& interval : col) {
        if (interval.minY != floor) continue;
        return interval.height() >= 2 || interval.maxY >= terrain.surfaceY;
    }
    return false;
}

WalkResult walkFlood(
    const caves::CaveSampler& sampler, FieldCache& cache,
    const std::vector<std::tuple<int64_t, int64_t, int>>& starts, int targetY,
    int maxVisited = 40000, bool stopAtTarget = true) {
    WalkResult result;
    std::deque<std::tuple<int64_t, int64_t, int>> queue;
    for (const auto& start : starts) {
        if (result.floors.insert(start).second) queue.push_back(start);
    }
    const int dirs[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    while (!queue.empty() && result.visited < maxVisited) {
        auto [x, z, floor] = queue.front();
        queue.pop_front();
        ++result.visited;
        result.deepest = std::min(result.deepest, floor);
        if (result.deepest <= targetY) {
            result.reached = true;
            if (stopAtTarget) break;
        }
        for (const auto& d : dirs) {
            const TileImage tile =
                sampler.topology().canonicalTile(x + d[0], z + d[1]);
            const int64_t nx = tile.canonical.x;
            const int64_t nz = tile.canonical.z;
            const auto& col = cache.column(nx, nz);
            const caves::CaveColumn terrain = sampler.terrainAt(nx, nz);
            for (const auto& interval : col) {
                const int nextFloor = interval.minY;
                if (nextFloor - floor > 1) continue;
                if (floor - nextFloor > 1) continue;
                if (!walkableFloor(col, terrain, nextFloor)) continue;
                auto air = [&](int y) {
                    return y > terrain.surfaceY || col.containsAir(y);
                };
                const int head = std::max(floor, nextFloor) + 1;
                if (!air(head) || (head <= sampler.terrainAt(x, z).surfaceY &&
                                   !cache.column(x, z).containsAir(head)))
                    continue;
                const auto state = std::make_tuple(nx, nz, nextFloor);
                if (result.floors.insert(state).second) queue.push_back(state);
            }
        }
    }
    return result;
}

std::vector<std::tuple<int64_t, int64_t, int>> mouthStarts(
    const caves::CaveSampler& sampler, FieldCache& cache,
    const caves::CaveNode& entrance) {
    std::vector<std::tuple<int64_t, int64_t, int>> starts;
    int64_t mx = int64_t(std::floor(entrance.x));
    int64_t mz = int64_t(std::floor(entrance.z));
    for (int dz = -2; dz <= 2; ++dz)
        for (int dx = -2; dx <= 2; ++dx) {
            const TileImage tile =
                sampler.topology().canonicalTile(mx + dx, mz + dz);
            const int64_t x = tile.canonical.x;
            const int64_t z = tile.canonical.z;
            const auto& col = cache.column(x, z);
            const auto terrain = sampler.terrainAt(x, z);
            for (const auto& interval : col)
                if (interval.maxY >= terrain.surfaceY &&
                    interval.minY <= terrain.surfaceY)
                    starts.emplace_back(x, z, interval.minY);
        }
    return starts;
}

}  // namespace

namespace {

struct ScanSummary {
    int airColumns = 0;
    int multiColumns = 0;
    int stackedRoomColumns = 0;
    int maxIntervals = 0;
    int minAirY = std::numeric_limits<int>::max();
    int maxAirY = std::numeric_limits<int>::min();
    int roofViolations = 0;
    int sampleColumns = 0;
};

bool intervalsOverlap(const caves::CaveColumnAir& a,
                      const caves::CaveColumnAir& b) {
    for (const auto& left : a)
        for (const auto& right : b)
            if (left.minY <= right.maxY && right.minY <= left.maxY) return true;
    return false;
}

bool columnEquals(const caves::CaveColumnAir& a,
                  const caves::CaveColumnAir& b) {
    if (a.count != b.count) return false;
    for (int i = 0; i < a.count; ++i) {
        if (a.intervals[size_t(i)].minY != b.intervals[size_t(i)].minY ||
            a.intervals[size_t(i)].maxY != b.intervals[size_t(i)].maxY)
            return false;
    }
    return true;
}

bool fieldEquals(const caves::CaveChunkField& a,
                 const caves::CaveChunkField& b) {
    if (a.chunkX() != b.chunkX() || a.chunkZ() != b.chunkZ() ||
        a.empty() != b.empty() || a.minY() != b.minY() || a.maxY() != b.maxY())
        return false;
    for (int z = 0; z < 16; ++z)
        for (int x = 0; x < 16; ++x) {
            if (!columnEquals(
                    a.column(a.chunkX() * 16 + x, a.chunkZ() * 16 + z),
                    b.column(b.chunkX() * 16 + x, b.chunkZ() * 16 + z)))
                return false;
        }
    return true;
}

std::set<uint64_t> chunksAroundNodes(const caves::CavePlanner& planner,
                                     int radiusChunks = 1) {
    std::set<uint64_t> chunks;
    for (int rz = 0; rz < planner.heightRegions(); ++rz)
        for (int rx = 0; rx < planner.widthRegions(); ++rx)
            for (const auto& node : planner.regionPlan(rx, rz).nodes) {
                const int64_t cx = int64_t(std::floor(node.x)) / 16;
                const int64_t cz = int64_t(std::floor(node.z)) / 16;
                for (int dz = -radiusChunks; dz <= radiusChunks; ++dz)
                    for (int dx = -radiusChunks; dx <= radiusChunks; ++dx) {
                        const int64_t nx = cx + dx;
                        const int64_t nz = cz + dz;
                        if (nx < 0 || nz < 0 ||
                            nx >= planner.topology().chunksX() ||
                            nz >= planner.topology().chunksZ())
                            continue;
                        chunks.insert((uint64_t(uint32_t(nx)) << 32) |
                                      uint32_t(nz));
                    }
            }
    return chunks;
}

}  // namespace

TEST(cavern_sampler_disjoint_intervals_stacked_rooms_and_roof) {
    for (bool sphere : {false, true}) {
        const int regions = sphere ? 16 : 8;
        const uint64_t seed = sphere ? 42 : 4242;
        auto planner = plannerFor(sphere, regions, seed, flatTerrain(420));
        caves::CaveSampler sampler(planner);
        const std::set<uint64_t> chunks = chunksAroundNodes(planner, 1);
        CHECK(!chunks.empty());
        ScanSummary summary;
        int loam = 0, bare = 0;
        const auto entrances = entranceNodes(planner);
        int processedChunks = 0;
        for (uint64_t key : chunks) {
            if (++processedChunks > 140) break;
            const int64_t cx = int64_t(key >> 32);
            const int64_t cz = int64_t(uint32_t(key));
            const auto field = sampler.buildChunk(cx, cz);
            for (int lz = 0; lz < 16; ++lz)
                for (int lx = 0; lx < 16; ++lx) {
                    const int64_t x = cx * 16 + lx;
                    const int64_t z = cz * 16 + lz;
                    const auto& column = field.column(x, z);
                    ++summary.sampleColumns;
                    if (column.empty()) continue;
                    ++summary.airColumns;
                    summary.maxIntervals =
                        std::max(summary.maxIntervals, column.count);
                    if (column.count > 1) ++summary.multiColumns;
                    int stackedRooms = 0;
                    for (int i = 0; i < column.count; ++i) {
                        const auto& interval = column.intervals[size_t(i)];
                        CHECK(interval.valid());
                        if (column.soilAt(interval.minY - 1)) {
                            CHECK(interval.minY > caves::MinCarveY);
                            CHECK(interval.maxY <= 420 - caves::RoofKeep);
                            CHECK(interval.height() >= 5);
                            ++loam;
                        } else if (interval.height() >= 5)
                            ++bare;
                        CHECK(interval.minY >= caves::MinCarveY);
                        CHECK(interval.maxY <= 420);
                        summary.minAirY =
                            std::min(summary.minAirY, interval.minY);
                        summary.maxAirY =
                            std::max(summary.maxAirY, interval.maxY);
                        if (i > 0) {
                            const auto& previous =
                                column.intervals[size_t(i - 1)];
                            CHECK(previous.minY < interval.minY);
                            CHECK(previous.maxY + 1 < interval.minY);
                        }
                        if (interval.height() >= 3) ++stackedRooms;
                    }
                    if (stackedRooms >= 2) ++summary.stackedRoomColumns;
                    bool nearEntrance = false;
                    for (const auto& entrance : entrances)
                        if (std::hypot(double(x) - entrance.x,
                                       double(z) - entrance.z) < 120.0) {
                            nearEntrance = true;
                            break;
                        }
                    if (!nearEntrance) {
                        for (const auto& interval : column)
                            if (interval.maxY > 420 - caves::RoofKeep)
                                ++summary.roofViolations;
                    }
                }
        }
        CHECK(loam > 0 && bare > 0);
        CHECK(summary.airColumns > 0);
        CHECK(summary.multiColumns > 0);
        CHECK(summary.maxIntervals > 1);
        CHECK(summary.stackedRoomColumns > 0);
        CHECK(summary.minAirY >= caves::MinCarveY);
        CHECK(summary.maxAirY <= 420);
        CHECK(summary.roofViolations == 0);
        CHECK(sampler.column(0, 0).count >= 0);
        const auto repeat = sampler.buildChunk(0, 0);
        const auto repeat2 = sampler.buildChunk(0, 0);
        CHECK(fieldEquals(repeat, repeat2));
    }
}

TEST(cavern_multi_exit_walk) {
    auto planner = plannerFor(false, 12, 4242, flatTerrain());
    caves::CaveSampler sampler(planner);
    FieldCache cache(sampler);
    // Meet in the middle so broad side halls cannot exhaust the search
    // before the long climb up to the other surface.
    auto from = [&](int rx, int rz) {
        for (auto n : planner.regionPlan(rx, rz).nodes) {
            if (n.kind != caves::CaveNodeKind::Entrance) continue;
            auto starts = mouthStarts(sampler, cache, n);
            CHECK(!starts.empty());
            return walkFlood(sampler, cache, starts, 0, 100000, false);
        }
        throw std::runtime_error("missing entrance");
    };
    const auto north = from(4, 1), south = from(4, 3);
    CHECK(std::ranges::any_of(north.floors, [&](auto p) {
        return std::get<2>(p) < 330 && south.floors.contains(p);
    }));
}

TEST(cavern_sampler_entrance_descent_junction_and_dead_ends) {
    // Keep the regional roll and candidate positions fixed. Uplands get
    // additional mouths, and a flat dry site still reaches the surface.
    for (bool sphere : {false, true}) {
        auto plains = plannerFor(sphere, 32, 4242, [](int64_t, int64_t) {
            caves::CaveColumn c;
            c.surfaceY = 420;
            c.waterTopY = -1;
            return c;
        });
        auto hills = plannerFor(sphere, 32, 4242, flatTerrain());
        const auto low = entranceNodes(plains);
        const auto high = entranceNodes(hills);
        CHECK(!low.empty() && high.size() > low.size());
        for (auto& n : low)
            CHECK(std::ranges::any_of(high, [&](const auto& h) {
                return n.id == h.id && n.x == h.x && n.z == h.z;
            }));
        caves::CaveSampler sampler(plains);
        FieldCache cache(sampler);
        CHECK(!mouthStarts(sampler, cache, low.front()).empty());
    }

    // A descending entrance reaches the lowest Y band on a fixed seed.
    {
        auto planner = plannerFor(false, 8, 4242, flatTerrain(128));
        auto entrances = entranceNodes(planner);
        CHECK(!entrances.empty());
        caves::CaveSampler sampler(planner);
        FieldCache cache(sampler);
        bool reachedLow = false;
        for (const auto& entrance : entrances) {
            if (entrance.centerY > 64) continue;
            const auto starts = mouthStarts(sampler, cache, entrance);
            CHECK(!starts.empty());
            const WalkResult walk =
                walkFlood(sampler, cache, starts, 64, 40000);
            if (walk.reached) {
                reachedLow = true;
                break;
            }
        }
        CHECK(reachedLow);
    }

    // Torus and Sphere entrances connect a dry mouth to the deep network with
    // character clearance, support and max one-tile steps.
    for (bool sphere : {false, true}) {
        const int regions = sphere ? 16 : 8;
        const uint64_t seed = sphere ? 42 : 4242;
        auto planner = plannerFor(sphere, regions, seed, flatTerrain(420));
        const auto entrances = entranceNodes(planner);
        CHECK(!entrances.empty());
        caves::CaveSampler sampler(planner);
        FieldCache cache(sampler);
        bool descended = false;
        bool reachedJunction = false;
        bool reachedChamber = false;
        int reachedNodes = 0;
        for (const auto& entrance : entrances) {
            const int64_t mx = int64_t(std::floor(entrance.x));
            const int64_t mz = int64_t(std::floor(entrance.z));
            const auto starts = mouthStarts(sampler, cache, entrance);
            if (starts.empty()) continue;
            // The mouth opens to the surface and adjacent ground can step in.
            bool outsideStep = false;
            for (const auto& [sx, sz, floor] : starts) {
                if (std::abs(floor - 420) <= 2) outsideStep = true;
                for (int dz = -2; dz <= 2 && !outsideStep; ++dz)
                    for (int dx = -2; dx <= 2 && !outsideStep; ++dx) {
                        const TileImage tile =
                            sampler.topology().canonicalTile(sx + dx, sz + dz);
                        const auto& col =
                            cache.column(tile.canonical.x, tile.canonical.z);
                        const auto terrain = sampler.terrainAt(
                            tile.canonical.x, tile.canonical.z);
                        if (std::abs((terrain.surfaceY + 1) - floor) <= 1 &&
                            std::abs(tile.canonical.x - mx) <= 3 &&
                            std::abs(tile.canonical.z - mz) <= 3 &&
                            !col.supportsFeet(floor, 2)) {
                            outsideStep = true;
                        }
                    }
            }
            CHECK(outsideStep);
            const WalkResult walk = walkFlood(sampler, cache, starts,
                                              entrance.centerY, 12000, false);
            if (!walk.reached) continue;
            descended = true;
            std::set<uint64_t> nodesReached;
            bool junctionHere = false;
            bool chamberHere = false;
            for (int rz = 0; rz < planner.heightRegions(); ++rz)
                for (int rx = 0; rx < planner.widthRegions(); ++rx)
                    for (const auto& node : planner.regionPlan(rx, rz).nodes) {
                        if (node.kind == caves::CaveNodeKind::Entrance)
                            continue;
                        const int64_t nx = int64_t(std::floor(node.x));
                        const int64_t nz = int64_t(std::floor(node.z));
                        for (const auto& [wx, wz, floor] : walk.floors) {
                            if (std::abs(wx - nx) <= 2 &&
                                std::abs(wz - nz) <= 2 &&
                                std::abs(floor - node.minY) <= 2) {
                                nodesReached.insert(node.id);
                                if (node.kind == caves::CaveNodeKind::Junction)
                                    junctionHere = true;
                                if (node.kind == caves::CaveNodeKind::Chamber)
                                    chamberHere = true;
                                break;
                            }
                        }
                    }
            reachedNodes = int(nodesReached.size());
            reachedJunction = reachedJunction || junctionHere;
            reachedChamber = reachedChamber || chamberHere;
            if (reachedNodes >= 2 && reachedJunction && reachedChamber) break;
        }
        CHECK(descended);
        CHECK(reachedNodes >= 2);
        CHECK(reachedJunction);
        CHECK(reachedChamber);

        // Walkable floor graph contains dead ends away from the entrances.
        bool deadEnd = false;
        const std::set<uint64_t> chunks = chunksAroundNodes(planner, 1);
        const int dirs[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
        int processedChunks = 0;
        for (uint64_t key : chunks) {
            if (++processedChunks > 140) break;
            const int64_t cx = int64_t(key >> 32);
            const int64_t cz = int64_t(uint32_t(key));
            const auto field = sampler.buildChunk(cx, cz);
            for (int lz = 0; lz < 16 && !deadEnd; ++lz)
                for (int lx = 0; lx < 16 && !deadEnd; ++lx) {
                    const int64_t x = cx * 16 + lx;
                    const int64_t z = cz * 16 + lz;
                    const auto& col = field.column(x, z);
                    for (const auto& interval : col) {
                        const int floor = interval.minY;
                        if (!walkableFloor(col, sampler.terrainAt(x, z), floor))
                            continue;
                        int nearEntrance = 0;
                        for (const auto& entrance : entrances)
                            if (std::hypot(double(x) - entrance.x,
                                           double(z) - entrance.z) < 6.0)
                                ++nearEntrance;
                        if (nearEntrance) continue;
                        int degree = 0;
                        for (const auto& d : dirs) {
                            const TileImage tile =
                                sampler.topology().canonicalTile(x + d[0],
                                                                 z + d[1]);
                            const auto& ncol = cache.column(tile.canonical.x,
                                                            tile.canonical.z);
                            if (walkableFloor(
                                    ncol,
                                    sampler.terrainAt(tile.canonical.x,
                                                      tile.canonical.z),
                                    floor) ||
                                walkableFloor(
                                    ncol,
                                    sampler.terrainAt(tile.canonical.x,
                                                      tile.canonical.z),
                                    floor - 1) ||
                                walkableFloor(
                                    ncol,
                                    sampler.terrainAt(tile.canonical.x,
                                                      tile.canonical.z),
                                    floor + 1))
                                ++degree;
                        }
                        if (degree == 1) {
                            deadEnd = true;
                            break;
                        }
                    }
                }
            if (deadEnd) break;
        }
        CHECK(deadEnd);
    }
}

TEST(cavern_sampler_protects_water_beds_banks_and_sites) {
    const int regions = 8;
    constexpr int64_t wetLimit = 512;
    auto baseTerrain = [](int64_t, int64_t z) {
        caves::CaveColumn column;
        if (z < wetLimit) {
            column.surfaceY = 64;
            column.waterTopY = 384;
            column.hillside = false;
        } else {
            column.surfaceY = 420;
            column.waterTopY = -1;
            column.hillside = true;
        }
        return column;
    };
    auto basePlanner = plannerFor(false, regions, 4242, baseTerrain);
    auto baseEntrances = entranceNodes(basePlanner);
    (void)baseEntrances;
    caves::CaveSampler baseSampler(basePlanner);
    FieldCache cache(baseSampler);
    const std::set<uint64_t> chunks = chunksAroundNodes(basePlanner, 1);
    CHECK(!chunks.empty());

    bool seaRoom = false;
    bool landCave = false;
    for (uint64_t key : chunks) {
        const int64_t cx = int64_t(key >> 32);
        const int64_t cz = int64_t(uint32_t(key));
        const auto field = baseSampler.buildChunk(cx, cz);
        for (int lz = 0; lz < 16; ++lz)
            for (int lx = 0; lx < 16; ++lx) {
                const int64_t x = cx * 16 + lx;
                const int64_t z = cz * 16 + lz;
                const auto& col = field.column(x, z);
                if (col.empty()) continue;
                if (z < wetLimit - caves::tuning::WetBankBuffer) {
                    for (const auto& interval : col) {
                        CHECK(interval.maxY <= 64 - caves::tuning::WetBuffer);
                        if (interval.height() >= 2) seaRoom = true;
                    }
                } else if (z > wetLimit + caves::tuning::WetBankBuffer) {
                    landCave = true;
                } else if (z - caves::tuning::WetBankBuffer < wetLimit) {
                    for (const auto& interval : col)
                        for (int y = interval.minY; y <= interval.maxY; ++y) {
                            CHECK(!(y > 64 - caves::tuning::WetBuffer &&
                                    y <= 384 + caves::tuning::WetBuffer));
                        }
                }
            }
    }
    CHECK(seaRoom);
    CHECK(landCave);

    // Protected structure sites, lava and vents keep a solid buffer.
    const int64_t protectedX = 42, protectedZ = 600;
    const int64_t lavaX = 43, lavaZ = 601;
    const int64_t ventX = 44, ventZ = 602;
    auto siteTerrain = [=](int64_t x, int64_t z) {
        caves::CaveColumn column;
        if (z < wetLimit) {
            column.surfaceY = 64;
            column.waterTopY = 384;
            column.hillside = false;
        } else {
            column.surfaceY = 420;
            column.waterTopY = -1;
            column.hillside = true;
        }
        column.protectedSite = x == protectedX && z == protectedZ;
        column.lava = x == lavaX && z == lavaZ;
        column.vent = x == ventX && z == ventZ;
        return column;
    };
    auto sitePlanner = plannerFor(false, regions, 4242, siteTerrain);
    caves::CaveSampler siteSampler(sitePlanner);
    const std::set<uint64_t> siteChunks = chunksAroundNodes(sitePlanner, 1);
    CHECK(!siteChunks.empty());
    bool airFound = false;
    for (uint64_t key : siteChunks) {
        const int64_t cx = int64_t(key >> 32);
        const int64_t cz = int64_t(uint32_t(key));
        const auto field = siteSampler.buildChunk(cx, cz);
        for (int lz = 0; lz < 16; ++lz)
            for (int lx = 0; lx < 16; ++lx) {
                const int64_t x = cx * 16 + lx;
                const int64_t z = cz * 16 + lz;
                const auto& col = field.column(x, z);
                if (col.empty()) continue;
                airFound = true;
                const bool nearSite =
                    (std::abs(x - protectedX) <= caves::tuning::SiteBuffer &&
                     std::abs(z - protectedZ) <= caves::tuning::SiteBuffer) ||
                    (std::abs(x - lavaX) <= caves::tuning::SiteBuffer &&
                     std::abs(z - lavaZ) <= caves::tuning::SiteBuffer) ||
                    (std::abs(x - ventX) <= caves::tuning::SiteBuffer &&
                     std::abs(z - ventZ) <= caves::tuning::SiteBuffer);
                CHECK(!nearSite);
            }
    }
    CHECK(airFound);
}

TEST(cavern_sampler_seams_and_order_independence) {
    uint64_t torusSeamSeed = 4242;
    for (uint64_t candidate = 1; candidate < 400; ++candidate) {
        auto probe = plannerFor(false, 8, candidate, flatTerrain(420));
        bool crosses = false;
        const int period = 8 * WorldWrap::RegionSize;
        for (int rz = 0; rz < 8 && !crosses; ++rz)
            for (int rx = 0; rx < 8 && !crosses; ++rx)
                for (const auto& node : probe.regionPlan(rx, rz).nodes) {
                    if (node.kind == caves::CaveNodeKind::Entrance) continue;
                    const double reach = node.radius * 1.25 + 2.0;
                    if (node.x - reach < 0 || node.x + reach > period ||
                        node.z - reach < 0 || node.z + reach > period) {
                        crosses = true;
                        break;
                    }
                }
        if (crosses) {
            torusSeamSeed = candidate;
            break;
        }
    }
    for (bool sphere : {false, true}) {
        const int regions = sphere ? 16 : 8;
        const uint64_t seed = sphere ? 42 : torusSeamSeed;
        auto planner = plannerFor(sphere, regions, seed, flatTerrain(420));
        caves::CaveSampler sampler(planner);
        const int chunksX = planner.topology().chunksX();
        const int chunksZ = planner.topology().chunksZ();

        std::vector<std::pair<int64_t, int64_t>> queries;
        for (const auto& chunk : chunksAroundNodes(planner, 1)) {
            queries.emplace_back(int64_t(chunk >> 32),
                                 int64_t(uint32_t(chunk)));
        }
        if (queries.size() > 64) queries.resize(64);
        // Include both sides of chunk, region and topology seams.
        for (int64_t x :
             {int64_t(0), int64_t(chunksX / 8 - 1), int64_t(chunksX - 1),
              int64_t(chunksX / 8), int64_t(chunksX / 8 - 1) + 8}) {
            for (int64_t z : {int64_t(0), int64_t(chunksZ - 1),
                              int64_t(chunksZ / 8), int64_t(chunksZ / 8 - 1)})
                queries.emplace_back(x, z);
        }
        std::sort(queries.begin(), queries.end());
        queries.erase(std::unique(queries.begin(), queries.end()),
                      queries.end());

        std::vector<caves::CaveChunkField> reference;
        reference.reserve(queries.size());
        for (const auto& [x, z] : queries)
            reference.push_back(sampler.buildChunk(x, z));

        std::vector<caves::CaveChunkField> reversed(queries.size());
        for (size_t i = queries.size(); i-- > 0;)
            reversed[i] =
                sampler.buildChunk(queries[i].first, queries[i].second);
        for (size_t i = 0; i < queries.size(); ++i)
            CHECK(fieldEquals(reference[i], reversed[i]));

        std::vector<caves::CaveChunkField> parallel(queries.size());
        std::vector<std::thread> threads;
        for (int worker = 0; worker < 4; ++worker) {
            const size_t begin = queries.size() * size_t(worker) / 4;
            const size_t end = queries.size() * size_t(worker + 1) / 4;
            threads.emplace_back([&, begin, end, worker] {
                if (worker % 2 == 0) {
                    for (size_t i = begin; i < end; ++i)
                        parallel[i] = sampler.buildChunk(queries[i].first,
                                                         queries[i].second);
                } else {
                    for (size_t i = end; i-- > begin;)
                        parallel[i] = sampler.buildChunk(queries[i].first,
                                                         queries[i].second);
                }
            });
        }
        for (auto& thread : threads) thread.join();
        for (size_t i = 0; i < queries.size(); ++i)
            CHECK(fieldEquals(reference[i], parallel[i]));

        // Chunk fields and the canonical single-column entry agree.
        for (size_t i = 0; i < queries.size(); ++i) {
            const int64_t cx = queries[i].first;
            const int64_t cz = queries[i].second;
            for (int lz = 0; lz < 16; lz += 5)
                for (int lx = 0; lx < 16; lx += 5) {
                    const int64_t x = cx * 16 + lx;
                    const int64_t z = cz * 16 + lz;
                    const auto direct = sampler.column(x, z);
                    CHECK(columnEquals(reference[i].column(x, z), direct));
                }
        }

        // Signed topology aliases return the same canonical column.
        const int periodX = planner.topology().tilesX() > 0
                                ? planner.topology().tilesX()
                                : regions * WorldWrap::RegionSize;
        const int periodZ = planner.topology().tilesZ() > 0
                                ? planner.topology().tilesZ()
                                : regions * WorldWrap::RegionSize;
        for (int i = 0; i < 16; ++i) {
            const int64_t x = (i * 137) % periodX;
            const int64_t z = (i * 193) % periodZ;
            const auto a = sampler.column(x, z);
            const auto b = sampler.column(x + periodX, z + periodZ);
            CHECK(columnEquals(a, b));
        }

        // A cave crosses both chunk and region seams on both sides.
        FieldCache seamCache(sampler);
        bool chunkSeam = false;
        bool regionSeam = false;
        for (int rz = 0; rz < regions && !(chunkSeam && regionSeam); ++rz)
            for (int rx = 0; rx < regions && !(chunkSeam && regionSeam); ++rx)
                for (const auto& node : planner.regionPlan(rx, rz).nodes) {
                    if (node.kind == caves::CaveNodeKind::Entrance) continue;
                    const int reach = int(node.radius * 1.4) + 2;
                    const int64_t nx = int64_t(std::floor(node.x));
                    const int64_t nz = int64_t(std::floor(node.z));
                    for (int b = -reach; b <= reach; ++b) {
                        if ((nx + b) % 16 == 0 && nx + b > 0 &&
                            nx + b < periodX) {
                            const auto& left = seamCache.column(nx + b - 1, nz);
                            const auto& right = seamCache.column(nx + b, nz);
                            if (intervalsOverlap(left, right)) {
                                chunkSeam = true;
                                if ((nx + b) % 128 == 0) regionSeam = true;
                            }
                        }
                        if ((nz + b) % 16 == 0 && nz + b > 0 &&
                            nz + b < periodZ) {
                            const auto& top = seamCache.column(nx, nz + b - 1);
                            const auto& bottom = seamCache.column(nx, nz + b);
                            if (intervalsOverlap(top, bottom)) {
                                chunkSeam = true;
                                if ((nz + b) % 128 == 0) regionSeam = true;
                            }
                        }
                    }
                }
        CHECK(chunkSeam);
        CHECK(regionSeam);

        // Torus caves cross the wrapped topology seam on both sides.
        if (!sphere) {
            bool torusSeam = false;
            for (int rz = 0; rz < regions && !torusSeam; ++rz)
                for (int rx = 0; rx < regions && !torusSeam; ++rx)
                    for (const auto& node : planner.regionPlan(rx, rz).nodes) {
                        if (node.kind == caves::CaveNodeKind::Entrance)
                            continue;
                        const double reach = node.radius * 1.5 + 3.0;
                        const int64_t nz = int64_t(std::floor(node.z));
                        const int64_t nx = int64_t(std::floor(node.x));
                        if (node.x - reach < 0 || node.x + reach > periodX) {
                            for (int d = -3; d <= 3 && !torusSeam; ++d)
                                if (intervalsOverlap(
                                        seamCache.column(periodX - 1, nz + d),
                                        seamCache.column(0, nz + d)))
                                    torusSeam = true;
                        }
                        if (node.z - reach < 0 || node.z + reach > periodZ) {
                            for (int d = -3; d <= 3 && !torusSeam; ++d)
                                if (intervalsOverlap(
                                        seamCache.column(nx + d, periodZ - 1),
                                        seamCache.column(nx + d, 0)))
                                    torusSeam = true;
                        }
                    }
            CHECK(torusSeam);
        }
    }
}

TEST(cavern_world_enables_fields_for_current_generator) {
    World world{};
    world.width = world.height = 2;
    world.regions.resize(4);
    for (int z = 0; z < 2; ++z)
        for (int x = 0; x < 2; ++x) {
            auto& region = world.regions[z * 2 + x];
            region.coord = {unsigned(x), unsigned(z)};
            region.land = LandType::PLAINS;
            region.land_height_m = 420;
            region.land_height_sea_m = 420 - SEA_LEVEL_Y;
        }
    world.generatorVersion = WorldMeta::CavernVersion - 1;
    world.ensureCaverns();
    CHECK(!world.caverns);
    world.generatorVersion = WorldMeta::CavernVersion;
    world.ensureCaverns();
    CHECK(world.caverns);
    const auto fields = world.caverns;
    world.ensureCaverns();
    CHECK(world.caverns == fields);
}
