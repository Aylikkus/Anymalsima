#include "ice_profile.hpp"

#include "world/world.hpp"

namespace features {
const PolarCap& polarCap(const World& world) {
    return iceProfile(world.featureContext.get()).polar;
}
int PolarCap::torusRows(int height) const {
    return std::max(min_torus_rows, height * torus_rows_per_100 / 100);
}
bool PolarCap::candidateRow(int z, int height) const {
    const int rows = torusRows(height);
    return enabled && z >= 0 && z < height && (z < rows || z >= height - rows);
}
int PolarCap::sphereWidth(int side) const {
    if (side <= 0) return 0;
    return std::max(min_sphere_width,
                    (side * sphere_width_per_512 + 256) / 512);
}
bool PolarCap::candidateSphereRegion(int x, int z, int side) const {
    if (!enabled || x < 0 || z < 0 || x >= side || z >= side) return false;
    // Poles lie on vertices. Round up to an even width to keep both
    // halves of each cap symmetric, including across the corner folds.
    const int width = 2 * ((sphereWidth(side) + 1) / 2);
    const int dx = std::abs(2 * x + 1 - side), dz = std::abs(2 * z + 1 - side);
    return (dx <= width && dz <= width) ||
           (side - dx <= width && side - dz <= width);
}
bool PolarCap::selects(const World& world, int x, int z,
                       float baselineC) const {
    return eligible(baselineC) &&
           (world.isSphere() ? candidateSphereRegion(x, z, world.width)
                             : candidateRow(z, world.height));
}

float polarWeight(const World& world, double x, double z) {
    const auto& cap = polarCap(world);
    if (!cap.enabled || world.width <= 0 || world.height <= 0 ||
        world.regions.empty())
        return 0;
    const auto topology = world.topology();
    if (world.isSphere() && !topology.valid()) return 0;
    const auto point = topology.canonicalPoint(x, z);
    constexpr double size = WorldWrap::RegionSize;
    const double rx = std::clamp(point.x / size, 0., double(world.width));
    const double rz = std::clamp(point.z / size, 0., double(world.height));
    return cap.weight(
        rx, rz, std::min(int(rx), world.width - 1),
        std::min(int(rz), world.height - 1), [&](int lx, int lz) {
            const auto image = topology.canonicalRegion(lx, lz);
            const int ix = image.canonicalX, iz = image.canonicalZ;
            if (ix < 0 || ix >= world.width || iz < 0 || iz >= world.height)
                return false;
            return world.regions[size_t(iz) * world.width + ix].hasOperation(
                TerrainOp::PolarCap);
        });
}
}  // namespace features
