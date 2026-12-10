#include "world/topology/surface_topology.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <tuple>

namespace {

constexpr double Pi = 3.14159265358979323846;
constexpr double TwoPi = 2.0 * Pi;

int64_t floorDiv(int64_t value, int64_t period) {
    int64_t quotient = value / period;
    const int64_t remainder = value % period;
    if (remainder != 0 && ((remainder < 0) != (period < 0))) --quotient;
    return quotient;
}

int64_t floorMod(int64_t value, int64_t period) {
    const int64_t remainder = value % period;
    return remainder < 0 ? remainder + period : remainder;
}

int64_t floorDivDouble(double value, double period) {
    return int64_t(std::floor(value / period));
}

struct CanonicalPair {
    int64_t x = 0;
    int64_t z = 0;
    SurfaceTurn turn = SurfaceTurn::Identity;
};

// Exact integer rule shared by tiles, chunks and regions.
CanonicalPair canonicalPair(int64_t x, int64_t z, int64_t period) {
    const int64_t blockX = floorDiv(x, period);
    const int64_t blockZ = floorDiv(z, period);
    const int64_t localX = x - blockX * period;
    const int64_t localZ = z - blockZ * period;
    if (floorMod(blockX + blockZ, 2) == 0)
        return {localX, localZ, SurfaceTurn::Identity};
    return {period - 1 - localX, period - 1 - localZ, SurfaceTurn::Rotate180};
}

int turnOrder(SurfaceTurn turn) {
    return turn == SurfaceTurn::Identity ? 0 : 1;
}

}  // namespace

UnwrappedSurfacePoint SurfaceTransform::point(double x, double z) const {
    const bool rotate = turn == SurfaceTurn::Rotate180;
    return {double(translateX) + (rotate ? -x : x),
            double(translateZ) + (rotate ? -z : z)};
}

UnwrappedVector SurfaceTransform::vector(double dx, double dz) const {
    const bool rotate = turn == SurfaceTurn::Rotate180;
    return {rotate ? -dx : dx, rotate ? -dz : dz};
}

TilePos SurfaceTransform::latticePoint(const TilePos& point) const {
    const bool rotate = turn == SurfaceTurn::Rotate180;
    return {int((rotate ? -int64_t(point.x) : int64_t(point.x)) + translateX),
            point.y,
            int((rotate ? -int64_t(point.z) : int64_t(point.z)) + translateZ)};
}

SurfaceTransform SurfaceTransform::inverse() const {
    const bool rotate = turn == SurfaceTurn::Rotate180;
    const int64_t x = rotate ? -translateX : translateX;
    const int64_t z = rotate ? -translateZ : translateZ;
    return {-x, -z, turn};
}

SurfaceTransform SurfaceTransform::compose(const SurfaceTransform& inner,
                                           const SurfaceTransform& outer) {
    const bool outerRotates = outer.turn == SurfaceTurn::Rotate180;
    const int64_t x = outerRotates ? -inner.translateX : inner.translateX;
    const int64_t z = outerRotates ? -inner.translateZ : inner.translateZ;
    return {x + outer.translateX, z + outer.translateZ,
            inner.turn == outer.turn ? SurfaceTurn::Identity
                                     : SurfaceTurn::Rotate180};
}

SurfaceTransform TileImage::transform() const {
    const bool rotate = turn == SurfaceTurn::Rotate180;
    return {int64_t(unwrapped.x) + (rotate ? 1 : 0),
            int64_t(unwrapped.z) + (rotate ? 1 : 0), turn};
}

SurfaceTransform ChunkImage::transform() const {
    constexpr int64_t Size = WorldWrap::ChunkSize;
    const bool rotate = turn == SurfaceTurn::Rotate180;
    return {int64_t(unwrapped.x) * Size + (rotate ? Size : 0),
            int64_t(unwrapped.z) * Size + (rotate ? Size : 0), turn};
}

