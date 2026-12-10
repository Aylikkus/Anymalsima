#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "world/consts.hpp"
#include "world/enums.hpp"
#include "world/generation/region.hpp"
#include "world/world.hpp"
#include "world/world_wrap.hpp"

// The Ice Grave is the frozen regional feature of a wrapped world's poles.
// A region qualifies from its own annual mean temperature, after
// generateTemperature has mapped it into the player's configured range. The
// flag never replaces the ordinary biome: it only raises a continuous column
// weight that cools the outdoor sample and deepens snow and ice.
namespace ice_grave {

// Same cutoff as the existing ice-sheet feature.
inline constexpr float ThresholdC = -15.0f;
// H / 100 regions at each pole are candidate core rows.
inline constexpr int CoreRegionsPerHundredRows = 1;
inline constexpr int SnowDepth = 16;

inline bool eligible(float baselineC) { return baselineC < ThresholdC; }

inline int coreRegions(int height) { return std::max(1, height / 100); }

inline bool candidateRow(int regionZ, int height) {
    if (height <= 0) return false;
    const int core = coreRegions(height);
    return regionZ < core || regionZ >= height - core;
}

inline bool flagged(const Region& region) {
    return region.hasFeature(FeatureMask::ICE_GRAVE);
}

namespace detail {
// One region rectangle in the local (unwrapped) region grid.
struct Rect {
    double x0, z0, x1, z1;
};

inline float weightFrom(const World& world, double rx, double rz) {
    const WorldWrap wrap = world.wrap();
    const int cx = int(std::floor(rx)), cz = int(std::floor(rz));
    if (flagged(world.regions[size_t(cz) * world.width + cx])) return 1.f;
    double best = 2.0;
    for (int dz = -1; dz <= 1; ++dz) {
        int nz = cz + dz;
        if (wrap.wrapsZ())
            nz = int(wrap.wrapRegionZ(nz));
        else if (nz < 0 || nz >= world.height)
            continue;
        for (int dx = -1; dx <= 1; ++dx) {
            int nx = cx + dx;
            if (wrap.enabled())
                nx = int(wrap.wrapRegion(nx));
            else if (nx < 0 || nx >= world.width)
                continue;
            const auto& region =
                world.regions[size_t(nz) * size_t(world.width) + size_t(nx)];
            if (!flagged(region)) continue;
            // The rectangle in the local unwrapped frame: a flagged region
            // one step to the side touches this column at its own edge and
            // tapers over the following region.
            const double x0 = double(cx + dx), x1 = x0 + 1;
            const double z0 = double(cz + dz), z1 = z0 + 1;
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
// Z seams. A world with no flagged region returns zero everywhere.
inline float weightAt(const World& world, double x, double z) {
    if (world.isSphere()) return 0;
    if (world.width <= 0 || world.height <= 0 || world.regions.empty())
        return 0;
    const WorldWrap wrap = world.wrap();
    constexpr double size = WorldWrap::RegionSize;
    double xx = x, zz = z;
    if (wrap.enabled())
        xx = WorldWrap::modf(x, wrap.tiles);
    else
        xx = std::clamp(x, 0.0, double(world.width) * size - 1e-9);
    if (wrap.wrapsZ())
        zz = WorldWrap::modf(z, wrap.depth);
    else
        zz = std::clamp(z, 0.0, double(world.height) * size - 1e-9);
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
