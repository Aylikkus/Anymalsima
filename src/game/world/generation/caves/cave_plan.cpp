#include "world/generation/caves/cave_plan.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <tuple>
#include <utility>

#include "world/generation/region.hpp"
#include "world/world.hpp"

namespace caves {
namespace {

constexpr uint64_t MixIncrement = 0x9e3779b97f4a7c15ULL;

uint64_t mix64(uint64_t value) {
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}

double unitHash(uint64_t seed, uint64_t a, uint64_t b, uint64_t c,
                uint64_t d = 0) {
    uint64_t h = mix64(seed + MixIncrement);
    h = mix64(h ^ (a + 0x9e3779b97f4a7c15ULL));
    h = mix64(h ^ (b + 0x3c6ef372fe94f82bULL));
    h = mix64(h ^ (c + 0xdaa66d2c7ddef4a1ULL));
    h = mix64(h ^ (d + 0x78dde6e4b7d10997ULL));
    return double(h >> 11) * 0x1.0p-53;
}

uint64_t packNodeId(int regionX, int regionZ, CaveNodeKind kind, int slot) {
    return (uint64_t(uint32_t(regionX)) << 36) |
           (uint64_t(uint32_t(regionZ)) << 20) |
           (uint64_t(uint8_t(kind) & 0x0f) << 16) | uint64_t(slot & 0xffff);
}

uint64_t packConnectionId(int ownerRegionX, int ownerRegionZ, int slot) {
    return (1ULL << 63) | (uint64_t(uint32_t(ownerRegionX)) << 32) |
           (uint64_t(uint32_t(ownerRegionZ)) << 16) | uint64_t(slot & 0xffff);
}

double lerp(double a, double b, double t) { return a + (b - a) * t; }

bool columnBlocked(const CaveColumn& column) {
    return column.protectedSite || column.lava || column.vent;
}

bool validTilePoint(const World& world, int64_t x, int64_t z) {
    return world.width > 0 && world.height > 0 &&
           size_t(world.width) * size_t(world.height) == world.regions.size() &&
           x >= 0 && z >= 0 &&
           x < int64_t(world.width) * WorldWrap::RegionSize &&
           z < int64_t(world.height) * WorldWrap::RegionSize;
}

}  // namespace

uint32_t streamSeed(uint64_t worldSeed, SeedStream stream) {
    return static_cast<uint32_t>(
        mix64(worldSeed ^ (uint64_t(stream) * 0xd1b54a32d192ed03ULL)));
}

Seeds seedsFor(uint64_t worldSeed) {
    return {streamSeed(worldSeed, SeedStream::Density),
            streamSeed(worldSeed, SeedStream::Layout),
            streamSeed(worldSeed, SeedStream::Entrance),
            streamSeed(worldSeed, SeedStream::Connection),
            streamSeed(worldSeed, SeedStream::Shape),
            streamSeed(worldSeed, SeedStream::WallNoise)};
}

CaveDensityField::CaveDensityField(const SurfaceTopology& topology,
                                   uint64_t worldSeed)
    : topology_(topology), seed_(seedsFor(worldSeed).density) {
    field_ =
        SurfaceField(topology_, seed_, seed_, seed_, seed_, seed_, -40.f, 50.f);
}

double CaveDensityField::at(double x, double z) const {
    if (!field_.enabled()) return .5;
    const double broad = field_.value(x, z, tuning::DensityScale, seed_);
    const double detail =
        field_.value(x, z, tuning::DensityDetailScale, seed_ ^ 0x6d2b79f5u);
    return std::clamp(.68 * broad + .32 * detail, 0.0, 1.0);
}

double CaveDensityField::threshold() const { return tuning::DensityThreshold; }

double CaveConnection::influenceRadius() const {
    return radius + tuning::LinkWindingMargin;
}

CaveTerrain worldCaveTerrain(const World& world) {
    const SurfaceTopology topology = world.topology();
    const World* source = &world;
    return [source, topology](int64_t x, int64_t z) -> CaveColumn {
        CaveColumn out;
        if (!validTilePoint(*source, x, z)) return out;
        const int width = source->width;
        const int rx = int(x / WorldWrap::RegionSize);
        const int rz = int(z / WorldWrap::RegionSize);
        const Region& region = source->regions[size_t(rz) * width + rx];
        out.surfaceY = std::clamp(region.land_height_m, 0, WORLD_HEIGHT_Y - 1);
        const bool dry = out.surfaceY > SEA_LEVEL_Y &&
                         region.land != LandType::WATER &&
                         region.land != LandType::DEEP_WATER;
        out.waterTopY =
            out.surfaceY < SEA_LEVEL_Y ? SEA_LEVEL_Y : (dry ? -1 : SEA_LEVEL_Y);
        const bool namedSlope = region.land == LandType::HILLS ||
                                region.land == LandType::MOUNTAINS ||
                                region.land == LandType::PEAK;
        int steepest = 0;
        if (dry) {
            static constexpr int Steps[8][2] = {{1, 0},  {-1, 0}, {0, 1},
                                                {0, -1}, {1, 1},  {1, -1},
                                                {-1, 1}, {-1, -1}};
            for (const auto& step : Steps) {
                const RegionImage image = topology.canonicalRegion(
                    int64_t(rx) + step[0], int64_t(rz) + step[1]);
                if (image.canonicalX < 0 || image.canonicalZ < 0 ||
                    image.canonicalX >= source->width ||
                    image.canonicalZ >= source->height)
                    continue;
                const Region& other =
                    source->regions[size_t(image.canonicalZ) * width +
                                    size_t(image.canonicalX)];
                steepest = std::max(steepest, std::abs(other.land_height_m -
                                                       region.land_height_m));
            }
        }
        out.hillside = dry && (namedSlope || steepest >= 16);
        // Region-scale protected volcanic sites: keep the whole cone region
        // solid until an exact vent/lava probe replaces the macro adapter.
        out.lava = out.vent = region.hasOperation(TerrainOp::Cone);
        return out;
    };
}

CavePlanner::CavePlanner(const SurfaceTopology& topology, int widthRegions,
                         int heightRegions, uint64_t worldSeed,
                         CaveTerrain terrain)
    : topology_(topology),
      widthRegions_(std::max(0, widthRegions)),
      heightRegions_(std::max(0, heightRegions)),
      worldSeed_(worldSeed),
      seeds_(seedsFor(worldSeed)),
      density_(topology, worldSeed),
      terrain_(std::move(terrain)) {}

CavePlanner CavePlanner::forWorld(const World& world) {
    return CavePlanner(world.topology(), world.width, world.height,
                       world.genSettings.seed, worldCaveTerrain(world));
}

struct CavePlanner::PlanCache {
    const CavePlanner& planner;
    std::map<uint64_t, CaveRegionPlan> entries;

