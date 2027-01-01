#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <tuple>
#include <unordered_set>
#include <vector>

#include "world/generation/terrain_sampler.hpp"
#include "world/topology/surface_topology.hpp"

// Canonical regions whose contents can reach `range` of the eye, nearest
// first. Shared by tree and large-flora billboards. A sphere canonicalizes the
// signed ring through the joint seam rule, so a region across an atlas seam
// is the rotated partner rather than the independently X/Z-wrapped
// coordinate.
struct RegionCandidate {
    double distance = 0;  // tile distance from the eye to the region centre
    Vec2u region{};
};

inline std::vector<RegionCandidate> visibleRegions(
    const SurfaceTopology& topology, const WorldWrap& wrap, double eyeX,
    double eyeZ, double range, int widthRegions, int heightRegions, int tiles) {
    std::vector<RegionCandidate> all;
    const int64_t reach = int64_t(std::ceil(range / tiles)) + 1;
    const double slack = tiles * 0.71;
    if (topology.isSphere()) {
        const int64_t ex = int64_t(std::floor(eyeX / tiles));
        const int64_t ez = int64_t(std::floor(eyeZ / tiles));
        for (int64_t dz = -reach; dz <= reach; ++dz)
            for (int64_t dx = -reach; dx <= reach; ++dx) {
                const int64_t sx = ex + dx, sz = ez + dz;
                const RegionImage image = topology.canonicalRegion(sx, sz);
                const Vec2u q{unsigned(image.canonicalX),
                              unsigned(image.canonicalZ)};
                const double cx = (double(sx) + 0.5) * tiles - eyeX;
                const double cz = (double(sz) + 0.5) * tiles - eyeZ;
                all.push_back({std::sqrt(cx * cx + cz * cz), q});
            }
    } else {
        const int64_t ex = int64_t(
            std::floor((wrap.enabled() ? wrap.wrapX(eyeX) : eyeX) / tiles));
        const int64_t ez = int64_t(std::floor(eyeZ / tiles));
        for (int64_t dz = -reach; dz <= reach; ++dz)
            for (int64_t dx = -reach; dx <= reach; ++dx) {
                int64_t rz = ez + dz;
                int64_t rx = ex + dx;
                if (wrap.wrapsZ())
                    rz = wrap.wrapRegionZ(rz);
                else if (rz < 0 || rz >= heightRegions)
                    continue;
                if (wrap.enabled())
                    rx = wrap.wrapRegion(rx);
                else if (rx < 0 || rx >= widthRegions)
                    continue;
                const double cx = wrap.deltaX((rx + 0.5) * tiles, eyeX);
                const double cz = wrap.wrapsZ()
                                      ? wrap.deltaZ((rz + 0.5) * tiles, eyeZ)
                                      : (rz + 0.5) * tiles - eyeZ;
                all.push_back({std::sqrt(cx * cx + cz * cz),
                               Vec2u{unsigned(rx), unsigned(rz)}});
            }
    }
    // One entry per canonical region, at its nearest signed image. Sorting
    // first matters on a sphere: the orbifold covering can name the same
    // canonical region at more than one nearby signed position.
    std::sort(all.begin(), all.end(), [](const auto& a, const auto& b) {
        return std::tie(a.distance, a.region.x, a.region.y) <
               std::tie(b.distance, b.region.x, b.region.y);
    });
    std::vector<RegionCandidate> out;
    std::unordered_set<Vec2u> seen;
    for (const auto& candidate : all) {
        if (candidate.distance - slack > range) continue;
        if (!seen.insert(candidate.region).second) continue;
        out.push_back(candidate);
    }
    return out;
}
