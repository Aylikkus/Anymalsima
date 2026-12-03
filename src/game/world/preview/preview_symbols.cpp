#include "world/preview/preview_symbols.hpp"

#include <algorithm>
#include <cmath>

#include "core/measurement.hpp"

namespace preview_symbols {
namespace {

constexpr double JoinDistance = 1.6;  // tiles between two spans of one reach

bool samePoint(const RiverPoint& point, double x, double z) {
    return std::abs(double(point.x) - x) < 1e-3 &&
           std::abs(double(point.z) - z) < 1e-3;
}

}  // namespace

// Independent path joining for published reach spans. Joining boundary or
// river segments into continuous paths while preserving branches and endpoints
// was inspired by Choochoo's FantasyMapGenerator (Terrain/Terrain.cs, revision
// ddc5305); no upstream code is copied. See THIRD-PARTY-NOTICES.md.
std::vector<RiverPath> stitchRiverPaths(
    std::span<const RiverSegmentInput> segments, WorldWrap wrap) {
    anym::measure::ScopedPhase phase("Preview symbols/stitch rivers",
                                     segments.size());
    uint64_t endpointComparisons = 0;
    std::vector<RiverPath> paths;
    for (const auto& segment : segments) {
        if (segment.reach == 0) continue;
        const double fromX = segment.fromX;
        const double fromZ = segment.fromZ;

        RiverPath* target = nullptr;
        double best = JoinDistance;
        for (auto& path : paths) {
            if (path.reach != segment.reach || path.points.empty()) continue;
            ++endpointComparisons;
            const RiverPoint& end = path.points.back();
            const double dx = wrap.enabled() ? wrap.deltaX(fromX, double(end.x))
                                             : fromX - double(end.x);
            const double dz = wrap.wrapsZ() ? wrap.deltaZ(fromZ, double(end.z))
                                            : fromZ - double(end.z);
            const double distance = std::hypot(dx, dz);
            if (distance < best) {
                best = distance;
                target = &path;
            }
        }

        if (!target) {
            RiverPath path;
            path.reach = segment.reach;
            path.points.push_back(
                {float(fromX), float(fromZ), segment.radius0 * 2.0f});
            paths.push_back(std::move(path));
            target = &paths.back();
        }

        // Project this span's start onto the unwrapped polyline. A gap of a
        // fraction of a tile after rounding becomes a short bridge; a seam
        // copy of the same point adds nothing.
        RiverPoint& last = target->points.back();
        const double startDeltaX = wrap.enabled()
                                       ? wrap.deltaX(fromX, double(last.x))
                                       : fromX - double(last.x);
        const double startDeltaZ = wrap.wrapsZ()
                                       ? wrap.deltaZ(fromZ, double(last.z))
                                       : fromZ - double(last.z);
        const double startX = double(last.x) + startDeltaX;
        const double startZ = double(last.z) + startDeltaZ;
        if (std::hypot(startDeltaX, startDeltaZ) > 1e-3)
            target->points.push_back(
                {float(startX), float(startZ), segment.radius0 * 2.0f});

        const double dx =
            wrap.enabled()
                ? wrap.deltaX(double(segment.toX), double(segment.fromX))
                : double(segment.toX) - double(segment.fromX);
        const double dz =
            wrap.wrapsZ()
                ? wrap.deltaZ(double(segment.toZ), double(segment.fromZ))
                : double(segment.toZ) - double(segment.fromZ);
        const double x = startX + dx;
        const double z = startZ + dz;
        if (!samePoint(target->points.back(), x, z))
            target->points.push_back(
                {float(x), float(z), segment.radius1 * 2.0f});
    }
    phase.addWork(endpointComparisons);
    anym::measure::count("river stitch endpoint comparisons",
                         endpointComparisons);
    anym::measure::count("river stitch paths", paths.size());
    return paths;
}

double riverWidthPixels(float widthTiles, double pixelsPerRegion) {
    return double(widthTiles) * pixelsPerRegion / double(WorldWrap::RegionSize);
}

double riverCoverage(double widthPixels) {
    // Below the cutoff a reach is smaller than a stable subpixel stroke; near
    // one pixel it fades in, and from about 1.25 pixels it is solid.
    constexpr double Minimum = 0.35;
    constexpr double Full = 1.25;
    if (!(widthPixels > Minimum)) return 0.0;
    return std::clamp((widthPixels - Minimum) / (Full - Minimum), 0.0, 1.0);
}

}  // namespace preview_symbols
