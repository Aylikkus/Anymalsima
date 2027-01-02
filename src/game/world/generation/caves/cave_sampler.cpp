#include "world/generation/caves/cave_sampler.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "generation/noise_3d.hpp"
#include "world/generation/features/context.hpp"
#include "world/generation/terrain_sampler.hpp"

namespace caves {
namespace {

constexpr double Pi = 3.14159265358979323846;
constexpr double TwoPi = 2.0 * Pi;
constexpr uint64_t MixIncrement = 0x9e3779b97f4a7c15ULL;

uint64_t mix64(uint64_t value) {
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}

double unitHash(uint64_t seed, uint64_t a, uint64_t b = 0, uint64_t c = 0,
                uint64_t d = 0) {
    uint64_t h = mix64(seed + MixIncrement);
    h = mix64(h ^ (a + 0x9e3779b97f4a7c15ULL));
    h = mix64(h ^ (b + 0x3c6ef372fe94f82bULL));
    h = mix64(h ^ (c + 0xdaa66d2c7ddef4a1ULL));
    h = mix64(h ^ (d + 0x78dde6e4b7d10997ULL));
    return double(h >> 11) * 0x1.0p-53;
}

double lerp(double a, double b, double t) { return a + (b - a) * t; }

bool blockedColumn(const CaveColumn& column) {
    return column.protectedSite || column.lava || column.vent;
}

int64_t floorMod(int64_t value, int64_t period) {
    const int64_t remainder = value % period;
    return remainder < 0 ? remainder + period : remainder;
}

double fade(double t) { return t * t * t * (t * (t * 6 - 15) + 10); }

// Three-dimensional value noise matching the world shape. Torus noise wraps
// exactly over the topology periods; sphere noise is evaluated from the shared
// unit direction and Y, so walls stay continuous across wraps and poles.
class CaveNoise {
   public:
    CaveNoise(const SurfaceTopology& topology, uint32_t seed)
        : topology_(topology), noise_(seed), seed_(seed) {}

    double value(double x, double y, double z, double scale) const {
        if (!(scale > 0)) return .5;
        if (topology_.isSphere()) return sphereValue(x, y, z, scale);
        return torusValue(x, y, z, scale);
    }

   private:
    struct Axis {
        double cell = 1;
        int64_t cells = 0;
    };

    static Axis makeAxis(int period, double scale) {
        if (period <= 0) return {scale, 0};
        const int64_t cells =
            std::max<int64_t>(1, std::llround(double(period) / scale));
        return {double(period) / double(cells), cells};
    }

    static int64_t wrapIndex(int64_t index, int64_t cells) {
        return cells > 0 ? floorMod(index, cells) : index;
    }

    double lattice(int64_t x, int64_t y, int64_t z) const {
        uint64_t h = mix64(seed_ + MixIncrement);
        h = mix64(h ^ (uint64_t(uint32_t(x)) + 0x9e3779b97f4a7c15ULL));
        h = mix64(h ^ (uint64_t(uint32_t(y)) + 0x3c6ef372fe94f82bULL));
        h = mix64(h ^ (uint64_t(uint32_t(z)) + 0xdaa66d2c7ddef4a1ULL));
        return double(h >> 11) * 0x1.0p-53;
    }

    double torusValue(double x, double y, double z, double scale) const {
        const Axis ax = makeAxis(topology_.tilesX(), scale);
        const Axis az =
            makeAxis(topology_.wrapsZ() ? topology_.tilesZ() : 0, scale);
        const double ux = x / ax.cell;
        const double uy = y / scale;
        const double uz = z / az.cell;
        const int64_t gx = int64_t(std::floor(ux));
        const int64_t gy = int64_t(std::floor(uy));
        const int64_t gz = int64_t(std::floor(uz));
        const double tx = fade(ux - double(gx));
        const double ty = fade(uy - double(gy));
        const double tz = fade(uz - double(gz));
        const int64_t x0 = wrapIndex(gx, ax.cells);
        const int64_t x1 = wrapIndex(gx + 1, ax.cells);
        const int64_t z0 = wrapIndex(gz, az.cells);
        const int64_t z1 = wrapIndex(gz + 1, az.cells);
        const double c000 = lattice(x0, gy, z0);
        const double c100 = lattice(x1, gy, z0);
        const double c010 = lattice(x0, gy + 1, z0);
        const double c110 = lattice(x1, gy + 1, z0);
        const double c001 = lattice(x0, gy, z1);
        const double c101 = lattice(x1, gy, z1);
        const double c011 = lattice(x0, gy + 1, z1);
        const double c111 = lattice(x1, gy + 1, z1);
        const double lower =
            lerp(lerp(c000, c100, tx), lerp(c010, c110, tx), ty);
        const double upper =
            lerp(lerp(c001, c101, tx), lerp(c011, c111, tx), ty);
        return lerp(lower, upper, tz);
    }

    double sphereValue(double x, double y, double z, double scale) const {
        const int n = topology_.tilesX();
        if (n <= 0) return .5;
        const auto direction = topology_.directionAt(x, z);
        const double frequency = double(n) / (TwoPi * scale);
        const double px =
            direction.x * frequency + direction.y * frequency * .37;
        const double pz =
            direction.z * frequency - direction.y * frequency * .61;
        const double py = y / scale + direction.y * frequency * .83;
        return noise_.value(px, py, pz);
    }

