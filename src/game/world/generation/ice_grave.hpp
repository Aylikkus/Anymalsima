#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "features/ice_profile.hpp"
#include "world/consts.hpp"
#include "world/enums.hpp"
#include "world/generation/region.hpp"
#include "world/topology/surface_topology.hpp"
#include "world/world.hpp"
#include "world/world_wrap.hpp"

// The Ice Grave is the frozen regional feature of a wrapped world's poles.
// On a torus it is a band along each edge row; on a sphere it is a cap around
// the atlas centre (north pole) and the four atlas corners (south pole). A
// region qualifies from its own annual mean temperature, after
// generateTemperature has mapped it into the player's configured range. The
// flag never replaces the ordinary biome: it only raises a continuous column
// weight that cools the outdoor sample and deepens snow and ice.
namespace ice_grave {

// Same cutoff as the existing ice-sheet feature.
inline constexpr float ThresholdC = -15.0f;
// H / 100 regions at each pole are candidate core rows on a torus.
inline constexpr int CoreRegionsPerHundredRows = 1;
inline constexpr int SnowDepth = 16;

inline bool eligible(float baselineC) { return baselineC < ThresholdC; }

inline int coreRegions(int height, int rows = 1) {
    return std::max(1, height * rows / 100);
}
inline int snowDepth(const World& world) {
    return features::iceProfile(world.featureContext.get()).polar.snow_m;
}

inline bool candidateRow(int regionZ, int height, int rows = 1) {
    if (height <= 0) return false;
    const int core = coreRegions(height, rows);
    return regionZ < core || regionZ >= height - core;
}

// Requested square cap width in atlas regions. A 512-region sphere asks for a
// 39x39 cap so both poles cover roughly the same share of the world as the
// Torus polar bands; larger worlds scale proportionally with a minimum of 3.
inline int sphereCoreRegions(int side, int width = 39) {
    if (side <= 0) return 0;
    return std::max(3, (side * width + 256) / 512);
}

// Candidate sphere regions around both poles. The north pole is the atlas
// centre vertex and the south pole is the four atlas corners. Because both
// poles sit on region-grid vertices, a symmetric core always contains an even
// number of regions per axis: round the requested width up to an even count
// and keep region centres inside that square around either pole. This keeps
// the two poles the same physical size and preserves the fold symmetry across
// all four atlas edges and corners.
inline bool candidateSphereRegion(int regionX, int regionZ, int side,
                                  int cap = 39) {
    if (side <= 0 || regionX < 0 || regionZ < 0 || regionX >= side ||
        regionZ >= side)
        return false;
    const int width = 2 * ((sphereCoreRegions(side, cap) + 1) / 2);
    // Distances from the atlas centre and nearest corner in half-regions.
    const int dx = std::abs(2 * regionX + 1 - side);
    const int dz = std::abs(2 * regionZ + 1 - side);
    const int sx = side - dx;
    const int sz = side - dz;
    return (dx <= width && dz <= width) || (sx <= width && sz <= width);
}

inline bool selected(const World& world, int x, int z, float baselineC) {
    const auto& p = features::iceProfile(world.featureContext.get()).polar;
    return p.enabled && baselineC < p.temperature_lt_c &&
           (world.isSphere()
                ? candidateSphereRegion(x, z, world.width,
                                        p.sphere_width_per_512)
                : candidateRow(z, world.height, p.torus_rows_per_100));
}

inline bool flagged(const Region& region) {
    return region.hasFeature(FeatureMask::ICE_GRAVE);
}

namespace detail {
inline float weightFrom(const World& world, double rx, double rz) {
    const int width = world.width, height = world.height;
    if (width <= 0 || height <= 0 || world.regions.empty()) return 0.f;
    const SurfaceTopology topology = world.topology();
    const bool sphere = topology.isSphere();
    if (sphere && !topology.valid()) return 0.f;
    const int cx = std::clamp(int(std::floor(rx)), 0, width - 1);
    const int cz = std::clamp(int(std::floor(rz)), 0, height - 1);
    if (flagged(world.regions[size_t(cz) * width + cx])) return 1.f;
    const WorldWrap wrap = world.wrap();
    double best = 2.0;
    for (int dz = -1; dz <= 1; ++dz) {
        for (int dx = -1; dx <= 1; ++dx) {
            const int lx = cx + dx, lz = cz + dz;
            const Region* region = nullptr;
            if (sphere) {
                const auto image = topology.canonicalRegion(lx, lz);
                if (image.canonicalX >= 0 && image.canonicalZ >= 0 &&
                    image.canonicalX < width && image.canonicalZ < height)
                    region = &world.regions[size_t(image.canonicalZ) * width +
                                            size_t(image.canonicalX)];
            } else {
                int nx = lx, nz = lz;
                if (wrap.enabled())
                    nx = int(wrap.wrapRegion(nx));
                else if (nx < 0 || nx >= width)
                    continue;
                if (wrap.wrapsZ())
                    nz = int(wrap.wrapRegionZ(nz));
                else if (nz < 0 || nz >= height)
                    continue;
                region = &world.regions[size_t(nz) * width + size_t(nx)];
            }
            if (!region || !flagged(*region)) continue;
            // The rectangle in the local unwrapped frame: a flagged region
            // one step to the side touches this column at its own edge and
            // tapers over the following region. On a sphere the topology
            // resolves the folded neighbor image.
            const double x0 = double(lx), x1 = x0 + 1;
            const double z0 = double(lz), z1 = z0 + 1;
            const double ddx = std::max({x0 - rx, 0.0, rx - x1});
            const double ddz = std::max({z0 - rz, 0.0, rz - z1});
            best = std::min(best, std::hypot(ddx, ddz));
        }
    }
    return float(std::clamp(1.0 - best, 0.0, 1.0));
}
}  // namespace detail

// Continuous Ice Grave weight at a world tile. Full strength inside a flagged
// region, tapering to zero over one region outside its footprint. Both axes
// use their wrapped neighbours, so the margin is continuous across the X and
// Z seams on a torus and across the octahedral folds on a sphere. A world with
// no flagged region returns zero everywhere.
inline float weightAt(const World& world, double x, double z) {
    if (world.width <= 0 || world.height <= 0 || world.regions.empty())
        return 0;
    constexpr double size = WorldWrap::RegionSize;
    double xx = x, zz = z;
    if (world.isSphere()) {
        const auto point = world.topology().canonicalPoint(x, z);
        xx = point.x;
        zz = point.z;
    } else {
        const WorldWrap wrap = world.wrap();
        if (wrap.enabled())
            xx = WorldWrap::modf(x, wrap.tiles);
        else
            xx = std::clamp(x, 0.0, double(world.width) * size - 1e-9);
        if (wrap.wrapsZ())
            zz = WorldWrap::modf(z, wrap.depth);
        else
            zz = std::clamp(z, 0.0, double(world.height) * size - 1e-9);
    }
    return detail::weightFrom(world, xx / size, zz / size);
}

// Weight at a region centre, for region-level choices such as vegetation.
inline float regionWeight(const World& world, int rx, int rz) {
    constexpr double size = WorldWrap::RegionSize;
    return weightAt(world, (rx + .5) * size, (rz + .5) * size);
}

// The final outdoor temperature cools toward the configured world minimum.
inline float blendTemperature(float ordinaryC, float minC, float weight) {
    return ordinaryC + (minC - ordinaryC) * weight;
}

}  // namespace ice_grave