SurfaceTopology SurfaceTopology::forTorus(const WorldWrap& wrap) {
    SurfaceTopology topology;
    topology.shape_ = WorldShape::Torus;
    topology.projectionVersion_ = 0;
    topology.wrap_ = wrap;
    topology.widthRegions_ = wrap.regions();
    topology.heightRegions_ = wrap.regionsZ();
    return topology;
}

SurfaceTopology SurfaceTopology::forSphere(int atlasTiles) {
    SurfaceTopology topology;
    topology.shape_ = WorldShape::SphereOctahedral;
    topology.projectionVersion_ = sphere_octahedral::ProjectionVersion;
    if (atlasTiles <= 0 || atlasTiles % WorldWrap::ChunkSize != 0)
        return topology;
    topology.wrap_ = WorldWrap{atlasTiles, atlasTiles};
    if (atlasTiles % WorldWrap::RegionSize == 0) {
        topology.widthRegions_ = atlasTiles / WorldWrap::RegionSize;
        topology.heightRegions_ = topology.widthRegions_;
    }
    return topology;
}

SurfaceTopology SurfaceTopology::fromWorld(WorldShape shape,
                                           int projectionVersion,
                                           int widthRegions, int heightRegions,
                                           int generatorVersion) {
    if (shape == WorldShape::SphereOctahedral) {
        const int width = std::max(widthRegions, 0);
        SurfaceTopology topology = forSphere(width * WorldWrap::RegionSize);
        topology.projectionVersion_ = projectionVersion;
        topology.heightRegions_ = std::max(heightRegions, 0);
        return topology;
    }
    const int width = std::max(widthRegions, 0);
    const int height = std::max(heightRegions, 0);
    const bool wrapZ = generatorVersion >= WorldWrap::ZWrapGeneratorVersion;
    SurfaceTopology topology =
        forTorus(WorldWrap::fromRegions(width, wrapZ ? height : 0));
    topology.projectionVersion_ = projectionVersion;
    return topology;
}

bool SurfaceTopology::wrapsZ() const {
    if (isSphere()) return enabled();
    return wrap_.wrapsZ();
}

bool SurfaceTopology::valid() const {
    if (isTorus()) return true;
    return widthRegions_ > 0 && widthRegions_ == heightRegions_ &&
           wrap_.tiles == widthRegions_ * WorldWrap::RegionSize &&
           wrap_.depth == wrap_.tiles;
}

TileImage SurfaceTopology::canonicalTile(int64_t x, int64_t z, int y) const {
    if (isSphere()) {
        if (tilesX() <= 0) return {{int(x), y, int(z)}, {int(x), y, int(z)}};
        const CanonicalPair pair = canonicalPair(x, z, tilesX());
        return {{int(pair.x), y, int(pair.z)}, {int(x), y, int(z)}, pair.turn};
    }
    return {{int(wrap_.wrapTile(x)), y, int(wrap_.wrapTileZ(z))},
            {int(x), y, int(z)},
            SurfaceTurn::Identity};
}

ChunkImage SurfaceTopology::canonicalChunk(int64_t cx, int64_t cy,
                                           int64_t cz) const {
    if (isSphere()) {
        const int64_t period = chunksX();
        if (period <= 0) {
            return {{unsigned(cx), unsigned(cy), unsigned(cz)},
                    {int(cx), int(cy), int(cz)}};
        }
        const CanonicalPair pair = canonicalPair(cx, cz, period);
        return {{unsigned(pair.x), unsigned(cy), unsigned(pair.z)},
                {int(cx), int(cy), int(cz)},
                pair.turn};
    }
    return {{unsigned(wrap_.wrapChunk(cx)), unsigned(cy),
             unsigned(wrap_.wrapChunkZ(cz))},
            {int(cx), int(cy), int(cz)},
            SurfaceTurn::Identity};
}

RegionImage SurfaceTopology::canonicalRegion(int64_t rx, int64_t rz) const {
    if (isSphere()) {
        const int64_t period = regionsX();
        if (period <= 0)
            return {int(rx), int(rz), rx, rz, SurfaceTurn::Identity};
        const CanonicalPair pair = canonicalPair(rx, rz, period);
        return {int(pair.x), int(pair.z), rx, rz, pair.turn};
    }
    return {int(wrap_.wrapRegion(rx)), int(wrap_.wrapRegionZ(rz)), rx, rz,
            SurfaceTurn::Identity};
}

