#include "world/generation/landmark_topology.hpp"

#include <algorithm>
#include <cmath>
#include <tuple>

#include "world/generation/soil_generator.hpp"
#include "world/topology/surface_field.hpp"

namespace landforms::seam {
namespace {

constexpr double RegionSize = WorldWrap::RegionSize;

std::vector<RegionImage> canonicalDeduplicate(std::vector<RegionImage> images) {
    for (auto& image : images) {
        image.unwrappedX = image.canonicalX;
        image.unwrappedZ = image.canonicalZ;
        image.turn = SurfaceTurn::Identity;
    }
    std::sort(images.begin(), images.end(),
              [](const RegionImage& a, const RegionImage& b) {
                  return std::tuple(a.canonicalX, a.canonicalZ) <
                         std::tuple(b.canonicalX, b.canonicalZ);
              });
    images.erase(std::unique(images.begin(), images.end(),
                             [](const RegionImage& a, const RegionImage& b) {
                                 return a.canonicalX == b.canonicalX &&
                                        a.canonicalZ == b.canonicalZ;
                             }),
                 images.end());
    return images;
}

}  // namespace

OwnerImage nearestOwnerImage(const SurfaceTopology& topology, double ownerX,
                             double ownerZ, double sampleX, double sampleZ) {
    const PointImage image =
        topology.nearestPointImage(ownerX, ownerZ, sampleX, sampleZ);
    const double dx = image.x - sampleX;
    const double dz = image.z - sampleZ;
    return {image, dx, dz, std::hypot(dx, dz)};
}

double ownerDistance(const SurfaceTopology& topology, double ownerX,
                     double ownerZ, double sampleX, double sampleZ) {
    return nearestOwnerImage(topology, ownerX, ownerZ, sampleX, sampleZ)
        .distance;
}

std::vector<PointImage> ownerImagesTouching(const SurfaceTopology& topology,
                                            double ownerX, double ownerZ,
                                            double minX, double minZ,
                                            double maxX, double maxZ) {
    return topology.pointImages(ownerX, ownerZ, minX, minZ, maxX, maxZ);
}

std::vector<RegionImage> regionImagesTouching(const SurfaceTopology& topology,
                                              double minX, double minZ,
                                              double maxX, double maxZ) {
    std::vector<RegionImage> images;
    if (!(maxX > minX) || !(maxZ > minZ)) return images;
    const int64_t firstX = int64_t(std::floor(minX / RegionSize));
    const int64_t lastX = int64_t(std::ceil(maxX / RegionSize)) - 1;
    const int64_t firstZ = int64_t(std::floor(minZ / RegionSize));
    const int64_t lastZ = int64_t(std::ceil(maxZ / RegionSize)) - 1;
    if (lastX < firstX || lastZ < firstZ) return images;
    images.reserve(size_t(lastX - firstX + 1) * size_t(lastZ - firstZ + 1));
    for (int64_t z = firstZ; z <= lastZ; ++z)
        for (int64_t x = firstX; x <= lastX; ++x)
            images.push_back(topology.canonicalRegion(x, z));
    return images;
}

std::vector<RegionImage> canonicalRegionsTouching(
    const SurfaceTopology& topology, double minX, double minZ, double maxX,
    double maxZ) {
    return canonicalDeduplicate(
        regionImagesTouching(topology, minX, minZ, maxX, maxZ));
}

std::vector<RegionImage> regionImagesInBounds(const SurfaceTopology& topology,
                                              int64_t minX, int64_t minZ,
                                              int64_t maxX, int64_t maxZ) {
    std::vector<RegionImage> images;
    if (maxX <= minX || maxZ <= minZ) return images;
    images.reserve(size_t(maxX - minX) * size_t(maxZ - minZ));
    for (int64_t z = minZ; z < maxZ; ++z)
        for (int64_t x = minX; x < maxX; ++x)
            images.push_back(topology.canonicalRegion(x, z));
    return images;
}

std::vector<RegionImage> canonicalRegionsInBounds(
    const SurfaceTopology& topology, int64_t minX, int64_t minZ, int64_t maxX,
    int64_t maxZ) {
    return canonicalDeduplicate(
        regionImagesInBounds(topology, minX, minZ, maxX, maxZ));
}

int64_t cellStart(int64_t region, int cellSize) {
    if (cellSize <= 0) return region;
    int64_t quotient = region / cellSize;
    const int64_t remainder = region % cellSize;
    if (remainder < 0) --quotient;
    return quotient * cellSize;
}

RegionCell canonicalCellAt(int64_t regionX, int64_t regionZ, int cellSizeX,
                           int cellSizeZ, int width, int height) {
    if (width <= 0 || height <= 0 || cellSizeX <= 0 || cellSizeZ <= 0 ||
        regionX < 0 || regionZ < 0 || regionX >= width || regionZ >= height)
        return {};
    const int64_t startX = cellStart(regionX, cellSizeX);
    const int64_t startZ = cellStart(regionZ, cellSizeZ);
    const int64_t sizeX = std::min<int64_t>(cellSizeX, width - startX);
    const int64_t sizeZ = std::min<int64_t>(cellSizeZ, height - startZ);
    if (sizeX <= 0 || sizeZ <= 0) return {};
    return {int(startX), int(startZ), int(sizeX), int(sizeZ)};
}

std::array<RegionImage, 4> faceNeighbours(const SurfaceTopology& topology,
                                          int64_t regionX, int64_t regionZ) {
    return {topology.canonicalRegion(regionX + 1, regionZ),
            topology.canonicalRegion(regionX - 1, regionZ),
            topology.canonicalRegion(regionX, regionZ + 1),
            topology.canonicalRegion(regionX, regionZ - 1)};
}

std::array<RegionImage, 8> regionNeighbours(const SurfaceTopology& topology,
                                            int64_t regionX, int64_t regionZ) {
    return {topology.canonicalRegion(regionX + 1, regionZ),
            topology.canonicalRegion(regionX - 1, regionZ),
            topology.canonicalRegion(regionX, regionZ + 1),
            topology.canonicalRegion(regionX, regionZ - 1),
            topology.canonicalRegion(regionX - 1, regionZ - 1),
            topology.canonicalRegion(regionX + 1, regionZ - 1),
            topology.canonicalRegion(regionX + 1, regionZ + 1),
            topology.canonicalRegion(regionX - 1, regionZ + 1)};
}

double fieldAt(const SurfaceTopology& topology, double x, double z,
               int scaleTiles, uint32_t seed) {
    if (scaleTiles <= 0) return .5;
    // Keep landmark noise on the same authority as terrain and climate. The
    // unrelated seeds do not participate in value().
    const SurfaceField field(topology, seed, seed, seed, seed, seed, -40.f,
                             50.f);
    return field.value(x, z, scaleTiles, seed);
}

double unitAt(const SurfaceTopology& topology, int64_t x, int64_t z,
              uint32_t seed) {
    if (topology.isSphere()) {
        const TileImage image = topology.canonicalTile(x, z);
        return SoilGenerator::unit(image.canonical.x, image.canonical.z, seed);
    }
    return SoilGenerator::unit(x, z, seed);
}

}  // namespace landforms::seam
