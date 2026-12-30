#include "world/generation/landform_conflicts.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <tuple>
#include <utility>
#include <vector>

#include "world/generation/features/context.hpp"
#include "world/generation/features/landform_program.hpp"
#include "world/generation/features/set.hpp"
#include "world/generation/landforms.hpp"
#include "world/save/world_meta.hpp"
#include "world/topology/surface_topology.hpp"
#include "world/world.hpp"

namespace landforms {
namespace {

constexpr double RegionSize = WorldWrap::RegionSize;

// Family admission order. Earlier families keep their fleet; later families
// yield wherever their footprints touch an admitted landform.
enum class Priority : uint8_t {
    Badlands = 0,
    SaltFlats = 1,
    Plateau = 2,
    Crater = 3,
    Volcano = 4,
    Oasis = 5,
    Swamp = 6,
    Marsh = 7,
    Ravine = 8,
    Cliff = 9,
    Glacier = 10,
};

struct Piece {
    enum class Kind : uint8_t { Disc, Box };
    Kind kind = Kind::Disc;
    // Disc: (x0, z0) is the centre and x1 is the radius.
    // Box: x0..x1 and z0..z1 are canonical atlas tile bounds.
    double x0 = 0;
    double z0 = 0;
    double x1 = 0;
    double z1 = 0;

    static Piece disc(double x, double z, double radius) {
        Piece p;
        p.kind = Kind::Disc;
        p.x0 = x;
        p.z0 = z;
        p.x1 = radius;
        return p;
    }
    static Piece box(double minX, double minZ, double maxX, double maxZ) {
        Piece p;
        p.kind = Kind::Box;
        p.x0 = minX;
        p.z0 = minZ;
        p.x1 = maxX;
        p.z1 = maxZ;
        return p;
    }

    double minX() const { return kind == Kind::Disc ? x0 - x1 : x0; }
    double maxX() const { return kind == Kind::Disc ? x0 + x1 : x1; }
    double minZ() const { return kind == Kind::Disc ? z0 - x1 : z0; }
    double maxZ() const { return kind == Kind::Disc ? z0 + x1 : z1; }
};

double pointBoxDistanceSquared(double x, double z, const Piece& box) {
    const double dx = std::max({box.x0 - x, 0.0, x - box.x1});
    const double dz = std::max({box.z0 - z, 0.0, z - box.z1});
    return dx * dx + dz * dz;
}

bool piecesIntersect(const Piece& a, const Piece& b) {
    if (a.kind == Piece::Kind::Disc && b.kind == Piece::Kind::Disc) {
        const double dx = a.x0 - b.x0;
        const double dz = a.z0 - b.z0;
        const double radius = a.x1 + b.x1;
        return dx * dx + dz * dz < radius * radius;
    }
    if (a.kind == Piece::Kind::Disc)
        return pointBoxDistanceSquared(a.x0, a.z0, b) < a.x1 * a.x1;
    if (b.kind == Piece::Kind::Disc)
        return pointBoxDistanceSquared(b.x0, b.z0, a) < b.x1 * b.x1;
    return a.x0 < b.x1 && b.x0 < a.x1 && a.z0 < b.z1 && b.z0 < a.z1;
}

bool piecesIntersect(const std::vector<Piece>& a, const std::vector<Piece>& b) {
    for (const auto& left : a)
        for (const auto& right : b)
            if (piecesIntersect(left, right)) return true;
    return false;
}

int floorCell(double value) { return int(std::floor(value / RegionSize)); }

int lastCell(double value) { return int(std::ceil(value / RegionSize)) - 1; }

// Sparse region-cell grid of accepted footprints. Each bucket keeps a linked
// list of accepted claims so a candidate only compares with nearby shapes.
class Occupancy {
   public:
    Occupancy(const World& world)
        : width_(world.width),
          height_(world.height),
          head_(size_t(std::max(0, world.width)) *
                    size_t(std::max(0, world.height)),
                -1) {}