CanonicalSurfacePoint SurfaceTopology::canonicalPoint(double x,
                                                      double z) const {
    if (!isSphere()) {
        return {wrap_.wrapX(x), wrap_.wrapZ(z), SurfaceTurn::Identity};
    }
    const double period = tilesX();
    if (!(period > 0)) return {x, z, SurfaceTurn::Identity};
    // The closed-square rule is a deterministic identity frame for exact
    // boundary aliases, including x == N and z == N.
    if (x >= 0 && x <= period && z >= 0 && z <= period)
        return {x, z, SurfaceTurn::Identity};
    const int64_t blockX = floorDivDouble(x, period);
    const int64_t blockZ = floorDivDouble(z, period);
    const double localX = x - double(blockX) * period;
    const double localZ = z - double(blockZ) * period;
    if (floorMod(blockX + blockZ, 2) == 0)
        return {localX, localZ, SurfaceTurn::Identity};
    return {period - localX, period - localZ, SurfaceTurn::Rotate180};
}

SurfaceTransform SurfaceTopology::blockTransform(int64_t x, int64_t z) const {
    if (!isSphere() || tilesX() <= 0) return SurfaceTransform::identity();
    const int64_t period = tilesX();
    const int64_t blockX = floorDiv(x, period);
    const int64_t blockZ = floorDiv(z, period);
    const bool rotate = floorMod(blockX + blockZ, 2) != 0;
    return {blockX * period + (rotate ? period : 0),
            blockZ * period + (rotate ? period : 0),
            rotate ? SurfaceTurn::Rotate180 : SurfaceTurn::Identity};
}

TileImage SurfaceTopology::stepTile(const TileImage& from, int dx,
                                    int dz) const {
    return canonicalTile(int64_t(from.unwrapped.x) + dx,
                         int64_t(from.unwrapped.z) + dz, from.unwrapped.y);
}

ChunkImage SurfaceTopology::stepChunk(const ChunkImage& from, int dx,
                                      int dz) const {
    return canonicalChunk(int64_t(from.unwrapped.x) + dx,
                          int64_t(from.unwrapped.y),
                          int64_t(from.unwrapped.z) + dz);
}

RegionImage SurfaceTopology::stepRegion(const RegionImage& from, int dx,
                                        int dz) const {
    const RegionImage image =
        canonicalRegion(from.unwrappedX + dx, from.unwrappedZ + dz);
    return image;
}

std::vector<TileImage> SurfaceTopology::tileImages(double minX, double minZ,
                                                   double maxX,
                                                   double maxZ) const {
    std::vector<TileImage> images;
    if (maxX < minX || maxZ < minZ) return images;
    const int64_t firstX = int64_t(std::floor(minX));
    const int64_t lastX = int64_t(std::ceil(maxX)) - 1;
    const int64_t firstZ = int64_t(std::floor(minZ));
    const int64_t lastZ = int64_t(std::ceil(maxZ)) - 1;
    if (lastX < firstX || lastZ < firstZ) return images;
    images.reserve(size_t(lastX - firstX + 1) * size_t(lastZ - firstZ + 1));
    for (int64_t z = firstZ; z <= lastZ; ++z)
        for (int64_t x = firstX; x <= lastX; ++x)
            images.push_back(canonicalTile(x, z));
    return images;
}

std::vector<ChunkImage> SurfaceTopology::chunkImages(double minX, double minZ,
                                                     double maxX,
                                                     double maxZ) const {
    std::vector<ChunkImage> images;
    if (maxX < minX || maxZ < minZ) return images;
    const int64_t firstX = int64_t(std::floor(minX));
    const int64_t lastX = int64_t(std::ceil(maxX)) - 1;
    const int64_t firstZ = int64_t(std::floor(minZ));
    const int64_t lastZ = int64_t(std::ceil(maxZ)) - 1;
    if (lastX < firstX || lastZ < firstZ) return images;
    images.reserve(size_t(lastX - firstX + 1) * size_t(lastZ - firstZ + 1));
    for (int64_t z = firstZ; z <= lastZ; ++z)
        for (int64_t x = firstX; x <= lastX; ++x)
            images.push_back(canonicalChunk(x, 0, z));
    return images;
}