    SurfaceTopology topology_{};
    generation::Noise3D noise_{};
    uint32_t seed_ = 0;
};

double wallNoise(const CaveNoise& noise, double x, double y, double z) {
    const double broad = noise.value(x, y, z, tuning::WallNoiseScale);
    const double detail = noise.value(x, y, z, tuning::WallDetailScale);
    return std::clamp(.72 * broad + .28 * detail, 0.0, 1.0);
}

struct PathVertex {
    double x = 0;
    double z = 0;
    double floor = 0;
    double halfWidth = 1;
    int baseHeight = tuning::PassageHeight;
};

struct PathInput {
    double startX = 0;
    double startZ = 0;
    int startFloor = 0;
    double endX = 0;
    double endZ = 0;
    int endFloor = 0;
    double baseHalfWidth = 1;
    double widthVariation = .14;
    int baseHeight = tuning::PassageHeight;
    uint32_t seed = 0;
    double maxOffset = 44.0;
};

std::vector<PathVertex> buildPath(const PathInput& input) {
    const double dx = input.endX - input.startX;
    const double dz = input.endZ - input.startZ;
    double horizontal = std::hypot(dx, dz);
    double axisX = 0, axisZ = 0;
    if (horizontal > 1e-6) {
        axisX = dx / horizontal;
        axisZ = dz / horizontal;
    } else {
        const double angle = unitHash(input.seed, 0x501, 0x77) * TwoPi;
        axisX = std::cos(angle);
        axisZ = std::sin(angle);
    }
    const double perpX = -axisZ;
    const double perpZ = axisX;
    const double drop = std::abs(double(input.endFloor - input.startFloor));
    const double required =
        std::max(horizontal, drop / tuning::MaxFloorGrade + 3.0);
    const bool coil = horizontal < drop / tuning::MaxFloorGrade;

    const double coilRadius =
        std::min(input.maxOffset, 28.0 + unitHash(input.seed, 0x502) * 16.0);
    const double windingAmplitude =
        std::min(7.5, std::max(1.5, horizontal * .08));
    const int bends = 1 + int(input.seed % 2);
    const double phase = unitHash(input.seed, 0x503) * TwoPi;

    const auto evalCurve = [&](double t, int loops, double& outX,
                               double& outZ) {
        if (!coil) {
            const double envelope = std::sin(Pi * t);
            const double lateral =
                windingAmplitude * std::sin(TwoPi * bends * t) * envelope;
            outX = input.startX + dx * t + perpX * lateral;
            outZ = input.startZ + dz * t + perpZ * lateral;
            return;
        }
        const double envelope = std::sin(Pi * t);
        const double angle = TwoPi * double(loops) * t;
        const double offsetX =
            coilRadius * envelope *
            (perpX * std::cos(angle) + axisX * std::sin(angle));
        const double offsetZ =
            coilRadius * envelope *
            (perpZ * std::cos(angle) + axisZ * std::sin(angle));
        outX = input.startX + dx * t + offsetX;
        outZ = input.startZ + dz * t + offsetZ;
    };

    int loops = 1;
    if (coil) {
        loops = std::max(
            1, int(std::ceil(required / std::max(1.0, 3.2 * coilRadius))));
    }
    const int sampleCount = std::clamp(int(required * 5.0) + 256, 256, 3072);
    std::vector<double> denseX(size_t(sampleCount) + 1);
    std::vector<double> denseZ(size_t(sampleCount) + 1);
    std::vector<double> cumulative(size_t(sampleCount) + 1, 0.0);
    double length = 0;
    for (int attempt = 0; attempt < 32; ++attempt) {
        denseX[0] = input.startX;
        denseZ[0] = input.startZ;
        cumulative[0] = 0;
        length = 0;
        double previousX = input.startX;
        double previousZ = input.startZ;
        for (int i = 1; i <= sampleCount; ++i) {
            const double t = double(i) / double(sampleCount);
            evalCurve(t, loops, denseX[size_t(i)], denseZ[size_t(i)]);
            const double step = std::hypot(denseX[size_t(i)] - previousX,
                                           denseZ[size_t(i)] - previousZ);
            length += step;
            cumulative[size_t(i)] = length;
            previousX = denseX[size_t(i)];
            previousZ = denseZ[size_t(i)];
        }
        denseX[0] = input.startX;
        denseZ[0] = input.startZ;
        denseX[size_t(sampleCount)] = input.endX;
        denseZ[size_t(sampleCount)] = input.endZ;
        if (!coil || length >= required * 1.02) break;
        ++loops;
    }
    if (!(length > 1e-6)) {
        PathVertex vertex;
        vertex.x = input.startX;
        vertex.z = input.startZ;
        vertex.floor = double(input.startFloor);
        vertex.halfWidth = input.baseHalfWidth;
        vertex.baseHeight = input.baseHeight;
        return {vertex, vertex};
    }

    const int vertices = std::max(2, int(std::ceil(length / 1.0)) + 1);
    std::vector<PathVertex> path;
    path.reserve(size_t(vertices));
    size_t cursor = 0;
    for (int i = 0; i < vertices; ++i) {
        const double distance = (i == vertices - 1)
                                    ? length
                                    : length * double(i) / double(vertices - 1);
        while (cursor + 1 < size_t(sampleCount) &&
               cumulative[cursor + 1] < distance)
            ++cursor;
        const double segStart = cumulative[cursor];
        const double segEnd = cumulative[cursor + 1];
        const double t =
            segEnd > segStart
                ? std::clamp((distance - segStart) / (segEnd - segStart), 0.0,
                             1.0)
                : 0.0;
        PathVertex vertex;
        vertex.x = lerp(denseX[cursor], denseX[cursor + 1], t);
        vertex.z = lerp(denseZ[cursor], denseZ[cursor + 1], t);
        vertex.floor = lerp(double(input.startFloor), double(input.endFloor),
                            distance / length);
        const double wobble =
            std::sin(phase + distance * (.14 + .08 * input.widthVariation));
        vertex.halfWidth =
            input.baseHalfWidth * (1.0 + input.widthVariation * wobble);
        vertex.baseHeight = input.baseHeight;
        path.push_back(vertex);
    }
    path.front().x = input.startX;
    path.front().z = input.startZ;
    path.front().floor = double(input.startFloor);
    path.back().x = input.endX;
    path.back().z = input.endZ;
    path.back().floor = double(input.endFloor);
    return path;
}

enum class ShapeType { Chamber, Corridor };

struct Pillar {
    double dx = 0;
    double dz = 0;
    double radius = 0;
};

struct Shelf {
    bool active = false;
    double dirX = 0;
    double dirZ = 0;
    double threshold = 0;
    int y0 = 0;
    int y1 = -1;
};

struct ShapePrimitive {
    uint64_t id = 0;
    ShapeType type = ShapeType::Chamber;
    double anchorX = 0;
    double anchorZ = 0;

    // Chamber (anchor is the chamber centre).
    double radiusX = 0;
    double radiusZ = 0;
    double verticalRadius = 0;
    int centerY = 0;
    std::array<Pillar, 3> pillars{};
    int pillarCount = 0;
    Shelf shelf{};

    // Corridor (path coordinates are in the anchor's canonical signed frame).
    std::vector<PathVertex> path;
    double wallNoiseAmplitude = tuning::WallNoiseAmplitude;
    bool opensRoof = false;
    bool protectFloor = true;

    uint32_t seed = 0;

    // Owner-local bounds, used to reject shapes before rasterizing a chunk.
    double minX = 0;
    double maxX = 0;
    double minZ = 0;
    double maxZ = 0;
    int minY = 0;
    int maxY = -1;
};

struct DeepAnchor {
    double x = 0;
    double z = 0;
    int floorY = 0;
    bool valid = false;
};

struct EntranceInfo {
    int feature = -1;
    features::CaveEntrance profile{features::MouthShape::Steps, 1, 1.75, 4, 10};
    double dx = 0, dz = 0;
    double mouthX = 0;
    double mouthZ = 0;
    int mouthSurfaceY = 0;
    double deepX = 0;
    double deepZ = 0;
    int deepY = 0;
    bool valid = false;
};

struct RawContribution {
    int minY = 0;
    int maxY = -1;
    bool opensRoof = false;
};

struct TerrainCache {
    const CaveSampler* sampler = nullptr;
    std::unordered_map<uint64_t, CaveColumn> values;

    const CaveColumn& at(int64_t x, int64_t z) {
        const TileImage tile = sampler->topology().canonicalTile(x, z);
        const int64_t cx = tile.canonical.x;
        const int64_t cz = tile.canonical.z;
        const uint64_t key = (uint64_t(uint32_t(cx)) << 32) | uint32_t(cz);
        auto found = values.find(key);
        if (found != values.end()) return found->second;
        return values.emplace(key, sampler->terrainAt(cx, cz)).first->second;
    }
};

void subtractForbidden(std::vector<std::pair<int, int>>& fragments, int minY,
                       int maxY) {
    if (maxY < minY) return;
    std::vector<std::pair<int, int>> next;
    next.reserve(fragments.size() + 1);
    for (const auto& [lo, hi] : fragments) {
        if (hi < minY || lo > maxY) {
            next.emplace_back(lo, hi);
            continue;
        }
        if (lo < minY) next.emplace_back(lo, minY - 1);
        if (hi > maxY) next.emplace_back(maxY + 1, hi);
    }
    fragments.swap(next);
}

uint64_t packNodeRegion(int regionX, int regionZ) {
    return (uint64_t(uint32_t(regionX)) << 32) | uint32_t(regionZ);
}

}  // namespace

bool CaveColumnAir::containsAir(int y) const {
    for (int i = 0; i < count; ++i)
        if (intervals[size_t(i)].contains(y)) return true;
    return false;
}

bool CaveColumnAir::overlaps(int y0, int y1) const {
    for (int i = 0; i < count; ++i)
        if (intervals[size_t(i)].minY <= y1 && intervals[size_t(i)].maxY >= y0)
            return true;
    return false;
}

bool CaveColumnAir::supportsFeet(int feetY, int clearance) const {
    if (clearance <= 0) clearance = 1;
    for (int i = 0; i < count; ++i) {
        const auto& interval = intervals[size_t(i)];
        if (interval.minY == feetY && interval.height() >= clearance)
            return true;
    }
    return false;
}

int CaveColumnAir::walkableFloorCount(int clearance) const {
    int floors = 0;
    for (int i = 0; i < count; ++i)
        if (intervals[size_t(i)].height() >= clearance) ++floors;
    return floors;
}

const CaveColumnAir& CaveChunkField::column(int64_t x, int64_t z) const {
    static const CaveColumnAir empty{};
    const int64_t baseX = chunkX_ * WorldWrap::ChunkSize;
    const int64_t baseZ = chunkZ_ * WorldWrap::ChunkSize;
    if (x < baseX || z < baseZ || x >= baseX + WorldWrap::ChunkSize ||
        z >= baseZ + WorldWrap::ChunkSize)
        return empty;
    const size_t lx = size_t(x - baseX);
    const size_t lz = size_t(z - baseZ);
    return columns_[lz * WorldWrap::ChunkSize + lx];
}

struct CaveSampler::Impl {
    explicit Impl(const CavePlanner& source)
        : planner(&source),
          noise(source.topology(), source.seeds().wallNoise),
          shapeSeed(source.seeds().shape) {}