    bool conflicts(const std::vector<Piece>& pieces) {
        if (shapes_.empty()) return false;
        ++stampCounter_;
        if (stampCounter_ == 0) {
            std::ranges::fill(stamps_, 0);
            stampCounter_ = 1;
        }
        bool hit = false;
        forEachCell(pieces, [&](int cell) {
            if (hit) return;
            for (int32_t entry = head_[size_t(cell)]; entry >= 0;
                 entry = entries_[size_t(entry)].next) {
                const uint32_t claim = entries_[size_t(entry)].claim;
                if (stamps_[claim] == stampCounter_) continue;
                stamps_[claim] = stampCounter_;
                if (piecesIntersect(pieces, shapes_[claim])) {
                    hit = true;
                    return;
                }
            }
        });
        return hit;
    }

    void insert(std::vector<Piece> pieces) {
        const uint32_t claim = uint32_t(shapes_.size());
        shapes_.push_back(std::move(pieces));
        stamps_.push_back(0);
        forEachCell(shapes_.back(), [&](int cell) {
            entries_.push_back({claim, head_[size_t(cell)]});
            head_[size_t(cell)] = int32_t(entries_.size() - 1);
        });
    }

   private:
    template <class Visit>
    void forEachCell(const std::vector<Piece>& pieces, Visit&& visit) const {
        if (width_ <= 0 || height_ <= 0) return;
        for (const auto& piece : pieces) {
            const int firstX =
                std::clamp(floorCell(piece.minX()), 0, width_ - 1);
            const int lastX = std::clamp(lastCell(piece.maxX()), 0, width_ - 1);
            const int firstZ =
                std::clamp(floorCell(piece.minZ()), 0, height_ - 1);
            const int lastZ =
                std::clamp(lastCell(piece.maxZ()), 0, height_ - 1);
            if (lastX < firstX || lastZ < firstZ) continue;
            for (int z = firstZ; z <= lastZ; ++z)
                for (int x = firstX; x <= lastX; ++x) {
                    if (piece.kind == Piece::Kind::Disc) {
                        const Piece cell = Piece::box(
                            double(x) * RegionSize, double(z) * RegionSize,
                            double(x + 1) * RegionSize,
                            double(z + 1) * RegionSize);
                        if (piece.x1 <= 0 ||
                            pointBoxDistanceSquared(piece.x0, piece.z0, cell) >=
                                piece.x1 * piece.x1)
                            continue;
                    }
                    visit(z * width_ + x);
                }
        }
    }