std::vector<RegionImage> SurfaceTopology::regionImages(int64_t minX,
                                                       int64_t minZ,
                                                       int64_t maxX,
                                                       int64_t maxZ) const {
    std::vector<RegionImage> images;
    if (maxX < minX || maxZ < minZ) return images;
    images.reserve(size_t(maxX - minX + 1) * size_t(maxZ - minZ + 1));
    for (int64_t z = minZ; z <= maxZ; ++z)
        for (int64_t x = minX; x <= maxX; ++x)
            images.push_back(canonicalRegion(x, z));
    return images;
}

TileImage SurfaceTopology::nearestTileImage(const TilePos& canonical,
                                            int64_t focusX,
                                            int64_t focusZ) const {
    if (!isSphere() || tilesX() <= 0) {
        const int64_t x = focusX + wrap_.deltaTile(canonical.x, focusX);
        const int64_t z = focusZ + wrap_.deltaTileZ(canonical.z, focusZ);
        return {
            canonical, {int(x), canonical.y, int(z)}, SurfaceTurn::Identity};
    }
    const int64_t period = tilesX();
    const int64_t baseX = floorDiv(focusX, period);
    const int64_t baseZ = floorDiv(focusZ, period);
    int64_t bestDistance = std::numeric_limits<int64_t>::max();
    int64_t bestX = 0, bestZ = 0;
    SurfaceTurn bestTurn = SurfaceTurn::Identity;
    for (int64_t offsetZ = -1; offsetZ <= 1; ++offsetZ)
        for (int64_t offsetX = -1; offsetX <= 1; ++offsetX) {
            const int64_t blockX = baseX + offsetX;
            const int64_t blockZ = baseZ + offsetZ;
            const bool rotate = floorMod(blockX + blockZ, 2) != 0;
            const int64_t localX =
                rotate ? period - 1 - canonical.x : canonical.x;
            const int64_t localZ =
                rotate ? period - 1 - canonical.z : canonical.z;
            const int64_t x = blockX * period + localX;
            const int64_t z = blockZ * period + localZ;
            const int64_t dx = x - focusX;
            const int64_t dz = z - focusZ;
            const int64_t distance = dx * dx + dz * dz;
            const SurfaceTurn turn =
                rotate ? SurfaceTurn::Rotate180 : SurfaceTurn::Identity;
            const auto candidate = std::tuple(distance, x, z, turnOrder(turn));
            const auto best =
                std::tuple(bestDistance, bestX, bestZ, turnOrder(bestTurn));
            if (bestDistance == std::numeric_limits<int64_t>::max() ||
                candidate < best) {
                bestDistance = distance;
                bestX = x;
                bestZ = z;
                bestTurn = turn;
            }
        }
    return {canonical, {int(bestX), canonical.y, int(bestZ)}, bestTurn};
}

PointImage SurfaceTopology::nearestPointImage(double canonicalX,
                                              double canonicalZ, double focusX,
                                              double focusZ) const {
    if (!isSphere() || tilesX() <= 0) {
        const double x = focusX + wrap_.deltaf(canonicalX, focusX, wrap_.tiles);
        const double z = focusZ + wrap_.deltaf(canonicalZ, focusZ, wrap_.depth);
        return {x, z, SurfaceTurn::Identity};
    }
    const int64_t period = tilesX();
    // The closed upper alias N belongs to the last owned tile with local
    // offset 1. A cell owner would use the integer rule instead.
    int64_t tileX = int64_t(std::floor(canonicalX));
    int64_t tileZ = int64_t(std::floor(canonicalZ));
    double localX = canonicalX - double(tileX);
    double localZ = canonicalZ - double(tileZ);
    if (tileX >= period) {
        tileX = period - 1;
        localX += 1;
    }
    if (tileZ >= period) {
        tileZ = period - 1;
        localZ += 1;
    }
    tileX = std::clamp<int64_t>(tileX, 0, period - 1);
    tileZ = std::clamp<int64_t>(tileZ, 0, period - 1);
    const TileImage image = nearestTileImage(TilePos{int(tileX), 0, int(tileZ)},
                                             int64_t(std::floor(focusX)),
                                             int64_t(std::floor(focusZ)));
    const bool rotate = image.turn == SurfaceTurn::Rotate180;
    return {double(image.unwrapped.x) + (rotate ? 1 - localX : localX),
            double(image.unwrapped.z) + (rotate ? 1 - localZ : localZ),
            image.turn};
}