    const CavePlanner* planner = nullptr;
    CaveTerrain exact;
    const features::Catalog* catalog = nullptr;
    CaveNoise noise;
    uint32_t shapeSeed = 0;

    mutable std::mutex mutex;
    mutable std::map<uint64_t,
                     std::shared_ptr<const std::vector<ShapePrimitive>>>
        cache;
    mutable std::deque<uint64_t> cacheOrder;
    static constexpr size_t MaxCachedRegions = 256;

    std::shared_ptr<const std::vector<ShapePrimitive>> shapesFor(
        int64_t rx, int64_t rz) const {
        const uint64_t key = packNodeRegion(int(rx), int(rz));
        {
            std::lock_guard<std::mutex> lock(mutex);
            auto found = cache.find(key);
            if (found != cache.end()) return found->second;
        }
        auto built = std::make_shared<const std::vector<ShapePrimitive>>(
            buildOwnerShapes(int(rx), int(rz)));
        std::lock_guard<std::mutex> lock(mutex);
        auto [it, inserted] = cache.emplace(key, built);
        if (!inserted) return it->second;
        cacheOrder.push_back(key);
        while (cacheOrder.size() > MaxCachedRegions) {
            const uint64_t old = cacheOrder.front();
            cacheOrder.pop_front();
            cache.erase(old);
        }
        return it->second;
    }

    CaveColumn terrainAtCanonical(int64_t x, int64_t z) const {
        const TileImage tile = planner->topology().canonicalTile(x, z);
        const int64_t cx = tile.canonical.x;
        const int64_t cz = tile.canonical.z;
        if (exact) return exact(cx, cz);
        if (!planner->terrain()) return {};
        return planner->terrain()(cx, cz);
    }

    EntranceInfo entranceInfo(const CaveNode& node) const {
        EntranceInfo info;
        if (node.kind != CaveNodeKind::Entrance) return info;
        const int64_t mouthX = int64_t(std::floor(node.x));
        const int64_t mouthZ = int64_t(std::floor(node.z));
        const CaveColumn mouth = terrainAtCanonical(mouthX, mouthZ);
        if (blockedColumn(mouth) || mouth.waterTopY >= 0) return info;
        const int surfaceY = std::clamp(mouth.surfaceY, 0, WORLD_HEIGHT_Y - 1);
        if (surfaceY <= MinCarveY + 20) return info;

        const double originX = double(node.regionX) * WorldWrap::RegionSize;
        const double originZ = double(node.regionZ) * WorldWrap::RegionSize;
        const double centerX = originX + WorldWrap::RegionSize * .5;
        const double centerZ = originZ + WorldWrap::RegionSize * .5;
        double dirX = centerX - node.x;
        double dirZ = centerZ - node.z;
        const double length = std::hypot(dirX, dirZ);
        if (length > 1.0) {
            dirX /= length;
            dirZ /= length;
        } else {
            const double angle = unitHash(node.seed, 0x601) * TwoPi;
            dirX = std::cos(angle);
            dirZ = std::sin(angle);
        }
        if (catalog) {
            // Reject protected banks before advertising the site on the map.
            for (int dz = -tuning::WetBankBuffer; dz <= tuning::WetBankBuffer;
                 ++dz)
                for (int dx = -tuning::WetBankBuffer;
                     dx <= tuning::WetBankBuffer; ++dx) {
                    auto c = terrainAtCanonical(mouthX + dx, mouthZ + dz);
                    if (c.waterTopY >= 0 || blockedColumn(c)) return info;
                }
            int rise = 0, hx = 0, hz = 0;
            for (int dz = -1; dz <= 1; ++dz)
                for (int dx = -1; dx <= 1; ++dx) {
                    if (!dx && !dz) continue;
                    auto c =
                        terrainAtCanonical(mouthX + dx * 9, mouthZ + dz * 9);
                    if (!blockedColumn(c) && c.waterTopY < 0 &&
                        c.surfaceY - surfaceY > rise) {
                        rise = c.surfaceY - surfaceY;
                        hx = dx;
                        hz = dz;
                    }
                }
            int total = 0;
            for (const auto& [id, profile] : catalog->entrances) {
                if (profile.shape == features::MouthShape::Hillside && rise < 3)
                    continue;
                total += profile.weight;
                if (unitHash(node.seed, catalog->references[id].key, 0x606) *
                        total <
                    profile.weight) {
                    info.feature = id;
                    info.profile = profile;
                }
            }
            if (info.feature < 0) return info;
            if (info.profile.shape == features::MouthShape::Hillside) {
                dirX = hx / std::hypot(hx, hz);
                dirZ = hz / std::hypot(hx, hz);
            }
        }
        info.dx = dirX;
        info.dz = dirZ;
        double distance =
            lerp(tuning::EntranceInwardMin, tuning::EntranceInwardMax,
                 unitHash(node.seed, 0x602));
        const double margin = 12.0;
        const double loX = originX + margin;
        const double hiX = originX + WorldWrap::RegionSize - margin;
        const double loZ = originZ + margin;
        const double hiZ = originZ + WorldWrap::RegionSize - margin;
        if (dirX > 1e-6)
            distance = std::min(distance, (hiX - node.x) / dirX);
        else if (dirX < -1e-6)
            distance = std::min(distance, (loX - node.x) / dirX);
        if (dirZ > 1e-6)
            distance = std::min(distance, (hiZ - node.z) / dirZ);
        else if (dirZ < -1e-6)
            distance = std::min(distance, (loZ - node.z) / dirZ);
        distance = std::max(8.0, distance);
        const double deepX = std::clamp(node.x + dirX * distance, loX, hiX);
        const double deepZ = std::clamp(node.z + dirZ * distance, loZ, hiZ);
        const int maxDeep = std::max(MinCarveY + 2, surfaceY - RoofKeep);
        const int deepY = std::clamp(node.centerY, MinCarveY + 2, maxDeep);
        if (surfaceY - deepY < 8) return info;
        info.mouthX = node.x;
        info.mouthZ = node.z;
        info.mouthSurfaceY = surfaceY;
        info.deepX = deepX;
        info.deepZ = deepZ;
        info.deepY = deepY;
        info.valid = true;
        return info;
    }

    DeepAnchor nodeAnchor(const CaveNode& node) const {
        return {node.x, node.z, node.minY, true};
    }

