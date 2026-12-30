#include "spatial.hpp"

#include <algorithm>
#include <utility>

#include "world/generation/soil_generator.hpp"
#include "world/world.hpp"

namespace features {
std::vector<bool> selectSites(const World& world, const Rule& rule,
                              const SiteTests& tests,
                              const std::function<bool()>& cancelled) {
    const auto& spec = *rule.spatial;
    const auto topology = world.topology();
    const int w = world.width, h = world.height;
    const int radius = rule.footprint.radiusRegions;
    std::vector<bool> occupied(world.regions.size()),
        writes(world.regions.size());
    // Signed offsets are in the owner's chart. A small world can project
    // several offsets onto one region. Test every image, write each ID once.
    auto footprint = [&](size_t owner, auto visit) {
        const int x = int(owner % w), z = int(owner / w);
        for (int dz = -radius; dz <= radius; ++dz)
            for (int dx = -radius; dx <= radius; ++dx) {
                if (spec.disc && dx * dx + dz * dz > radius * radius) continue;
                auto image = topology.canonicalRegion(x + dx, z + dz);
                if (image.canonicalZ < 0 || image.canonicalZ >= h) return false;
                const size_t i =
                    size_t(image.canonicalZ) * w + image.canonicalX;
                if (!visit(i, image.turn)) return false;
            }
        return true;
    };
    auto available = [&](size_t i, SurfaceTurn turn) {
        return !occupied[i] && (!spec.excludeIf || !tests.excluded(i, turn));
    };
    auto accept = [&](size_t owner) {
        footprint(owner, [&](size_t i, SurfaceTurn) {
            occupied[i] = true;
            if (spec.members || owner == i) writes[i] = true;
            return true;
        });
    };

    // Lower rolls win within a cell. Exact ties use canonical z then x,
    // including the global fallback across cells of unequal size.
    using Rank = std::pair<double, size_t>;
    std::optional<Rank> fallback;
    bool placed = false;
    const int stride = std::max(1, spec.cell);
    for (int z0 = 0; z0 < h; z0 += stride) {
        if (cancelled && cancelled()) return {};
        for (int x0 = 0; x0 < w; x0 += stride) {
            std::optional<Rank> best;
            for (int z = z0; z < std::min(z0 + stride, h); ++z)
                for (int x = x0; x < std::min(x0 + stride, w); ++x) {
                    const size_t i = size_t(z) * w + x;
                    if (occupied[i] || !tests.eligible(i)) continue;
                    const double score =
                        rule.roll
                            ? SoilGenerator::unit(
                                  x, z,
                                  world.featureContext->seed ^ rule.roll->salt)
                            : 0.;
                    Rank rank{score, i};
                    const bool passes = !rule.roll || score < rule.roll->below;
                    if (!passes && (!spec.fallback || placed)) continue;
                    auto& winner = passes ? best : fallback;
                    if ((!winner || rank < *winner) && footprint(i, available))
                        winner = rank;
                }
            if (best) {
                accept(best->second);
                placed = true;
            }
        }
    }
    if (!placed && fallback) accept(fallback->second);
    return writes;
}
}  // namespace features