std::vector<PointImage> SurfaceTopology::pointImages(double canonicalX,
                                                     double canonicalZ,
                                                     double minX, double minZ,
                                                     double maxX,
                                                     double maxZ) const {
    std::vector<PointImage> images;
    if (maxX < minX || maxZ < minZ) return images;
    if (!isSphere() || tilesX() <= 0) {
        const double x = wrap_.imageX(canonicalX, (minX + maxX) * .5);
        const double z = wrap_.imageZ(canonicalZ, (minZ + maxZ) * .5);
        if (x >= minX && x <= maxX && z >= minZ && z <= maxZ)
            images.push_back({x, z, SurfaceTurn::Identity});
        return images;
    }
    const int64_t period = tilesX();
    const int64_t firstX = floorDiv(int64_t(std::floor(minX)), period) - 1;
    const int64_t lastX = floorDiv(int64_t(std::ceil(maxX)), period) + 1;
    const int64_t firstZ = floorDiv(int64_t(std::floor(minZ)), period) - 1;
    const int64_t lastZ = floorDiv(int64_t(std::ceil(maxZ)), period) + 1;
    for (int64_t blockZ = firstZ; blockZ <= lastZ; ++blockZ)
        for (int64_t blockX = firstX; blockX <= lastX; ++blockX) {
            const bool rotate = floorMod(blockX + blockZ, 2) != 0;
            const double x =
                double(blockX * period) +
                (rotate ? double(period) - canonicalX : canonicalX);
            const double z =
                double(blockZ * period) +
                (rotate ? double(period) - canonicalZ : canonicalZ);
            if (x < minX || x > maxX || z < minZ || z > maxZ) continue;
            images.push_back(
                {x, z,
                 rotate ? SurfaceTurn::Rotate180 : SurfaceTurn::Identity});
        }
    std::sort(images.begin(), images.end(),
              [](const PointImage& a, const PointImage& b) {
                  return std::tuple(a.x, a.z, turnOrder(a.turn)) <
                         std::tuple(b.x, b.z, turnOrder(b.turn));
              });
    images.erase(std::unique(images.begin(), images.end()), images.end());
    return images;
}
ChunkImage SurfaceTopology::nearestChunkImage(const ChunkCoord& canonical,
                                              int64_t focusX,
                                              int64_t focusZ) const {
    const int64_t x = focusX + wrap_.deltaChunk(canonical.x, focusX);
    const int64_t z = focusZ + wrap_.deltaChunkZ(canonical.z, focusZ);
    if (!isSphere() || chunksX() <= 0) {
        return {canonical,
                {int(x), int(canonical.y), int(z)},
                SurfaceTurn::Identity};
    }
    const int64_t period = chunksX();
    const int64_t baseX = floorDiv(focusX, period);
    const int64_t baseZ = floorDiv(focusZ, period);
    int64_t bestDistance = std::numeric_limits<int64_t>::max();
    int64_t bestX = 0, bestZ = 0;
    SurfaceTurn bestTurn = SurfaceTurn::Identity;
    for (int64_t offsetZ = -1; offsetZ <= 1; ++offsetZ)
        for (int64_t offsetX = -1; offsetX <= 1; ++offsetX) {
            const int64_t blockX = baseX + offsetX;
            const int64_t blockZ = baseZ + offsetZ;
            const bool rotate = floorMod(blockX + blockZ, 2) != 0;
            const int64_t localX =
                rotate ? period - 1 - int64_t(canonical.x) : canonical.x;
            const int64_t localZ =
                rotate ? period - 1 - int64_t(canonical.z) : canonical.z;
            const int64_t blockImageX = blockX * period + localX;
            const int64_t blockImageZ = blockZ * period + localZ;
            const int64_t dx = blockImageX - focusX;
            const int64_t dz = blockImageZ - focusZ;
            const int64_t distance = dx * dx + dz * dz;
            const SurfaceTurn turn =
                rotate ? SurfaceTurn::Rotate180 : SurfaceTurn::Identity;
            const auto candidate =
                std::tuple(distance, blockImageX, blockImageZ, turnOrder(turn));
            const auto best =
                std::tuple(bestDistance, bestX, bestZ, turnOrder(bestTurn));
            if (bestDistance == std::numeric_limits<int64_t>::max() ||
                candidate < best) {
                bestDistance = distance;
                bestX = blockImageX;
                bestZ = blockImageZ;
                bestTurn = turn;
            }
        }
    return {canonical, {int(bestX), int(canonical.y), int(bestZ)}, bestTurn};
}