    void addChamberShape(std::vector<ShapePrimitive>& out,
                         const CaveNode& node) const {
        ShapePrimitive shape;
        shape.id = node.id;
        shape.type = ShapeType::Chamber;
        shape.anchorX = node.x;
        shape.anchorZ = node.z;
        shape.radiusX = node.radius;
        shape.radiusZ =
            node.radius * lerp(.65, 1., unitHash(shapeSeed, node.id, 0x700));
        shape.verticalRadius = node.verticalRadius;
        shape.centerY = node.centerY;
        shape.seed = node.seed;

        if (node.kind == CaveNodeKind::Chamber && node.verticalRadius >= 6.5 &&
            node.radius >= 10) {
            shape.pillarCount =
                1 + int(unitHash(shapeSeed, node.id, 0x701) * 2.0);
            for (int i = 0; i < shape.pillarCount; ++i) {
                const double angle =
                    unitHash(shapeSeed, node.id, 0x702 + uint64_t(i)) * TwoPi;
                const double fraction =
                    lerp(.28, .62,
                         unitHash(shapeSeed, node.id, 0x70a + uint64_t(i)));
                shape.pillars[size_t(i)] = {
                    std::cos(angle) * node.radius * fraction,
                    std::sin(angle) * node.radius * fraction,
                    lerp(1.2, std::max(2.4, node.radius * .105),
                         unitHash(shapeSeed, node.id, 0x712 + uint64_t(i)))};
            }
        }
        if (node.kind == CaveNodeKind::Chamber && node.verticalRadius >= 7.5 &&
            unitHash(shapeSeed, node.id, 0x720) < .55) {
            const double angle = unitHash(shapeSeed, node.id, 0x721) * TwoPi;
            shape.shelf.active = true;
            shape.shelf.dirX = std::cos(angle);
            shape.shelf.dirZ = std::sin(angle);
            shape.shelf.threshold = .54 * node.radius;
            const int offset =
                int(unitHash(shapeSeed, node.id, 0x722) * 5.0) - 2;
            shape.shelf.y0 = node.centerY + offset;
            shape.shelf.y1 = shape.shelf.y0 + 1;
        }
        const double outer =
            node.radius * (1.0 + tuning::ChamberNoiseAmplitude * 1.3) + 1.5;
        const double outerV = node.verticalRadius * 1.3 + 2.0;
        shape.minX = node.x - outer;
        shape.maxX = node.x + outer;
        shape.minZ = node.z - outer;
        shape.maxZ = node.z + outer;
        shape.minY = std::max(MinCarveY, node.centerY - int(std::ceil(outerV)));
        shape.maxY = node.centerY + int(std::ceil(outerV));
        out.push_back(std::move(shape));
    }

    void addCorridorShape(std::vector<ShapePrimitive>& out, double anchorX,
                          double anchorZ, std::vector<PathVertex> path,
                          double wallAmplitude, bool opensRoof, uint32_t seed,
                          bool protectFloor = true) const {
        if (path.size() < 2) return;
        ShapePrimitive shape;
        shape.id = mix64(uint64_t(seed) ^ uint64_t(path.size()) ^
                         uint64_t(std::llround(path.front().x * 64.0)));
        shape.type = ShapeType::Corridor;
        shape.anchorX = anchorX;
        shape.anchorZ = anchorZ;
        shape.path = std::move(path);
        shape.wallNoiseAmplitude = wallAmplitude;
        shape.opensRoof = opensRoof;
        shape.protectFloor = protectFloor;
        shape.seed = seed;
        double minX = std::numeric_limits<double>::max();
        double minZ = std::numeric_limits<double>::max();
        double maxX = std::numeric_limits<double>::lowest();
        double maxZ = std::numeric_limits<double>::lowest();
        double minFloor = std::numeric_limits<double>::max();
        double maxFloor = std::numeric_limits<double>::lowest();
        int maxHeight = 0;
        for (const auto& vertex : shape.path) {
            const double margin =
                vertex.halfWidth + tuning::WallNoiseAmplitude + 1.5;
            minX = std::min(minX, vertex.x - margin);
            maxX = std::max(maxX, vertex.x + margin);
            minZ = std::min(minZ, vertex.z - margin);
            maxZ = std::max(maxZ, vertex.z + margin);
            minFloor = std::min(minFloor, vertex.floor);
            maxFloor = std::max(maxFloor, vertex.floor);
            maxHeight = std::max(maxHeight, vertex.baseHeight);
        }
        shape.minX = minX;
        shape.maxX = maxX;
        shape.minZ = minZ;
        shape.maxZ = maxZ;
        shape.minY = std::max(MinCarveY, int(std::floor(minFloor)) - 2);
        shape.maxY = int(std::ceil(maxFloor)) + maxHeight + 2;
        out.push_back(std::move(shape));
    }

    void addEntranceShape(std::vector<ShapePrimitive>& out,
                          const CaveNode& node,
                          const EntranceInfo& info) const {
        PathInput input;
        // Lead in on a straight grade before winding towards the deep
        // anchor. A fissure exposes this entire run to daylight.
        const auto& profile = info.profile;
        const bool crack = profile.shape == features::MouthShape::Fissure;
        const bool hill = profile.shape == features::MouthShape::Hillside;
        const double run = profile.length;
        const int drop = std::min(info.mouthSurfaceY - info.deepY,
                                  int(run * (hill ? .17 : .38)));
        input.startX = info.mouthX + run * info.dx;
        input.startZ = info.mouthZ + run * info.dz;
        input.startFloor = info.mouthSurfaceY - drop;
        std::vector<PathVertex> apron;
        for (int i = 0; i <= profile.length; ++i) {
            const double t = i / run;
            const double kink = crack ? 1.25 * std::sin(3 * Pi * t) : 0;
            apron.push_back(
                {info.mouthX + i * info.dx - kink * info.dz,
                 info.mouthZ + i * info.dz + kink * info.dx,
                 info.mouthSurfaceY - drop * t,
                 lerp(profile.halfWidth, tuning::EntranceHalfWidth, t),
                 crack ? WORLD_HEIGHT_Y : profile.height});
        }
        addCorridorShape(out, info.mouthX, info.mouthZ, std::move(apron),
                         tuning::WallNoiseAmplitude, true, node.seed);
        input.endX = info.deepX;
        input.endZ = info.deepZ;
        input.endFloor = info.deepY;
        input.baseHalfWidth = tuning::EntranceHalfWidth;
        input.widthVariation = .1;
        input.baseHeight = tuning::PassageHeight;
        input.seed = uint32_t(mix64(shapeSeed ^ node.id ^ 0x654e5452ULL));
        input.maxOffset = 44.0;
        auto path = buildPath(input);
        addCorridorShape(out, info.mouthX, info.mouthZ, std::move(path),
                         tuning::WallNoiseAmplitude * .8, true, input.seed);
    }

    void addCorridorBetween(std::vector<ShapePrimitive>& out,
                            const DeepAnchor& from, const DeepAnchor& to,
                            double baseHalfWidth, double variation, int height,
                            double wallAmplitude, uint32_t seed,
                            bool entrance = false) const {
        if (!from.valid || !to.valid) return;
        const PointImage image =
            planner->topology().nearestPointImage(to.x, to.z, from.x, from.z);
        PathInput input;
        input.startX = from.x;
        input.startZ = from.z;
        input.startFloor = from.floorY;
        input.endX = image.x;
        input.endZ = image.z;
        input.endFloor = to.floorY;
        input.baseHalfWidth = baseHalfWidth;
        input.widthVariation = variation;
        input.baseHeight = height;
        input.seed = seed;
        input.maxOffset = 44.0;
        auto path = buildPath(input);
        addCorridorShape(out, from.x, from.z, std::move(path), wallAmplitude,
                         entrance, seed);
    }