    struct Entry {
        uint32_t claim = 0;
        int32_t next = -1;
    };
    int width_ = 0;
    int height_ = 0;
    std::vector<int32_t> head_;
    std::vector<Entry> entries_;
    std::vector<std::vector<Piece>> shapes_;
    std::vector<uint32_t> stamps_;
    uint32_t stampCounter_ = 0;
};

int64_t floorDiv(int64_t value, int64_t divisor) {
    int64_t quotient = value / divisor;
    if (value % divisor != 0 && (value < 0) != (divisor < 0)) --quotient;
    return quotient;
}

std::vector<Piece> discPieces(const SurfaceTopology& topology, double atlasW,
                              double atlasH, double x, double z,
                              double radius) {
    std::vector<Piece> pieces;
    if (!(radius > 0)) return pieces;
    if (topology.isSphere()) {
        for (const auto& image : topology.pointImages(
                 x, z, -radius, -radius, atlasW + radius, atlasH + radius))
            pieces.push_back(Piece::disc(image.x, image.z, radius));
        return pieces;
    }
    const int64_t periodX = int64_t(std::llround(atlasW));
    const int64_t periodZ =
        topology.wrapsZ() ? int64_t(std::llround(atlasH)) : 0;
    int64_t firstX = 0, lastX = 0;
    int64_t firstZ = 0, lastZ = 0;
    if (periodX > 0) {
        firstX = floorDiv(int64_t(std::floor(-radius - x)), periodX);
        lastX = int64_t(std::floor((atlasW + radius - x) / double(periodX)));
    }
    if (periodZ > 0) {
        firstZ = floorDiv(int64_t(std::floor(-radius - z)), periodZ);
        lastZ = int64_t(std::floor((atlasH + radius - z) / double(periodZ)));
    }
    for (int64_t kz = firstZ; kz <= lastZ; ++kz)
        for (int64_t kx = firstX; kx <= lastX; ++kx)
            pieces.push_back(Piece::disc(x + double(kx * periodX),
                                         z + double(kz * periodZ), radius));
    return pieces;
}

std::vector<Piece> boxPieces(const SurfaceTopology& topology, double atlasW,
                             double atlasH, double x, double z, double halfX,
                             double halfZ) {
    std::vector<Piece> pieces;
    if (!(halfX > 0) || !(halfZ > 0)) return pieces;
    if (topology.isSphere()) {
        for (const auto& image : topology.pointImages(
                 x, z, -halfX, -halfZ, atlasW + halfX, atlasH + halfZ))
            pieces.push_back(Piece::box(image.x - halfX, image.z - halfZ,
                                        image.x + halfX, image.z + halfZ));
        return pieces;
    }
    const int64_t periodX = int64_t(std::llround(atlasW));
    const int64_t periodZ =
        topology.wrapsZ() ? int64_t(std::llround(atlasH)) : 0;
    int64_t firstX = 0, lastX = 0;
    int64_t firstZ = 0, lastZ = 0;
    if (periodX > 0) {
        firstX = floorDiv(int64_t(std::floor(-halfX - x)), periodX);
        lastX = int64_t(std::floor((atlasW + halfX - x) / double(periodX)));
    }
    if (periodZ > 0) {
        firstZ = floorDiv(int64_t(std::floor(-halfZ - z)), periodZ);
        lastZ = int64_t(std::floor((atlasH + halfZ - z) / double(periodZ)));
    }
    for (int64_t kz = firstZ; kz <= lastZ; ++kz)
        for (int64_t kx = firstX; kx <= lastX; ++kx) {
            const double cx = x + double(kx * periodX);
            const double cz = z + double(kz * periodZ);
            pieces.push_back(
                Piece::box(cx - halfX, cz - halfZ, cx + halfX, cz + halfZ));
        }
    return pieces;
}

struct Claim {
    int priority = 0;
    uint64_t key = 0;
    FeatureMask flag = FeatureMask::None;
    bool ravine = false;
    std::vector<size_t> regions;
    std::vector<Piece> pieces;
};

uint64_t regionKey(int64_t x, int64_t z) {
    return (uint64_t(uint32_t(x)) << 32) | uint32_t(z);
}

void addRegionClaim(std::vector<Claim>& claims, int priority, FeatureMask flag,
                    int64_t x, int64_t z, size_t region,
                    std::vector<Piece> pieces) {
    if (pieces.empty()) return;
    Claim claim;
    claim.priority = priority;
    claim.key = regionKey(x, z);
    claim.flag = flag;
    claim.regions.push_back(region);
    claim.pieces = std::move(pieces);
    claims.push_back(std::move(claim));
}

void gatherClusters(World& world, const SurfaceTopology& topology,
                    double atlasW, double atlasH, uint32_t seed,
                    ClusterFamily family, FeatureMask flag, int priority,
                    bool sphere, std::vector<Claim>& claims) {
    struct Group {
        Claim claim;
        bool initialized = false;
    };
    std::map<uint64_t, Group> groups;
    const bool salt = family == ClusterFamily::SaltFlats;
    for (size_t i = 0; i < world.regions.size(); ++i) {
        const Region& region = world.regions[i];
        if (!region.hasFeature(flag)) continue;
        const int64_t rx = region.coord.x, rz = region.coord.y;
        auto cluster = sphere ? clusterAtSphere(family, rx, rz, seed, topology,
                                                world.featureContext.get())
                              : clusterAt(family, rx, rz, seed,
                                          world.featureContext.get());
        const bool fits =
            cluster.active &&
            (sphere ? cluster.fitsSphere(world.width, world.height)
                    : cluster.fitsWorld(world.width, world.height));
        if (fits && cluster.coversRegionCenter(rx, rz)) {
            const uint64_t key =
                (uint64_t(uint32_t(cluster.cellStartX)) << 32) |
                uint32_t(cluster.cellStartZ);
            auto& group = groups[key];
            if (!group.initialized) {
                group.initialized = true;
                auto& claim = group.claim;
                claim.priority = priority;
                claim.key = key;
                claim.flag = flag;
                const double expand = 1.0 + .5 * cluster.warpScale + 1e-9;
                claim.pieces = boxPieces(
                    topology, atlasW, atlasH, cluster.centerX, cluster.centerZ,
                    cluster.radiusX * expand, cluster.radiusZ * expand);
            }
            group.claim.regions.push_back(i);
            continue;
        }
        // A single-region flag from an explicit fixture or older layout keeps
        // its old landmark footprint as one isolated instance.
        const auto kind =
            salt ? LandmarkKind::SaltFlats : LandmarkKind::Badlands;
        auto footprint =
            landmarkFootprint(kind, rx, rz, seed, world.generatorVersion,
                              world.featureContext.get());
        if (salt && region.land == LandType::DEPRESSION)
            footprint.radius = std::min(footprint.radius, 44.0);
        addRegionClaim(claims, priority, flag, rx, rz, i,
                       discPieces(topology, atlasW, atlasH, footprint.centerX,
                                  footprint.centerZ, footprint.radius));
    }
    for (auto& [key, group] : groups) {
        if (!group.initialized || group.claim.regions.empty()) continue;
        claims.push_back(std::move(group.claim));
    }
}

void gatherRavines(World& world, const SurfaceTopology& topology, uint32_t seed,
                   bool sphere, std::vector<Claim>& claims) {
    std::map<uint64_t, Claim> strips;
    for (size_t i = 0; i < world.regions.size(); ++i) {
        Region& region = world.regions[i];
        if (!region.hasFeature(FeatureMask::RAVINE) || !region.ravine) continue;
        const int64_t rx = region.coord.x, rz = region.coord.y;
        const auto strip =
            sphere ? sphereRavineStripForRegion(rx, rz, seed, world.width,
                                                world.height, region.ravine,
                                                world.featureContext.get())
                   : ravineStripForRegion(rx, rz, seed, world.width,
                                          world.height, region.ravine,
                                          world.featureContext.get());
        if (!strip.active) continue;
        auto& claim = strips[strip.key];
        if (claim.regions.empty()) {
            claim.priority = int(Priority::Ravine);
            claim.key = strip.key;
            claim.flag = FeatureMask::RAVINE;
            claim.ravine = true;
            const int64_t x0 = std::min(strip.startRegionX, strip.endRegionX);
            const int64_t x1 = std::max(strip.startRegionX, strip.endRegionX);
            const int64_t z0 = std::min(strip.startRegionZ, strip.endRegionZ);
            const int64_t z1 = std::max(strip.startRegionZ, strip.endRegionZ);
            claim.pieces.push_back(Piece::box(
                double(x0) * RegionSize, double(z0) * RegionSize,
                double(x1 + 1) * RegionSize, double(z1 + 1) * RegionSize));
        }
        claim.regions.push_back(i);
    }
    for (auto& [key, claim] : strips)
        if (!claim.regions.empty()) claims.push_back(std::move(claim));
}

void gatherCliffs(World& world, std::vector<Claim>& claims) {
    std::map<uint64_t, Claim> cells;
    for (size_t i = 0; i < world.regions.size(); ++i) {
        const Region& region = world.regions[i];
        if (!region.hasFeature(FeatureMask::CLIFF)) continue;
        const auto cell = cliffCellAt(int(region.coord.x), int(region.coord.y),
                                      world.width, world.height);
        if (!cell.valid()) continue;
        const uint64_t key =
            (uint64_t(uint32_t(cell.startX)) << 32) | uint32_t(cell.startZ);
        auto& claim = cells[key];
        if (claim.regions.empty()) {
            claim.priority = int(Priority::Cliff);
            claim.key = key;
            claim.flag = FeatureMask::CLIFF;
            claim.pieces.push_back(Piece::box(double(cell.startX) * RegionSize,
                                              double(cell.startZ) * RegionSize,
                                              double(cell.endX) * RegionSize,
                                              double(cell.endZ) * RegionSize));
        }
        claim.regions.push_back(i);
    }
    for (auto& [key, claim] : cells)
        if (!claim.regions.empty()) claims.push_back(std::move(claim));
}

void gatherLandmarks(World& world, const SurfaceTopology& topology,
                     double atlasW, double atlasH, uint32_t seed,
                     std::vector<Claim>& claims) {
    for (size_t i = 0; i < world.regions.size(); ++i) {
        const Region& region = world.regions[i];
        const int64_t rx = region.coord.x, rz = region.coord.y;
        const auto footprint = [&](LandmarkKind kind) {
            return landmarkFootprint(kind, rx, rz, seed, world.generatorVersion,
                                     world.featureContext.get());
        };
        if (region.hasFeature(FeatureMask::PLATEAU)) {
            const auto shape = footprint(LandmarkKind::Plateau);
            addRegionClaim(claims, int(Priority::Plateau), FeatureMask::PLATEAU,
                           rx, rz, i,
                           discPieces(topology, atlasW, atlasH, shape.centerX,
                                      shape.centerZ, shape.radius));
        }
        if (region.hasFeature(FeatureMask::CRATER)) {
            const auto shape = footprint(LandmarkKind::Crater);
            addRegionClaim(claims, int(Priority::Crater), FeatureMask::CRATER,
                           rx, rz, i,
                           discPieces(topology, atlasW, atlasH, shape.centerX,
                                      shape.centerZ, shape.radius));
        }
        if (region.hasFeature(FeatureMask::VOLCANO)) {
            VolcanoOwner owner;
            if (volcanoOwnerForCell(int(rx), int(rz), region.land_height_m,
                                    seed, owner, world.featureContext.get()))
                addRegionClaim(
                    claims, int(Priority::Volcano), FeatureMask::VOLCANO, rx,
                    rz, i,
                    discPieces(topology, atlasW, atlasH, owner.centerX,
                               owner.centerZ, owner.outerRadius));
        }
        if (region.hasFeature(FeatureMask::OASIS)) {
            const auto shape = footprint(LandmarkKind::Oasis);
            addRegionClaim(claims, int(Priority::Oasis), FeatureMask::OASIS, rx,
                           rz, i,
                           discPieces(topology, atlasW, atlasH, shape.centerX,
                                      shape.centerZ, shape.radius));
        }
        const double x0 = double(rx) * RegionSize;
        const double z0 = double(rz) * RegionSize;
        const double x1 = double(rx + 1) * RegionSize;
        const double z1 = double(rz + 1) * RegionSize;
        if (region.hasFeature(FeatureMask::SWAMP))
            addRegionClaim(claims, int(Priority::Swamp), FeatureMask::SWAMP, rx,
                           rz, i, {Piece::box(x0, z0, x1, z1)});
        if (region.hasFeature(FeatureMask::MARSH))
            addRegionClaim(claims, int(Priority::Marsh), FeatureMask::MARSH, rx,
                           rz, i, {Piece::box(x0, z0, x1, z1)});
        if (region.hasFeature(FeatureMask::GLACIER)) {
            const auto ice =
                glacierAt(rx, rz, seed, world.featureContext.get());
            addRegionClaim(claims, int(Priority::Glacier), FeatureMask::GLACIER,
                           rx, rz, i,
                           discPieces(topology, atlasW, atlasH, ice.centerX,
                                      ice.centerZ, ice.extent));
        }
    }
}

void removeClaim(World& world, const Claim& claim) {
    for (size_t index : claim.regions) {
        if (index >= world.regions.size()) continue;
        Region& region = world.regions[index];
        region.removeFeature(claim.flag);
        if (claim.ravine) region.ravine = 0;
        if (claim.flag == FeatureMask::SALT_FLATS)
            region.landform_level_m = std::numeric_limits<int>::min();
    }
}

bool localDiscsConflict(const std::vector<Piece>& pieces,
                        const std::vector<uint16_t>& localRadii, int width,
                        int height) {
    if (localRadii.empty() || width <= 0 || height <= 0) return false;
    for (const auto& piece : pieces) {
        const int firstX = std::clamp(floorCell(piece.minX()), 0, width - 1);
        const int lastX = std::clamp(lastCell(piece.maxX()), 0, width - 1);
        const int firstZ = std::clamp(floorCell(piece.minZ()), 0, height - 1);
        const int lastZ = std::clamp(lastCell(piece.maxZ()), 0, height - 1);
        if (lastX < firstX || lastZ < firstZ) continue;
        for (int z = firstZ; z <= lastZ; ++z)
            for (int x = firstX; x <= lastX; ++x) {
                const uint16_t radius = localRadii[size_t(z) * width + x];
                if (!radius) continue;
                const Piece local =
                    Piece::disc((double(x) + .5) * RegionSize,
                                (double(z) + .5) * RegionSize, double(radius));
                if (piecesIntersect(piece, local)) return true;
            }
    }
    return false;
}

void rebuildAfterLocalRemoval(World& world, const features::Context& context,
                              const std::vector<uint32_t>& clearMask) {
    const auto& local = features::profiles(&context).local;
    features::Builder builder;
    const auto& oldPool = context.pool;
    features::Members members;
    for (size_t i = 0; i < world.regions.size(); ++i) {
        auto& set = world.regions[i].features;
        members.clear();
        if (set.overflow && set.overflow < oldPool.sets.size())
            members = oldPool.sets[set.overflow];
        const uint32_t mask = clearMask[i];
        if (mask) {
            std::erase_if(members, [&](features::Token token) {
                for (size_t p = 0; p < local.size() && p < 32; ++p)
                    if ((mask & (1u << p)) && local[p].first.key == token)
                        return true;
                return false;
            });
        }
        set.overflow = builder.intern(members);
    }
    auto next = std::make_shared<const features::Context>(
        context.catalog, context.shape, context.seed, std::move(builder.pool));
    world.featureContext = std::move(next);
}

void resolveLocalRelief(World& world, Occupancy& occupancy,
                        std::vector<uint16_t>& localRadii,
                        std::vector<uint8_t>& claimedRegions,
                        const std::function<bool()>& shouldCancel) {
    auto context = world.featureContext;
    if (!context || !context->catalog->landforms) return;
    const auto& local = features::profiles(context.get()).local;
    if (local.empty()) return;
    const SurfaceTopology topology = world.topology();
    const double atlasW = double(world.width) * RegionSize;
    const double atlasH = double(world.height) * RegionSize;
    std::vector<uint32_t> clearMask(world.regions.size(), 0);
    localRadii.assign(world.regions.size(), 0);
    bool changed = false;
    bool anyAccepted = false;
    for (size_t i = 0; i < world.regions.size(); ++i) {
        if ((i & 255) == 0 && shouldCancel && shouldCancel()) return;
        Region& region = world.regions[i];
        for (size_t p = 0; p < local.size() && p < 32; ++p) {
            const auto& [ref, profile] = local[p];
            if (!context->pool.contains(region.features, ref)) continue;
            double radius = 0;
            for (const auto& layer : profile.layers)
                radius = std::max(radius, layer.radius);
            if (!(radius > 0)) continue;
            const double cx = (double(region.coord.x) + .5) * RegionSize;
            const double cz = (double(region.coord.y) + .5) * RegionSize;
            auto pieces = discPieces(topology, atlasW, atlasH, cx, cz,
                                     std::min(56.0, radius));
            if (localRadii[i] || claimedRegions[i] ||
                occupancy.conflicts(pieces)) {
                clearMask[i] |= (1u << p);
                changed = true;
            } else {
                localRadii[i] = uint16_t(std::ceil(std::min(56.0, radius)));
                claimedRegions[i] = 1;
                anyAccepted = true;
            }
        }
    }
    if (changed) rebuildAfterLocalRemoval(world, *context, clearMask);
    if (!anyAccepted) localRadii.clear();
}
}  // namespace

void enforceLandformExclusion(World& world,
                              const std::function<bool()>& shouldCancel) {
    const int w = world.width, h = world.height;
    if (w <= 0 || h <= 0 || world.regions.size() != size_t(w) * size_t(h) ||
        world.generatorVersion < WorldMeta::LandformExclusionVersion)
        return;
    const SurfaceTopology topology = world.topology();
    const double atlasW = double(w) * RegionSize;
    const double atlasH = double(h) * RegionSize;
    const uint32_t seed = uint32_t(world.genSettings.feature_seed);
    const bool sphere = world.isSphere();

    std::vector<Claim> claims;
    gatherClusters(world, topology, atlasW, atlasH, seed,
                   ClusterFamily::Badlands, FeatureMask::BADLANDS,
                   int(Priority::Badlands), sphere, claims);
    gatherClusters(world, topology, atlasW, atlasH, seed,
                   ClusterFamily::SaltFlats, FeatureMask::SALT_FLATS,
                   int(Priority::SaltFlats), sphere, claims);
    gatherLandmarks(world, topology, atlasW, atlasH, seed, claims);
    gatherRavines(world, topology, seed, sphere, claims);
    gatherCliffs(world, claims);

    std::ranges::sort(claims, [](const Claim& a, const Claim& b) {
        return std::tie(a.priority, a.key) < std::tie(b.priority, b.key);
    });

    Occupancy occupancy(world);
    std::vector<uint8_t> claimedRegions(world.regions.size(), 0);
    std::vector<uint16_t> localRadii;
    const auto process = [&](Claim& claim) {
        bool conflict = occupancy.conflicts(claim.pieces) ||
                        localDiscsConflict(claim.pieces, localRadii,
                                           world.width, world.height);
        if (!conflict)
            for (size_t region : claim.regions)
                if (region < claimedRegions.size() && claimedRegions[region]) {
                    conflict = true;
                    break;
                }
        if (conflict) {
            removeClaim(world, claim);
            return;
        }
        for (size_t region : claim.regions)
            if (region < claimedRegions.size()) claimedRegions[region] = 1;
        occupancy.insert(std::move(claim.pieces));
    };
    size_t i = 0;
    for (; i < claims.size() && claims[i].priority < int(Priority::Oasis);
         ++i) {
        if ((i & 63) == 0 && shouldCancel && shouldCancel()) return;
        process(claims[i]);
    }
    resolveLocalRelief(world, occupancy, localRadii, claimedRegions,
                       shouldCancel);
    if (shouldCancel && shouldCancel()) return;
    for (; i < claims.size(); ++i) {
        if ((i & 63) == 0 && shouldCancel && shouldCancel()) return;
        process(claims[i]);
    }
}

}  // namespace landforms