RegionImage SurfaceTopology::nearestRegionImage(const RegionImage& canonical,
                                                int64_t focusX,
                                                int64_t focusZ) const {
    if (!isSphere() || regionsX() <= 0) {
        const int64_t x =
            focusX + wrap_.deltaRegion(canonical.canonicalX, focusX);
        const int64_t z =
            focusZ + wrap_.deltaRegionZ(canonical.canonicalZ, focusZ);
        return {canonical.canonicalX, canonical.canonicalZ, x, z,
                SurfaceTurn::Identity};
    }
    const int64_t period = regionsX();
    const int64_t baseX = floorDiv(focusX, period);
    const int64_t baseZ = floorDiv(focusZ, period);
    int64_t bestDistance = std::numeric_limits<int64_t>::max();
    int64_t bestX = 0, bestZ = 0;
    SurfaceTurn bestTurn = SurfaceTurn::Identity;
    for (int64_t offsetZ = -1; offsetZ <= 1; ++offsetZ)
        for (int64_t offsetX = -1; offsetX <= 1; ++offsetX) {
            const int64_t blockX = baseX + offsetX;
            const int64_t blockZ = baseZ + offsetZ;
            const bool rotate = floorMod(blockX + blockZ, 2) != 0;
            const int64_t localX = rotate ? period - 1 - canonical.canonicalX
                                          : canonical.canonicalX;
            const int64_t localZ = rotate ? period - 1 - canonical.canonicalZ
                                          : canonical.canonicalZ;
            const int64_t x = blockX * period + localX;
            const int64_t z = blockZ * period + localZ;
            const int64_t dx = x - focusX;
            const int64_t dz = z - focusZ;
            const int64_t distance = dx * dx + dz * dz;
            const SurfaceTurn turn =
                rotate ? SurfaceTurn::Rotate180 : SurfaceTurn::Identity;
            const auto candidate = std::tuple(distance, x, z, turnOrder(turn));
            const auto best =
                std::tuple(bestDistance, bestX, bestZ, turnOrder(bestTurn));
            if (bestDistance == std::numeric_limits<int64_t>::max() ||
                candidate < best) {
                bestDistance = distance;
                bestX = x;
                bestZ = z;
                bestTurn = turn;
            }
        }
    return {canonical.canonicalX, canonical.canonicalZ, bestX, bestZ, bestTurn};
}