    std::vector<ShapePrimitive> buildOwnerShapes(int regionX,
                                                 int regionZ) const {
        std::vector<ShapePrimitive> out;
        if (!planner->validRegion(regionX, regionZ)) return out;
        const CaveRegionPlan ownerPlan = planner->regionPlan(regionX, regionZ);
        if (ownerPlan.empty()) return out;

        std::map<uint64_t, DeepAnchor> ownerAnchors;
        for (const auto& node : ownerPlan.nodes) {
            if (node.kind == CaveNodeKind::Entrance) {
                const auto info = entranceInfo(node);
                if (!info.valid) continue;
                addEntranceShape(out, node, info);
                ownerAnchors.emplace(node.id, DeepAnchor{info.deepX, info.deepZ,
                                                         info.deepY, true});
            } else {
                addChamberShape(out, node);
                ownerAnchors.emplace(node.id, nodeAnchor(node));
            }
        }

        // Only admitted mouths participate in local links.
        struct LocalNode {
            const CaveNode* node = nullptr;
            DeepAnchor anchor{};
        };
        std::vector<LocalNode> local;
        for (const auto& node : ownerPlan.nodes) {
            const auto found = ownerAnchors.find(node.id);
            if (found == ownerAnchors.end() || !found->second.valid) continue;
            local.push_back({&node, found->second});
        }
        const auto addEdge = [&](size_t a, size_t b) {
            if (a == b) return;
            if (a > b) std::swap(a, b);
            const LocalNode& first = local[a];
            const LocalNode& second = local[b];
            const uint64_t pairKey =
                first.node->id ^ mix64(second.node->id + shapeSeed);
            const double u =
                unitHash(shapeSeed, first.node->id, second.node->id, 0x730);
            const double halfWidth = lerp(tuning::PassageHalfWidthMin,
                                          tuning::PassageHalfWidthMax, u) *
                                     lerp(.85, 1.0, u);
            const double wallAmp =
                first.node->kind == CaveNodeKind::Entrance ||
                        second.node->kind == CaveNodeKind::Entrance
                    ? tuning::WallNoiseAmplitude * .8
                    : tuning::WallNoiseAmplitude;
            addCorridorBetween(out, first.anchor, second.anchor, halfWidth, .15,
                               tuning::PassageHeight, wallAmp,
                               uint32_t(mix64(pairKey ^ 0x4c494e4bULL)), false);
        };
        // Minimum spanning tree over the actual floors. Prefer long,
        // gradual traverses over coils between vertically adjacent halls.
        std::vector<bool> joined(local.size());
        if (!local.empty()) joined[0] = true;
        for (size_t k = 1; k < local.size(); ++k) {
            double best = std::numeric_limits<double>::max();
            size_t a = 0, b = 0;
            for (size_t i = 0; i < local.size(); ++i)
                if (joined[i])
                    for (size_t j = 0; j < local.size(); ++j)
                        if (!joined[j]) {
                            const auto& p = local[i].anchor;
                            const auto& q = local[j].anchor;
                            const double run = std::hypot(p.x - q.x, p.z - q.z);
                            const double required =
                                std::abs(p.floorY - q.floorY) /
                                tuning::MaxFloorGrade;
                            const double cost =
                                run + 1.6 * std::max(0., required - run);
                            if (cost < best) {
                                best = cost;
                                a = i;
                                b = j;
                            }
                        }
            joined[b] = true;
            addEdge(a, b);
        }

        // Dead-end spurs grow from some junctions and chambers into rock.
        for (const auto& node : ownerPlan.nodes) {
            if (node.kind == CaveNodeKind::Entrance) continue;
            if (unitHash(shapeSeed, node.id, 0x740) >= tuning::BranchChance)
                continue;
            const auto found = ownerAnchors.find(node.id);
            if (found == ownerAnchors.end() || !found->second.valid) continue;
            const DeepAnchor& start = found->second;
            const double angle = unitHash(shapeSeed, node.id, 0x741) * TwoPi;
            const double length =
                lerp(tuning::BranchLengthMin, tuning::BranchLengthMax,
                     unitHash(shapeSeed, node.id, 0x742));
            const double endX = start.x + std::cos(angle) * length;
            const double endZ = start.z + std::sin(angle) * length;
            const int drop = int(unitHash(shapeSeed, node.id, 0x743) *
                                 std::max(1.0, length * .18));
            PathInput input;
            input.startX = start.x;
            input.startZ = start.z;
            input.startFloor = start.floorY;
            input.endX = endX;
            input.endZ = endZ;
            input.endFloor = start.floorY - drop;
            input.baseHalfWidth =
                lerp(tuning::SpurHalfWidthMin, tuning::SpurHalfWidthMax,
                     unitHash(shapeSeed, node.id, 0x744));
            input.widthVariation = .18;
            input.baseHeight = tuning::SpurHeight;
            input.seed = uint32_t(mix64(shapeSeed ^ node.id ^ 0x53505552ULL));
            input.maxOffset = 14.0;
            auto path = buildPath(input);
            addCorridorShape(out, start.x, start.z, std::move(path),
                             tuning::WallNoiseAmplitude * .75, false,
                             input.seed, false);
        }

        // Cross-region trunks link interior nodes. Mouths join locally.
        std::map<uint64_t, CaveRegionPlan> plans;
        const auto planAt = [&](int rx, int rz) -> const CaveRegionPlan& {
            const uint64_t key = packNodeRegion(rx, rz);
            auto found = plans.find(key);
            if (found != plans.end()) return found->second;
            return plans.emplace(key, planner->regionPlan(rx, rz))
                .first->second;
        };
        plans.emplace(packNodeRegion(regionX, regionZ), ownerPlan);
        const auto anchorForId = [&](uint64_t id) -> DeepAnchor {
            const int rx = int((id >> 36) & 0xffff);
            const int rz = int((id >> 20) & 0xffff);
            const CaveRegionPlan& plan = planAt(rx, rz);
            for (const auto& node : plan.nodes)
                if (node.id == id) return nodeAnchor(node);
            return {};
        };

        for (const auto& connection :
             planner->connectionsOwnedBy(regionX, regionZ)) {
            const DeepAnchor from = anchorForId(connection.fromId);
            const DeepAnchor to = anchorForId(connection.toId);
            if (!from.valid || !to.valid) continue;
            const double halfWidth = connection.radius;
            const int height =
                tuning::PassageHeight +
                (unitHash(shapeSeed, connection.id, 0x751) > .55 ? 1 : 0);
            const uint32_t seed =
                uint32_t(mix64(shapeSeed ^ connection.id ^ 0x434f4e4eULL));
            // Main connection corridor.
            const PointImage image = planner->topology().nearestPointImage(
                to.x, to.z, from.x, from.z);
            PathInput input;
            input.startX = from.x;
            input.startZ = from.z;
            input.startFloor = from.floorY;
            input.endX = image.x;
            input.endZ = image.z;
            input.endFloor = to.floorY;
            input.baseHalfWidth = halfWidth;
            input.widthVariation = .15;
            input.baseHeight = height;
            input.seed = seed;
            input.maxOffset = 44.0;
            auto path = buildPath(input);
            if (path.size() < 2) continue;

            // Occasional branch from the passage, ending in rock.
            if (path.size() > 6 && unitHash(shapeSeed, connection.id, 0x752) <
                                       tuning::BranchChance) {
                const double fraction =
                    lerp(.25, .72, unitHash(shapeSeed, connection.id, 0x753));
                const size_t index =
                    std::clamp(size_t(fraction * double(path.size() - 1)),
                               size_t(1), path.size() - 2);
                const PathVertex& branchStart = path[index];
                const double angle =
                    (unitHash(shapeSeed, connection.id, 0x754) * 2.0 - 1.0) +
                    std::atan2(path[index + 1].z - path[index - 1].z,
                               path[index + 1].x - path[index - 1].x);
                const double branchLength =
                    lerp(tuning::BranchLengthMin, tuning::BranchLengthMax,
                         unitHash(shapeSeed, connection.id, 0x755));
                PathInput branchInput;
                branchInput.startX = branchStart.x;
                branchInput.startZ = branchStart.z;
                branchInput.startFloor = int(std::lround(branchStart.floor));
                branchInput.endX =
                    branchStart.x + std::cos(angle) * branchLength;
                branchInput.endZ =
                    branchStart.z + std::sin(angle) * branchLength;
                branchInput.endFloor =
                    branchInput.startFloor -
                    int(unitHash(shapeSeed, connection.id, 0x756) *
                        std::max(1.0, branchLength * .18));
                branchInput.baseHalfWidth =
                    lerp(tuning::SpurHalfWidthMin, tuning::SpurHalfWidthMax,
                         unitHash(shapeSeed, connection.id, 0x757));
                branchInput.widthVariation = .18;
                branchInput.baseHeight = tuning::SpurHeight;
                branchInput.seed =
                    uint32_t(mix64(shapeSeed ^ connection.id ^ 0x4252414eULL));
                branchInput.maxOffset = 14.0;
                auto branch = buildPath(branchInput);
                addCorridorShape(out, from.x, from.z, std::move(branch),
                                 tuning::WallNoiseAmplitude * .75, false,
                                 branchInput.seed, false);
            }
            addCorridorShape(out, from.x, from.z, std::move(path),
                             tuning::WallNoiseAmplitude, false, seed);
        }

        return out;
    }