    const CaveRegionPlan& get(int64_t regionX, int64_t regionZ) {
        const uint64_t key =
            (uint64_t(uint32_t(regionX)) << 32) | uint32_t(regionZ);
        auto it = entries.find(key);
        if (it != entries.end()) return it->second;
        auto [inserted, added] =
            entries.emplace(key, planner.buildRegionPlan(regionX, regionZ));
        (void)added;
        return inserted->second;
    }
};

CaveRegionPlan CavePlanner::buildRegionPlan(int64_t regionX,
                                            int64_t regionZ) const {
    CaveRegionPlan plan;
    plan.regionX = int(regionX);
    plan.regionZ = int(regionZ);
    if (!validRegion(regionX, regionZ) || !terrain_) return plan;

    const double originX = double(regionX) * WorldWrap::RegionSize;
    const double originZ = double(regionZ) * WorldWrap::RegionSize;
    const uint64_t layout = seeds_.layout;
    const uint64_t rx = uint64_t(uint32_t(regionX));
    const uint64_t rz = uint64_t(uint32_t(regionZ));

    const auto addNode = [&plan](CaveNode node) {
        plan.minY = std::min(plan.minY, node.minY);
        plan.maxY = std::max(plan.maxY, node.maxY);
        plan.nodes.push_back(node);
    };
    const auto candidatePosition = [&](int salt, int slot, double& x,
                                       double& z) {
        const double u =
            unitHash(layout, rx, rz, uint64_t(salt), uint64_t(slot) * 3 + 0);
        const double v =
            unitHash(layout, rx, rz, uint64_t(salt), uint64_t(slot) * 3 + 1);
        const double span =
            double(WorldWrap::RegionSize) - 2.0 * tuning::CandidateMargin;
        x = originX + tuning::CandidateMargin + u * span;
        z = originZ + tuning::CandidateMargin + v * span;
    };

    // Chambers: broad rooms in the broad density clusters.
    for (int slot = 0; slot < tuning::ChamberSlots; ++slot) {
        double x = 0, z = 0;
        candidatePosition(1, slot, x, z);
        if (density_.at(x, z) < density_.threshold()) continue;
        const CaveColumn column =
            terrain_(int64_t(std::floor(x)), int64_t(std::floor(z)));
        if (columnBlocked(column)) continue;
        const int top = column.surfaceY - RoofKeep;
        const int available = top - MinCarveY;
        if (available < 2 * int(tuning::ChamberVerticalMin)) continue;
        const double uRadius = unitHash(layout, rx, rz, 0x10, slot);
        const double uHeight = unitHash(layout, rx, rz, 0x11, slot);
        const double uCentre = unitHash(layout, rx, rz, 0x12, slot);
        const double radius =
            lerp(tuning::ChamberRadiusMin, tuning::ChamberRadiusMax, uRadius);
        double vertical = lerp(tuning::ChamberVerticalMin,
                               tuning::ChamberVerticalMax, uHeight);
        vertical = std::min(vertical, double(available) * .5);
        if (vertical < tuning::ChamberVerticalMin * .5) continue;
        const int half = int(std::ceil(vertical));
        const int low = MinCarveY + half;
        const int high = top - half;
        if (high < low) continue;
        const int centre = low + int(std::floor(uCentre * (high - low + 1)));
        CaveNode node;
        node.kind = CaveNodeKind::Chamber;
        node.regionX = int(regionX);
        node.regionZ = int(regionZ);
        node.x = x;
        node.z = z;
        node.centerY = centre;
        node.minY = std::clamp(centre - half, MinCarveY, top);
        node.maxY = std::clamp(centre + half, MinCarveY, top);
        node.radius = radius;
        node.verticalRadius = vertical;
        node.id = packNodeId(int(regionX), int(regionZ), node.kind, slot);
        node.seed = uint32_t(mix64(layout ^ node.id ^ 0x4348414dULL));
        addNode(node);
    }

    // Junctions: smaller meeting nodes that can also start a network.
    for (int slot = 0; slot < tuning::JunctionSlots; ++slot) {
        double x = 0, z = 0;
        candidatePosition(2, slot, x, z);
        if (density_.at(x, z) <
            density_.threshold() - tuning::JunctionDensitySlack)
            continue;
        const CaveColumn column =
            terrain_(int64_t(std::floor(x)), int64_t(std::floor(z)));
        if (columnBlocked(column)) continue;
        const int top = column.surfaceY - RoofKeep;
        const int available = top - MinCarveY;
        if (available < 2 * int(tuning::JunctionVerticalMin)) continue;
        const double uRadius = unitHash(layout, rx, rz, 0x20, slot);
        const double uHeight = unitHash(layout, rx, rz, 0x21, slot);
        const double uCentre = unitHash(layout, rx, rz, 0x22, slot);
        const double radius =
            lerp(tuning::JunctionRadiusMin, tuning::JunctionRadiusMax, uRadius);
        double vertical = lerp(tuning::JunctionVerticalMin,
                               tuning::JunctionVerticalMax, uHeight);
        vertical = std::min(vertical, double(available) * .5);
        if (vertical < 1.0) continue;
        const int half = int(std::ceil(vertical));
        const int low = MinCarveY + half;
        const int high = top - half;
        if (high < low) continue;
        const int centre = low + int(std::floor(uCentre * (high - low + 1)));
        CaveNode node;
        node.kind = CaveNodeKind::Junction;
        node.regionX = int(regionX);
        node.regionZ = int(regionZ);
        node.x = x;
        node.z = z;
        node.centerY = centre;
        node.minY = std::clamp(centre - half, MinCarveY, top);
        node.maxY = std::clamp(centre + half, MinCarveY, top);
        node.radius = radius;
        node.verticalRadius = vertical;
        node.id = packNodeId(int(regionX), int(regionZ), node.kind, slot);
        node.seed = uint32_t(mix64(layout ^ node.id ^ 0x4a554e43ULL));
        addNode(node);
    }

    // Entrances: at most one dry mouth per region, descending toward
    // a deep anchor. Try several deterministic positions before giving up.
    const double entranceRoll = unitHash(seeds_.entrance, rx, rz, 1);
    if (!plan.nodes.empty() && entranceRoll < tuning::HillsideEntranceChance) {
        for (int attempt = 0; attempt < tuning::EntranceTries; ++attempt) {
            double x = 0, z = 0;
            const double u =
                unitHash(seeds_.entrance, rx, rz, 2, uint64_t(attempt) * 2 + 0);
            const double v =
                unitHash(seeds_.entrance, rx, rz, 2, uint64_t(attempt) * 2 + 1);
            const double span =
                double(WorldWrap::RegionSize) - 2.0 * tuning::CandidateMargin;
            x = originX + tuning::CandidateMargin + u * span;
            z = originZ + tuning::CandidateMargin + v * span;
            if (density_.at(x, z) < tuning::EntranceDensityThreshold) continue;
            const CaveColumn column =
                terrain_(int64_t(std::floor(x)), int64_t(std::floor(z)));
            if (columnBlocked(column) || column.waterTopY >= 0 ||
                (!column.hillside && entranceRoll >= tuning::EntranceChance))
                continue;
            const int top = column.surfaceY - RoofKeep;
            if (top - MinCarveY < 16) continue;
            const double uDepth =
                unitHash(seeds_.entrance, rx, rz, 3, uint64_t(attempt));
            const int descent =
                int(lerp(double(tuning::EntranceDeepMin),
                         double(tuning::EntranceDeepMax), uDepth));
            const int deep =
                std::clamp(column.surfaceY - descent, MinCarveY + 4, top);
            CaveNode node;
            node.kind = CaveNodeKind::Entrance;
            node.regionX = int(regionX);
            node.regionZ = int(regionZ);
            node.x = x;
            node.z = z;
            node.centerY = deep;
            node.minY = std::min(deep, column.surfaceY);
            node.maxY = std::max(deep, column.surfaceY);
            node.surfaceY = column.surfaceY;
            node.radius = tuning::EntranceRadius;
            node.verticalRadius = double(node.maxY - node.minY) * .5;
            node.id = packNodeId(int(regionX), int(regionZ), node.kind, 0);
            node.seed =
                uint32_t(mix64(seeds_.entrance ^ node.id ^ 0x454e5452ULL));
            addNode(node);
            break;
        }
    }

    std::sort(plan.nodes.begin(), plan.nodes.end(),
              [](const CaveNode& a, const CaveNode& b) { return a.id < b.id; });
    return plan;
}

CaveRegionPlan CavePlanner::regionPlan(int64_t regionX, int64_t regionZ) const {
    return buildRegionPlan(regionX, regionZ);
}

namespace {

struct LinkGeometry {
    double dx = 0;
    double dz = 0;
    double horizontal = 0;
    double length = 0;
};

LinkGeometry measureLink(const SurfaceTopology& topology, const CaveNode& from,
                         const CaveNode& to) {
    const PointImage image =
        topology.nearestPointImage(to.x, to.z, from.x, from.z);
    LinkGeometry out;
    out.dx = image.x - from.x;
    out.dz = image.z - from.z;
    out.horizontal = std::hypot(out.dx, out.dz);
    const double dy = double(to.centerY - from.centerY);
    out.length = std::sqrt(out.horizontal * out.horizontal + dy * dy);
    return out;
}

bool linkEligible(const LinkGeometry& link, const CaveNode& from,
                  const CaveNode& to) {
    if (from.kind == CaveNodeKind::Entrance &&
        to.kind == CaveNodeKind::Entrance)
        return false;
    if (link.horizontal < 1.0) return false;
    if (link.length > tuning::MaxLinkDistance) return false;
    if (std::abs(double(to.centerY - from.centerY)) > tuning::MaxLinkDrop)
        return false;
    return true;
}

}  // namespace

std::vector<CaveConnection> CavePlanner::buildConnectionsOwnedBy(
    int64_t regionX, int64_t regionZ, PlanCache& plans) const {
    std::vector<CaveConnection> result;
    if (!validRegion(regionX, regionZ)) return result;
    const CaveRegionPlan& ownerPlan = plans.get(regionX, regionZ);
    if (ownerPlan.empty()) return result;

    const auto ownerKey = std::pair<int, int>(int(regionX), int(regionZ));
    std::vector<std::pair<int, int>> neighbours;
    for (int dz = -tuning::LinkRegionRadius; dz <= tuning::LinkRegionRadius;
         ++dz)
        for (int dx = -tuning::LinkRegionRadius; dx <= tuning::LinkRegionRadius;
             ++dx) {
            if (!dx && !dz) continue;
            const RegionImage image =
                topology_.canonicalRegion(regionX + dx, regionZ + dz);
            const int bx = image.canonicalX;
            const int bz = image.canonicalZ;
            if (!validRegion(bx, bz)) continue;
            if (!(std::pair<int, int>(bx, bz) > ownerKey)) continue;
            neighbours.emplace_back(bx, bz);
        }
    std::sort(neighbours.begin(), neighbours.end());
    neighbours.erase(std::unique(neighbours.begin(), neighbours.end()),
                     neighbours.end());

    struct Edge {
        const CaveNode* from = nullptr;
        const CaveNode* to = nullptr;
        LinkGeometry link;
    };
    std::vector<Edge> edges;

    for (const auto& [bx, bz] : neighbours) {
        const CaveRegionPlan& other = plans.get(bx, bz);
        if (other.empty()) continue;
        // Nearest partner in each state for every owner node, and the reverse,
        // keeps the connection graph compact and deterministic.
        std::vector<std::pair<uint64_t, uint64_t>> pairs;
        const auto addEdge = [&](const CaveNode& from, const CaveNode& to,
                                 const LinkGeometry& link) {
            const std::pair<uint64_t, uint64_t> key{from.id, to.id};
            if (std::find(pairs.begin(), pairs.end(), key) != pairs.end())
                return;
            pairs.push_back(key);
            edges.push_back({&from, &to, link});
        };
        for (const auto& from : ownerPlan.nodes) {
            const CaveNode* best = nullptr;
            double bestLength = std::numeric_limits<double>::max();
            LinkGeometry bestLink{};
            for (const auto& to : other.nodes) {
                const LinkGeometry link = measureLink(topology_, from, to);
                if (!linkEligible(link, from, to)) continue;
                if (link.length < bestLength || (link.length == bestLength &&
                                                 (!best || to.id < best->id))) {
                    best = &to;
                    bestLength = link.length;
                    bestLink = link;
                }
            }
            if (best) addEdge(from, *best, bestLink);
        }
        for (const auto& to : other.nodes) {
            const CaveNode* best = nullptr;
            double bestLength = std::numeric_limits<double>::max();
            LinkGeometry bestLink{};
            for (const auto& from : ownerPlan.nodes) {
                const LinkGeometry link = measureLink(topology_, from, to);
                if (!linkEligible(link, from, to)) continue;
                if (link.length < bestLength ||
                    (link.length == bestLength &&
                     (!best || from.id < best->id))) {
                    best = &from;
                    bestLength = link.length;
                    bestLink = link;
                }
            }
            if (best) addEdge(*best, to, bestLink);
        }
    }

    std::sort(edges.begin(), edges.end(), [](const Edge& a, const Edge& b) {
        return std::tie(a.from->id, a.to->id) < std::tie(b.from->id, b.to->id);
    });
    result.reserve(edges.size());
    int slot = 0;
    for (const auto& edge : edges) {
        const CaveNode& from = *edge.from;
        const CaveNode& to = *edge.to;
        const LinkGeometry& link = edge.link;
        const double uRadius =
            unitHash(seeds_.connection, uint64_t(from.id), uint64_t(to.id), 1);
        const double radius =
            lerp(tuning::LinkRadiusMin, tuning::LinkRadiusMax, uRadius);
        const int vertical = int(std::ceil(radius));
        CaveConnection connection;
        connection.id = packConnectionId(int(regionX), int(regionZ), slot++);
        connection.fromId = from.id;
        connection.toId = to.id;
        connection.ownerRegionX = int(regionX);
        connection.ownerRegionZ = int(regionZ);
        connection.fromX = from.x;
        connection.fromZ = from.z;
        connection.toX = to.x;
        connection.toZ = to.z;
        connection.fromY = from.centerY;
        connection.toY = to.centerY;
        connection.minY =
            std::max(MinCarveY, std::min(from.centerY, to.centerY) - vertical);
        connection.maxY = std::max(from.centerY, to.centerY) + vertical;
        connection.radius = radius;
        connection.length = link.length;
        if (link.horizontal > 0) {
            connection.dirX = link.dx / link.horizontal;
            connection.dirZ = link.dz / link.horizontal;
        }
        connection.seed = uint32_t(
            mix64(seeds_.connection ^ connection.id ^ from.id ^ (to.id << 1)));
        result.push_back(connection);
    }
    return result;
}

std::vector<CaveConnection> CavePlanner::connectionsOwnedBy(
    int64_t regionX, int64_t regionZ) const {
    PlanCache cache{*this, {}};
    return buildConnectionsOwnedBy(regionX, regionZ, cache);
}

CaveChunkPlan CavePlanner::queryChunk(int64_t chunkX, int64_t chunkZ, int minY,
                                      int maxY) const {
    CaveChunkPlan result;
    if (maxY < minY || maxY < MinCarveY) return result;
    const ChunkImage image = topology_.canonicalChunk(chunkX, 0, chunkZ);
    const int cx = image.canonical.x;
    const int cz = image.canonical.z;
    if (cx < 0 || cz < 0 || cx >= topology_.chunksX() ||
        cz >= topology_.chunksZ())
        return result;

    const double minX = double(cx) * WorldWrap::ChunkSize;
    const double maxX = minX + WorldWrap::ChunkSize;
    const double minZ = double(cz) * WorldWrap::ChunkSize;
    const double maxZ = minZ + WorldWrap::ChunkSize;
    const double focusX = (minX + maxX) * .5;
    const double focusZ = (minZ + maxZ) * .5;

    const int regionX = cx / CHUNKS_PER_REGION;
    const int regionZ = cz / CHUNKS_PER_REGION;
    std::vector<std::pair<int, int>> owners;
    for (int dz = -tuning::OwnerSearchRegionRadius;
         dz <= tuning::OwnerSearchRegionRadius; ++dz)
        for (int dx = -tuning::OwnerSearchRegionRadius;
             dx <= tuning::OwnerSearchRegionRadius; ++dx) {
            const RegionImage region = topology_.canonicalRegion(
                int64_t(regionX) + dx, int64_t(regionZ) + dz);
            const int rx = region.canonicalX;
            const int rz = region.canonicalZ;
            if (!validRegion(rx, rz)) continue;
            owners.emplace_back(rx, rz);
        }
    std::sort(owners.begin(), owners.end());
    owners.erase(std::unique(owners.begin(), owners.end()), owners.end());

    PlanCache plans{*this, {}};
    for (const auto& [rx, rz] : owners) {
        const CaveRegionPlan& plan = plans.get(rx, rz);
        for (const auto& node : plan.nodes) {
            if (node.maxY < minY || node.minY > maxY) continue;
            const PointImage point =
                topology_.nearestPointImage(node.x, node.z, focusX, focusZ);
            if (point.x + node.radius <= minX ||
                point.x - node.radius >= maxX ||
                point.z + node.radius <= minZ || point.z - node.radius >= maxZ)
                continue;
            result.nodes.push_back(node);
            result.minY = std::min(result.minY, node.minY);
            result.maxY = std::max(result.maxY, node.maxY);
        }
        const std::vector<CaveConnection> owned =
            buildConnectionsOwnedBy(rx, rz, plans);
        for (const auto& connection : owned) {
            if (connection.maxY < minY || connection.minY > maxY) continue;
            const PointImage a = topology_.nearestPointImage(
                connection.fromX, connection.fromZ, focusX, focusZ);
            const PointImage b = topology_.nearestPointImage(
                connection.toX, connection.toZ, focusX, focusZ);
            const double influence = connection.influenceRadius();
            const double left = std::min(a.x, b.x) - influence;
            const double right = std::max(a.x, b.x) + influence;
            const double top = std::min(a.z, b.z) - influence;
            const double bottom = std::max(a.z, b.z) + influence;
            if (right <= minX || left >= maxX || bottom <= minZ || top >= maxZ)
                continue;
            result.connections.push_back(connection);
            result.minY = std::min(result.minY, connection.minY);
            result.maxY = std::max(result.maxY, connection.maxY);
        }
    }

    std::sort(result.nodes.begin(), result.nodes.end(),
              [](const CaveNode& a, const CaveNode& b) { return a.id < b.id; });
    std::sort(result.connections.begin(), result.connections.end(),
              [](const CaveConnection& a, const CaveConnection& b) {
                  return a.id < b.id;
              });
    result.nodes.erase(std::unique(result.nodes.begin(), result.nodes.end(),
                                   [](const CaveNode& a, const CaveNode& b) {
                                       return a.id == b.id;
                                   }),
                       result.nodes.end());
    result.connections.erase(
        std::unique(result.connections.begin(), result.connections.end(),
                    [](const CaveConnection& a, const CaveConnection& b) {
                        return a.id == b.id;
                    }),
        result.connections.end());
    return result;
}

}  // namespace caves