PatchImage SurfaceTopology::nearestPatchImage(int canonicalX, int canonicalZ,
                                              int size, int64_t focusX,
                                              int64_t focusZ) const {
    PatchImage best{canonicalX, canonicalZ, size,
                    canonicalX, canonicalZ, SurfaceTurn::Identity};
    if (size <= 0) return best;
    if (!isSphere() || tilesX() <= 0) {
        const double half = size * 0.5;
        const double centerX = canonicalX + half;
        const double centerZ = canonicalZ + half;
        const double shiftX =
            wrap_.deltaX(centerX, double(focusX)) + focusX - centerX;
        const double shiftZ =
            wrap_.deltaZ(centerZ, double(focusZ)) + focusZ - centerZ;
        if (wrap_.tiles > 0)
            best.unwrappedX =
                int64_t(canonicalX) +
                int64_t(std::llround(shiftX / wrap_.tiles)) * wrap_.tiles;
        if (wrap_.depth > 0)
            best.unwrappedZ =
                int64_t(canonicalZ) +
                int64_t(std::llround(shiftZ / wrap_.depth)) * wrap_.depth;
        return best;
    }
    const int64_t period = tilesX();
    const int64_t size64 = size;
    const double half = size * 0.5;
    const int64_t baseX = floorDiv(focusX, period);
    const int64_t baseZ = floorDiv(focusZ, period);
    int64_t bestDistance = std::numeric_limits<int64_t>::max();
    int64_t bestX = 0, bestZ = 0;
    SurfaceTurn bestTurn = SurfaceTurn::Identity;
    for (int64_t offsetZ = -1; offsetZ <= 1; ++offsetZ)
        for (int64_t offsetX = -1; offsetX <= 1; ++offsetX) {
            const int64_t blockX = baseX + offsetX;
            const int64_t blockZ = baseZ + offsetZ;
            const bool rotate = floorMod(blockX + blockZ, 2) != 0;
            const int64_t localX =
                rotate ? period - size64 - canonicalX : canonicalX;
            const int64_t localZ =
                rotate ? period - size64 - canonicalZ : canonicalZ;
            const int64_t x = blockX * period + localX;
            const int64_t z = blockZ * period + localZ;
            const double dx = double(x) + half - double(focusX);
            const double dz = double(z) + half - double(focusZ);
            const int64_t distance = int64_t(dx * dx + dz * dz);
            const SurfaceTurn turn =
                rotate ? SurfaceTurn::Rotate180 : SurfaceTurn::Identity;
            const auto candidate = std::tuple(distance, x, z, turnOrder(turn));
            const auto current =
                std::tuple(bestDistance, bestX, bestZ, turnOrder(bestTurn));
            if (bestDistance == std::numeric_limits<int64_t>::max() ||
                candidate < current) {
                bestDistance = distance;
                bestX = x;
                bestZ = z;
                bestTurn = turn;
            }
        }
    best.unwrappedX = bestX;
    best.unwrappedZ = bestZ;
    best.turn = bestTurn;
    return best;
}

std::vector<PatchImage> SurfaceTopology::patchImages(int canonicalX,
                                                     int canonicalZ, int size,
                                                     double minX, double minZ,
                                                     double maxX,
                                                     double maxZ) const {
    std::vector<PatchImage> images;
    if (size <= 0 || maxX < minX || maxZ < minZ) return images;
    if (!isSphere() || tilesX() <= 0) {
        const PatchImage image =
            nearestPatchImage(canonicalX, canonicalZ, size,
                              int64_t(std::floor((minX + maxX) * .5)),
                              int64_t(std::floor((minZ + maxZ) * .5)));
        if (double(image.unwrappedX) < maxX &&
            double(image.unwrappedX) + size > minX &&
            double(image.unwrappedZ) < maxZ &&
            double(image.unwrappedZ) + size > minZ)
            images.push_back(image);
        return images;
    }
    const int64_t period = tilesX();
    const int64_t firstX = floorDiv(int64_t(std::floor(minX)), period) - 1;
    const int64_t lastX = floorDiv(int64_t(std::ceil(maxX)), period) + 1;
    const int64_t firstZ = floorDiv(int64_t(std::floor(minZ)), period) - 1;
    const int64_t lastZ = floorDiv(int64_t(std::ceil(maxZ)), period) + 1;
    std::vector<PatchImage> candidates;
    for (int64_t blockZ = firstZ; blockZ <= lastZ; ++blockZ)
        for (int64_t blockX = firstX; blockX <= lastX; ++blockX) {
            const bool rotate = floorMod(blockX + blockZ, 2) != 0;
            const int64_t localX =
                rotate ? period - int64_t(size) - canonicalX : canonicalX;
            const int64_t localZ =
                rotate ? period - int64_t(size) - canonicalZ : canonicalZ;
            const int64_t x = blockX * period + localX;
            const int64_t z = blockZ * period + localZ;
            if (double(x) >= maxX || double(x) + size <= minX ||
                double(z) >= maxZ || double(z) + size <= minZ)
                continue;
            candidates.push_back(
                {canonicalX, canonicalZ, size, x, z,
                 rotate ? SurfaceTurn::Rotate180 : SurfaceTurn::Identity});
        }
    std::sort(
        candidates.begin(), candidates.end(),
        [](const PatchImage& a, const PatchImage& b) {
            return std::tuple(a.unwrappedX, a.unwrappedZ, turnOrder(a.turn)) <
                   std::tuple(b.unwrappedX, b.unwrappedZ, turnOrder(b.turn));
        });
    for (const auto& candidate : candidates)
        if (images.empty() || !(images.back() == candidate))
            images.push_back(candidate);
    return images;
}