    void rasterizeChunk(const CaveSampler& sampler, int64_t chunkX,
                        int64_t chunkZ, CaveChunkField& field) const {
        const int baseX = int(chunkX) * WorldWrap::ChunkSize;
        const int baseZ = int(chunkZ) * WorldWrap::ChunkSize;
        const double focusX = double(baseX) + WorldWrap::ChunkSize * .5;
        const double focusZ = double(baseZ) + WorldWrap::ChunkSize * .5;
        constexpr size_t ColumnCount =
            WorldWrap::ChunkSize * WorldWrap::ChunkSize;
        std::array<std::vector<RawContribution>, ColumnCount> raw;
        std::array<std::vector<int>, ColumnCount> protectedFloors;

        const int regionX = int(chunkX) / CHUNKS_PER_REGION;
        const int regionZ = int(chunkZ) / CHUNKS_PER_REGION;
        std::vector<std::pair<int, int>> owners;
        for (int dz = -tuning::OwnerSearchRegionRadius;
             dz <= tuning::OwnerSearchRegionRadius; ++dz)
            for (int dx = -tuning::OwnerSearchRegionRadius;
                 dx <= tuning::OwnerSearchRegionRadius; ++dx) {
                const RegionImage region = planner->topology().canonicalRegion(
                    int64_t(regionX) + dx, int64_t(regionZ) + dz);
                if (!planner->validRegion(region.canonicalX, region.canonicalZ))
                    continue;
                owners.emplace_back(region.canonicalX, region.canonicalZ);
            }
        std::sort(owners.begin(), owners.end());
        owners.erase(std::unique(owners.begin(), owners.end()), owners.end());

        for (const auto& [rx, rz] : owners) {
            auto shapes = shapesFor(rx, rz);
            for (const auto& shape : *shapes) {
                const PointImage anchor = planner->topology().nearestPointImage(
                    shape.anchorX, shape.anchorZ, focusX, focusZ);
                const bool rotate = anchor.turn == SurfaceTurn::Rotate180;
                const double relMinX = shape.minX - shape.anchorX;
                const double relMaxX = shape.maxX - shape.anchorX;
                const double relMinZ = shape.minZ - shape.anchorZ;
                const double relMaxZ = shape.maxZ - shape.anchorZ;
                const double tMinX = anchor.x + (rotate ? -relMaxX : relMinX);
                const double tMaxX = anchor.x + (rotate ? -relMinX : relMaxX);
                const double tMinZ = anchor.z + (rotate ? -relMaxZ : relMinZ);
                const double tMaxZ = anchor.z + (rotate ? -relMinZ : relMaxZ);
                if (tMaxX < baseX || tMinX > baseX + WorldWrap::ChunkSize ||
                    tMaxZ < baseZ || tMinZ > baseZ + WorldWrap::ChunkSize)
                    continue;
                if (shape.maxY < MinCarveY || shape.minY > WORLD_HEIGHT_Y - 1)
                    continue;

                if (shape.type == ShapeType::Chamber) {
                    const double cx = anchor.x;
                    const double cz = anchor.z;
                    const double outer =
                        std::max(shape.radiusX, shape.radiusZ) *
                            (1.0 + tuning::ChamberNoiseAmplitude * 1.6) +
                        1.5;
                    const int x0 = std::max(baseX, int(std::floor(cx - outer)));
                    const int x1 = std::min(baseX + WorldWrap::ChunkSize - 1,
                                            int(std::ceil(cx + outer)));
                    const int z0 = std::max(baseZ, int(std::floor(cz - outer)));
                    const int z1 = std::min(baseZ + WorldWrap::ChunkSize - 1,
                                            int(std::ceil(cz + outer)));
                    for (int z = z0; z <= z1; ++z) {
                        for (int x = x0; x <= x1; ++x) {
                            const double wx = double(x) + .5;
                            const double wz = double(z) + .5;
                            double localX = wx - cx;
                            double localZ = wz - cz;
                            if (rotate) {
                                localX = -localX;
                                localZ = -localZ;
                            }
                            const double norm = std::sqrt(
                                (localX * localX) /
                                    std::max(1e-6,
                                             shape.radiusX * shape.radiusX) +
                                (localZ * localZ) /
                                    std::max(1e-6,
                                             shape.radiusZ * shape.radiusZ));
                            const double n =
                                wallNoise(noise, wx, shape.centerY, wz);
                            const double rough =
                                1.0 +
                                tuning::ChamberNoiseAmplitude * (n - .5) * 2.0;
                            if (norm > std::max(.1, rough)) continue;
                            double vertical =
                                shape.verticalRadius *
                                std::sqrt(std::max(
                                    0.0,
                                    1.0 - (norm / rough) * (norm / rough)));
                            if (vertical < .5) continue;
                            const double vnoise =
                                wallNoise(noise, wx, shape.centerY + 5.0, wz);
                            vertical *= .86 + .28 * vnoise;
                            if (vertical < .5) continue;
                            // Broad building ground, terraced towards the
                            // walls.
                            const double rim =
                                std::clamp((norm / rough - .55) / .45, 0., 1.);
                            int lo =
                                shape.centerY -
                                int(std::ceil(shape.verticalRadius)) +
                                int(std::round(rim * rim *
                                                   shape.verticalRadius * .72 +
                                               norm * (n - .5) * 5));
                            int hi =
                                int(std::llround(shape.centerY + vertical));
                            if (hi < lo) continue;
                            bool pillar = false;
                            for (int i = 0; i < shape.pillarCount; ++i) {
                                const Pillar& p = shape.pillars[size_t(i)];
                                if (std::hypot(localX - p.dx, localZ - p.dz) <=
                                    p.radius) {
                                    pillar = true;
                                    break;
                                }
                            }
                            if (pillar) continue;
                            auto& target =
                                raw[size_t(z - baseZ) * WorldWrap::ChunkSize +
                                    size_t(x - baseX)];
                            bool addedShelf = false;
                            if (shape.shelf.active) {
                                const double along = localX * shape.shelf.dirX +
                                                     localZ * shape.shelf.dirZ;
                                if (along > shape.shelf.threshold &&
                                    shape.shelf.y0 - lo >= 2 &&
                                    hi - shape.shelf.y1 >= 2) {
                                    target.push_back(
                                        {lo, shape.shelf.y0 - 1, false});
                                    target.push_back(
                                        {shape.shelf.y1 + 1, hi, false});
                                    addedShelf = true;
                                }
                            }
                            if (!addedShelf) target.push_back({lo, hi, false});
                        }
                    }
                    continue;
                }

                // Corridor: transform the polyline, then rasterize every
                // segment into the columns whose centres lie inside its wall.
                std::vector<PathVertex> path;
                path.reserve(shape.path.size());
                for (const auto& vertex : shape.path) {
                    const double relX = vertex.x - shape.anchorX;
                    const double relZ = vertex.z - shape.anchorZ;
                    PathVertex transformed = vertex;
                    transformed.x = anchor.x + (rotate ? -relX : relX);
                    transformed.z = anchor.z + (rotate ? -relZ : relZ);
                    path.push_back(transformed);
                }
                for (size_t i = 0; i + 1 < path.size(); ++i) {
                    const PathVertex& a = path[i];
                    const PathVertex& b = path[i + 1];
                    const double maxWidth = std::max(a.halfWidth, b.halfWidth) +
                                            shape.wallNoiseAmplitude + 1.2;
                    const int x0 = std::max(
                        baseX,
                        int(std::floor(std::min(a.x, b.x) - maxWidth - .5)));
                    const int x1 = std::min(
                        baseX + WorldWrap::ChunkSize - 1,
                        int(std::ceil(std::max(a.x, b.x) + maxWidth - .5)));
                    const int z0 = std::max(
                        baseZ,
                        int(std::floor(std::min(a.z, b.z) - maxWidth - .5)));
                    const int z1 = std::min(
                        baseZ + WorldWrap::ChunkSize - 1,
                        int(std::ceil(std::max(a.z, b.z) + maxWidth - .5)));
                    if (x0 > x1 || z0 > z1) continue;
                    const double dx = b.x - a.x;
                    const double dz = b.z - a.z;
                    const double len2 = dx * dx + dz * dz;
                    for (int z = z0; z <= z1; ++z) {
                        for (int x = x0; x <= x1; ++x) {
                            const double wx = double(x) + .5;
                            const double wz = double(z) + .5;
                            const double t =
                                len2 > 1e-9
                                    ? std::clamp(
                                          ((wx - a.x) * dx + (wz - a.z) * dz) /
                                              len2,
                                          0.0, 1.0)
                                    : 0.0;
                            const double closestX = a.x + dx * t;
                            const double closestZ = a.z + dz * t;
                            const double distance =
                                std::hypot(wx - closestX, wz - closestZ);
                            const double baseWidth =
                                lerp(a.halfWidth, b.halfWidth, t);
                            const double floor = lerp(a.floor, b.floor, t);
                            const double n =
                                wallNoise(noise, wx, floor + 2.0, wz);
                            double width =
                                baseWidth +
                                (n - .5) * 2.0 * shape.wallNoiseAmplitude;
                            const double core = std::max(
                                .62, baseWidth - shape.wallNoiseAmplitude);
                            width = std::max(core, width);
                            if (distance > width) continue;
                            const int bottom = int(std::lround(floor));
                            const double ceilingNoise = noise.value(
                                wx, floor + double(a.baseHeight) + 1.0, wz,
                                tuning::WallDetailScale);
                            int height = lerp(a.baseHeight, b.baseHeight, t);
                            if (ceilingNoise > .64)
                                ++height;
                            else if (ceilingNoise < .36)
                                --height;
                            height =
                                std::max(tuning::MinimumHeadroom + 1, height);
                            const int top = bottom + height - 1;
                            const size_t columnIndex =
                                size_t(z - baseZ) * WorldWrap::ChunkSize +
                                size_t(x - baseX);
                            raw[columnIndex].push_back(
                                {bottom, top, shape.opensRoof});
                            if (shape.protectFloor && bottom - 1 >= MinCarveY)
                                protectedFloors[columnIndex].push_back(bottom -
                                                                       1);
                        }
                    }
                }
            }
        }

        finalizeChunk(sampler, chunkX, chunkZ, raw, protectedFloors, field);
    }

    void finalizeChunk(
        const CaveSampler& sampler, int64_t chunkX, int64_t chunkZ,
        const std::array<std::vector<RawContribution>,
                         WorldWrap::ChunkSize * WorldWrap::ChunkSize>& raw,
        const std::array<std::vector<int>,
                         WorldWrap::ChunkSize * WorldWrap::ChunkSize>&
            protectedFloors,
        CaveChunkField& field) const {
        const int baseX = int(chunkX) * WorldWrap::ChunkSize;
        const int baseZ = int(chunkZ) * WorldWrap::ChunkSize;
        TerrainCache terrain;
        terrain.sampler = &sampler;
        field.chunkX_ = chunkX;
        field.chunkZ_ = chunkZ;
        field.empty_ = true;
        field.minY_ = WORLD_HEIGHT_Y;
        field.maxY_ = -1;

        for (int lz = 0; lz < WorldWrap::ChunkSize; ++lz) {
            for (int lx = 0; lx < WorldWrap::ChunkSize; ++lx) {
                const int64_t x = baseX + lx;
                const int64_t z = baseZ + lz;
                const size_t index =
                    size_t(lz) * WorldWrap::ChunkSize + size_t(lx);
                CaveColumnAir& column = field.columns_[index];
                column.count = 0;
                if (raw[index].empty()) continue;
                const CaveColumn& own = terrain.at(x, z);
                const int surfaceY =
                    std::clamp(own.surfaceY, 0, WORLD_HEIGHT_Y - 1);
                if (surfaceY < MinCarveY + 1) continue;

                bool siteBlocked = false;
                std::vector<std::pair<int, int>> forbidden;
                for (int dz = -tuning::WetBankBuffer;
                     dz <= tuning::WetBankBuffer; ++dz) {
                    for (int dx = -tuning::WetBankBuffer;
                         dx <= tuning::WetBankBuffer; ++dx) {
                        const int distance =
                            std::max(std::abs(dx), std::abs(dz));
                        const CaveColumn& sample = terrain.at(x + dx, z + dz);
                        if (distance <= tuning::SiteBuffer &&
                            blockedColumn(sample)) {
                            siteBlocked = true;
                            break;
                        }
                        if (sample.waterTopY >= 0) {
                            const int lo =
                                sample.surfaceY - tuning::WetBuffer + 1;
                            const int hi = sample.waterTopY + tuning::WetBuffer;
                            if (lo <= hi) forbidden.emplace_back(lo, hi);
                        }
                    }
                    if (siteBlocked) break;
                }
                if (siteBlocked) continue;
                if (forbidden.size() > 1) {
                    std::sort(forbidden.begin(), forbidden.end());
                    std::vector<std::pair<int, int>> merged;
                    for (const auto& interval : forbidden) {
                        if (!merged.empty() &&
                            interval.first <= merged.back().second + 1) {
                            merged.back().second =
                                std::max(merged.back().second, interval.second);
                        } else {
                            merged.push_back(interval);
                        }
                    }
                    forbidden.swap(merged);
                }

                std::vector<std::pair<int, int>> air;
                const int roofCap = surfaceY - RoofKeep;
                for (const auto& contribution : raw[index]) {
                    int minY = std::max(contribution.minY, MinCarveY);
                    int maxY = contribution.maxY;
                    if (maxY < MinCarveY) continue;
                    if (contribution.opensRoof && maxY > roofCap) {
                        maxY = std::min(maxY, surfaceY);
                        if (minY <= surfaceY) maxY = surfaceY;
                    } else {
                        maxY = std::min(maxY, roofCap);
                    }
                    if (maxY < minY) continue;
                    if (maxY > WORLD_HEIGHT_Y - 1) maxY = WORLD_HEIGHT_Y - 1;
                    if (minY < MinCarveY) minY = MinCarveY;
                    if (maxY < minY) continue;
                    std::vector<std::pair<int, int>> fragments{{minY, maxY}};
                    for (const auto& [lo, hi] : forbidden) {
                        subtractForbidden(fragments, lo, hi);
                        if (fragments.empty()) break;
                    }
                    air.insert(air.end(), fragments.begin(), fragments.end());
                }
                if (air.empty()) continue;
                if (!protectedFloors[index].empty()) {
                    std::vector<int> floors = protectedFloors[index];
                    std::sort(floors.begin(), floors.end());
                    floors.erase(std::unique(floors.begin(), floors.end()),
                                 floors.end());
                    std::vector<std::pair<int, int>> split;
                    for (const auto& [lo, hi] : air) {
                        std::vector<std::pair<int, int>> pieces{{lo, hi}};
                        for (int floor : floors) {
                            subtractForbidden(pieces, floor, floor);
                            if (pieces.empty()) break;
                        }
                        split.insert(split.end(), pieces.begin(), pieces.end());
                    }
                    air.swap(split);
                }
                if (air.empty()) continue;
                std::sort(air.begin(), air.end());
                std::vector<std::pair<int, int>> merged;
                for (const auto& interval : air) {
                    if (!merged.empty() &&
                        interval.first <= merged.back().second + 1) {
                        merged.back().second =
                            std::max(merged.back().second, interval.second);
                    } else {
                        merged.push_back(interval);
                    }
                }
                while (merged.size() > size_t(MaxCaveColumnIntervals)) {
                    size_t bestGap = 0;
                    int bestDistance = std::numeric_limits<int>::max();
                    for (size_t i = 0; i + 1 < merged.size(); ++i) {
                        const int gap = merged[i + 1].first - merged[i].second;
                        if (gap < bestDistance) {
                            bestDistance = gap;
                            bestGap = i;
                        }
                    }
                    merged[bestGap].second = std::max(
                        merged[bestGap].second, merged[bestGap + 1].second);
                    merged.erase(merged.begin() + ptrdiff_t(bestGap + 1));
                }
                column.count = int(merged.size());
                for (size_t i = 0; i < merged.size(); ++i) {
                    column.intervals[i] = {merged[i].first, merged[i].second};
                    if (!column.intervals[i].valid()) continue;
                    const auto& room = column.intervals[i];
                    if (room.height() >= 5 && room.minY > MinCarveY &&
                        room.maxY <= roofCap &&
                        noise.value(x + .5, room.minY, z + .5, 14.) > .54) {
                        column.soil |= 1u << i;
                    }
                    field.empty_ = false;
                    field.minY_ =
                        std::min(field.minY_, column.intervals[i].minY);
                    field.maxY_ =
                        std::max(field.maxY_, column.intervals[i].maxY);
                }
            }
        }
    }
};

CaveSampler::CaveSampler(const CavePlanner& planner, CaveTerrain exact)
    : impl_(std::make_unique<Impl>(planner)), planner_(planner) {
    impl_->exact = std::move(exact);
}

CaveSampler::~CaveSampler() = default;

CaveColumn CaveSampler::terrainAt(int64_t x, int64_t z) const {
    const TileImage tile = topology().canonicalTile(x, z);
    if (impl_->exact) return impl_->exact(tile.canonical.x, tile.canonical.z);
    if (!planner_.terrain()) return {};
    return planner_.terrain()(tile.canonical.x, tile.canonical.z);
}

CaveChunkField CaveSampler::buildChunk(int64_t chunkX, int64_t chunkZ) const {
    CaveChunkField field;
    const ChunkImage image = topology().canonicalChunk(chunkX, 0, chunkZ);
    const int64_t cx = image.canonical.x;
    const int64_t cz = image.canonical.z;
    if (cx < 0 || cz < 0 || cx >= topology().chunksX() ||
        cz >= topology().chunksZ())
        return field;
    impl_->rasterizeChunk(*this, cx, cz, field);
    return field;
}

CaveColumnAir CaveSampler::column(int64_t x, int64_t z) const {
    const TileImage tile = topology().canonicalTile(x, z);
    const int64_t cx = tile.canonical.x;
    const int64_t cz = tile.canonical.z;
    const int64_t width =
        topology().tilesX() > 0
            ? topology().tilesX()
            : int64_t(planner_.widthRegions()) * WorldWrap::RegionSize;
    const int64_t depth =
        topology().tilesZ() > 0
            ? topology().tilesZ()
            : int64_t(planner_.heightRegions()) * WorldWrap::RegionSize;
    if (cx < 0 || cz < 0 || cx >= width || cz >= depth) return {};
    const int64_t chunkX = cx / WorldWrap::ChunkSize;
    const int64_t chunkZ = cz / WorldWrap::ChunkSize;
    CaveChunkField field = buildChunk(chunkX, chunkZ);
    return field.column(cx, cz);
}

}  // namespace caves