sphere_octahedral::SphereDirection SurfaceTopology::directionAt(
    const CanonicalSurfacePoint& point) const {
    if (!isSphere() || tilesX() <= 0) return {};
    return sphere_octahedral::directionFromAtlas(point.x, point.z, tilesX());
}

sphere_octahedral::SphereDirection SurfaceTopology::sunInAtlasFrame(
    const sphere_octahedral::SphereDirection& sun, double canonicalX,
    double canonicalZ) const {
    if (!isSphere() || tilesX() <= 0) return {};
    return sphere_octahedral::sunInAtlasFrame(sun, canonicalX, canonicalZ,
                                              tilesX());
}

UnwrappedVector SurfaceTopology::directionToChart(
    const sphere_octahedral::SphereDirection& tangent, double x,
    double z) const {
    if (!isSphere() || tilesX() <= 0) return {};
    const CanonicalSurfacePoint point = canonicalPoint(x, z);
    const auto atlas = sphere_octahedral::atlasVectorFromSphere(
        tangent, point.x, point.z, tilesX());
    const bool rotate = point.turn == SurfaceTurn::Rotate180;
    return {rotate ? -atlas.x : atlas.x, rotate ? -atlas.z : atlas.z};
}

sphere_octahedral::SphereDirection SurfaceTopology::directionAt(
    double x, double z) const {
    if (!isSphere() || tilesX() <= 0) return {};
    return directionAt(canonicalPoint(x, z));
}

double SurfaceTopology::chartDistance(double ax, double az, double bx,
                                      double bz) const {
    return std::hypot(bx - ax, bz - az);
}

double SurfaceTopology::sphericalDistance(double ax, double az, double bx,
                                          double bz) const {
    if (!isSphere() || tilesX() <= 0) return 0;
    const auto a = directionAt(ax, az);
    const auto b = directionAt(bx, bz);
    const double crossX = a.y * b.z - a.z * b.y;
    const double crossY = a.z * b.x - a.x * b.z;
    const double crossZ = a.x * b.y - a.y * b.x;
    const double crossLength =
        std::sqrt(crossX * crossX + crossY * crossY + crossZ * crossZ);
    const double dot = a.x * b.x + a.y * b.y + a.z * b.z;
    return std::atan2(crossLength, dot);
}

double SurfaceTopology::yawToCanonical(double unwrappedYaw,
                                       SurfaceTurn turn) const {
    const double delta = turn == SurfaceTurn::Rotate180 ? Pi : 0;
    return std::remainder(unwrappedYaw + delta, TwoPi);
}

double SurfaceTopology::yawFromCanonical(double canonicalYaw,
                                         SurfaceTurn turn) const {
    const double delta = turn == SurfaceTurn::Rotate180 ? Pi : 0;
    return std::remainder(canonicalYaw - delta, TwoPi);
}

int SurfaceTopology::quarterTurnsToCanonical(int turns,
                                             SurfaceTurn turn) const {
    return (turns + (turn == SurfaceTurn::Rotate180 ? 2 : 0)) & 3;
}