namespace caves {
struct Fields::State {
    struct EntrancePoint {
        double x, z;
    };
    CavePlanner plan;
    CaveSampler sampler;
    mutable std::mutex mutex;
    mutable std::unordered_map<uint64_t, std::shared_ptr<const CaveChunkField>>
        fields;
    mutable std::deque<uint64_t> order;
    mutable std::mutex entranceMutex;
    mutable std::unordered_map<uint64_t, std::vector<EntrancePoint>>
        entranceRegions;
    mutable std::deque<uint64_t> entranceOrder;

    explicit State(const World& world)
        : plan(CavePlanner::forWorld(world)),
          sampler(plan, [&world](int64_t x, int64_t z) {
              // Shape construction samples isolated mouths. Finalization
              // makes many adjacent probes, so keep one bounded halo per
              // worker. Drop its world references at the end of a build.
              const Vec2u region{unsigned(x / WorldWrap::RegionSize),
                                 unsigned(z / WorldWrap::RegionSize)};
              if (!probe || probe->data.center != region)
                  probe = std::make_unique<Probe>(world, region);
              auto& terrain = probe->terrain;
              const int y = terrain.floorSurface(x, z);
              const auto water = terrain.water(x, z, y);
              const auto volcano = terrain.volcanoAt(x, z);
              return CaveColumn{
                  y, water.wet() ? water.topTile() : -1,
                  terrain.cliff(x, z).present || terrain.glacierAt(x, z),
                  volcano.lavaTopY >= 0, volcano.vent};
          }) {
        if (world.featureContext)
            sampler.impl_->catalog = world.featureContext->catalog.get();
    }
    struct Probe {
        TerrainNeighborhood data;
        TerrainSampler terrain;
        Probe(const World& world, Vec2u center)
            : data(TerrainNeighborhood::baseCapture(world, center)),
              terrain(data, true) {}
    };
    static inline thread_local std::unique_ptr<Probe> probe;

    std::vector<EntrancePoint> entrances(int rx, int rz) const {
        const auto image = plan.topology().canonicalRegion(rx, rz);
        const uint64_t key = uint64_t(unsigned(image.canonicalX)) << 32 |
                             unsigned(image.canonicalZ);
        {
            std::lock_guard lock(entranceMutex);
            if (auto it = entranceRegions.find(key);
                it != entranceRegions.end())
                return it->second;
        }
        std::vector<EntrancePoint> points;
        for (const auto& node :
             plan.regionPlan(image.canonicalX, image.canonicalZ).nodes)
            if (node.kind == CaveNodeKind::Entrance)
                points.push_back({node.x, node.z});
        std::lock_guard lock(entranceMutex);
        auto [it, added] = entranceRegions.emplace(key, std::move(points));
        if (added) {
            entranceOrder.push_back(key);
            while (entranceOrder.size() > 512) {
                entranceRegions.erase(entranceOrder.front());
                entranceOrder.pop_front();
            }
        }
        return it->second;
    }
};

Fields::Fields(const World& world) : state(std::make_unique<State>(world)) {}
Fields::~Fields() = default;
int Fields::entranceFeature(const CaveNode& node) const {
    const auto info = state->sampler.impl_->entranceInfo(node);
    State::probe.reset();
    return info.valid ? info.feature : -1;
}
const CavePlanner& Fields::planner() const { return state->plan; }
std::shared_ptr<const CaveChunkField> Fields::chunk(int x, int z) const {
    const auto key = uint64_t(unsigned(x)) << 32 | unsigned(z);
    {
        std::lock_guard lock(state->mutex);
        if (auto it = state->fields.find(key); it != state->fields.end())
            return it->second;
    }
    struct Reset {
        ~Reset() { State::probe.reset(); }
    } reset;
    auto value =
        std::make_shared<const CaveChunkField>(state->sampler.buildChunk(x, z));
    std::lock_guard lock(state->mutex);
    auto [it, added] = state->fields.emplace(key, value);
    if (added) {
        state->order.push_back(key);
        if (state->order.size() > 1024) {
            state->fields.erase(state->order.front());
            state->order.pop_front();
        }
    }
    return it->second;
}
CaveColumnAir Fields::column(int x, int z) const {
    const auto p = state->plan.topology().canonicalTile(x, z).canonical;
    return chunk(p.x / WorldWrap::ChunkSize, p.z / WorldWrap::ChunkSize)
        ->column(p.x, p.z);
}
bool Fields::entrance(int x, int z, int surface) const {
    if (surface < MinCarveY || surface >= WORLD_HEIGHT_Y) return false;
    const auto& topology = state->plan.topology();
    const auto p = topology.canonicalTile(x, z).canonical;
    const int rx = int(p.x / WorldWrap::RegionSize);
    const int rz = int(p.z / WorldWrap::RegionSize);
    constexpr double reach = tuning::EntranceInwardMax + 44.0 + 4.0;
    bool near = false;
    for (int dz = -1; dz <= 1 && !near; ++dz)
        for (int dx = -1; dx <= 1 && !near; ++dx)
            for (const auto& entry : state->entrances(rx + dx, rz + dz)) {
                const auto image = topology.nearestPointImage(
                    entry.x, entry.z, double(p.x), double(p.z));
                if (std::hypot(image.x - double(p.x), image.z - double(p.z)) <=
                    reach) {
                    near = true;
                    break;
                }
            }
    if (!near) return false;
    return chunk(p.x / WorldWrap::ChunkSize, p.z / WorldWrap::ChunkSize)
        ->column(p.x, p.z)
        .containsAir(surface);
}
}  // namespace caves
