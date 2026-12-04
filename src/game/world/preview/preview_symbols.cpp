#include "world/preview/preview_symbols.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>

#include "core/measurement.hpp"

namespace preview_symbols {
namespace {

constexpr double JoinDistance = 1.6;  // tiles between two spans of one reach
constexpr int JoinBucketTiles = 8;    // covers JoinDistance with one ring
constexpr int IndexBucketTiles = WorldWrap::RegionSize;

bool samePoint(const RiverPoint& point, double x, double z) {
    return std::abs(double(point.x) - x) < 1e-3 &&
           std::abs(double(point.z) - z) < 1e-3;
}

int64_t floorDiv(double value, int64_t divisor) {
    return int64_t(std::floor(value / double(divisor)));
}

uint64_t bucketKey(int64_t x, int64_t z) {
    return (uint64_t(uint32_t(x)) << 32) | uint64_t(uint32_t(z));
}

int64_t bucketCount(int period) {
    return std::max<int64_t>(1, int64_t(period) / IndexBucketTiles);
}

struct StitchCancelled {};

struct JoinEndpoint {
    uint32_t path = 0;
    double x = 0.0;
    double z = 0.0;
};

}  // namespace

size_t LandmarkShape::bytes() const {
    return limbs.capacity() * sizeof(LandmarkLimb) +
           crowns.capacity() * sizeof(LandmarkCrown);
}

void RiverIndex::build(const std::vector<RiverPath>& paths, WorldWrap wrap,
                       const std::function<bool()>& cancelled) {
    buckets_.clear();
    wrap_ = wrap;
    valid_ = false;
    const int64_t countX =
        wrap.enabled() ? bucketCount(wrap.tiles) : int64_t(0);
    const int64_t countZ = wrap.wrapsZ() ? bucketCount(wrap.depth) : int64_t(0);

    const auto canonical = [](int64_t bucket, bool wraps, int64_t count) {
        return wraps ? WorldWrap::mod(bucket, count) : bucket;
    };

    for (uint32_t pathIndex = 0; pathIndex < paths.size(); ++pathIndex) {
        if (cancelled && (pathIndex & 255u) == 0 && cancelled()) {
            buckets_.clear();
            return;
        }
        const RiverPath& path = paths[pathIndex];
        if (path.points.size() < 2) continue;
        for (uint32_t segment = 0; segment + 1 < uint32_t(path.points.size());
             ++segment) {
            const RiverPoint& a = path.points[segment];
            const RiverPoint& b = path.points[segment + 1];
            int64_t bx0 = floorDiv(std::min(a.x, b.x), IndexBucketTiles);
            int64_t bx1 = floorDiv(std::max(a.x, b.x), IndexBucketTiles);
            int64_t bz0 = floorDiv(std::min(a.z, b.z), IndexBucketTiles);
            int64_t bz1 = floorDiv(std::max(a.z, b.z), IndexBucketTiles);
            if (countX > 0 && bx1 - bx0 + 1 > countX) {
                bx0 = 0;
                bx1 = countX - 1;
            }
            if (countZ > 0 && bz1 - bz0 + 1 > countZ) {
                bz0 = 0;
                bz1 = countZ - 1;
            }
            for (int64_t bz = bz0; bz <= bz1; ++bz) {
                const int64_t cz = canonical(bz, wrap.wrapsZ(), countZ);
                for (int64_t bx = bx0; bx <= bx1; ++bx) {
                    const int64_t cx = canonical(bx, wrap.enabled(), countX);
                    buckets_[preview_symbols::bucketKey(cx, cz)]
                        .spans.push_back({pathIndex, segment});
                }
            }
        }
    }
    valid_ = !buckets_.empty();
    anym::measure::count("preview river index buckets", buckets_.size());
}

void RiverIndex::query(double x0, double z0, double x1, double z1,
                       double marginTiles,
                       std::vector<RiverSpanRef>& out) const {
    out.clear();
    if (!valid_) return;
    int64_t bx0 = floorDiv(x0 - marginTiles, IndexBucketTiles);
    int64_t bx1 = floorDiv(x1 + marginTiles, IndexBucketTiles);
    int64_t bz0 = floorDiv(z0 - marginTiles, IndexBucketTiles);
    int64_t bz1 = floorDiv(z1 + marginTiles, IndexBucketTiles);
    const int64_t countX =
        wrap_.enabled() ? bucketCount(wrap_.tiles) : int64_t(0);
    const int64_t countZ =
        wrap_.wrapsZ() ? bucketCount(wrap_.depth) : int64_t(0);
    if (countX > 0 && bx1 - bx0 + 1 > countX) {
        bx0 = 0;
        bx1 = countX - 1;
    }
    if (countZ > 0 && bz1 - bz0 + 1 > countZ) {
        bz0 = 0;
        bz1 = countZ - 1;
    }

    for (int64_t bz = bz0; bz <= bz1; ++bz) {
        const int64_t cz = wrap_.wrapsZ() ? WorldWrap::mod(bz, countZ) : bz;
        for (int64_t bx = bx0; bx <= bx1; ++bx) {
            const int64_t cx =
                wrap_.enabled() ? WorldWrap::mod(bx, countX) : bx;
            const auto found =
                buckets_.find(preview_symbols::bucketKey(cx, cz));
            if (found == buckets_.end()) continue;
            out.insert(out.end(), found->second.spans.begin(),
                       found->second.spans.end());
        }
    }

    std::sort(out.begin(), out.end(),
              [](const RiverSpanRef& a, const RiverSpanRef& b) {
                  if (a.path != b.path) return a.path < b.path;
                  return a.segment < b.segment;
              });
    out.erase(std::unique(out.begin(), out.end()), out.end());
    anym::measure::count("preview river index queries");
    anym::measure::count("preview river index refs", out.size());
}

size_t RiverIndex::bytes() const {
    size_t total = 0;
    for (const auto& [key, bucket] : buckets_) {
        (void)key;
        total += sizeof(key) + sizeof(bucket) +
                 bucket.spans.capacity() * sizeof(RiverSpanRef);
    }
    return total;
}

void LandmarkIndex::build(const std::vector<LandmarkTree>& marks,
                          WorldWrap wrap) {
    buckets_.clear();
    wrap_ = wrap;
    maxRadius_ = 0.0;
    const int64_t countX =
        wrap.enabled() ? bucketCount(wrap.tiles) : int64_t(0);
    const int64_t countZ = wrap.wrapsZ() ? bucketCount(wrap.depth) : int64_t(0);
    for (uint32_t index = 0; index < marks.size(); ++index) {
        const LandmarkTree& mark = marks[index];
        int64_t bx = floorDiv(mark.x, IndexBucketTiles);
        int64_t bz = floorDiv(mark.z, IndexBucketTiles);
        if (countX > 0) bx = WorldWrap::mod(bx, countX);
        if (countZ > 0) bz = WorldWrap::mod(bz, countZ);
        const float reach =
            std::max(mark.radius, .85f * mark.height + .42f * mark.radius);
        buckets_[bucketKey(bx, bz)].push_back({index, mark.x, mark.z, reach});
        maxRadius_ = std::max(maxRadius_, double(reach));
    }
    valid_ = !buckets_.empty();
}

void LandmarkIndex::query(double x0, double z0, double x1, double z1,
                          std::vector<uint32_t>& out) const {
    out.clear();
    if (!valid_) return;
    const double margin = maxRadius_ + double(IndexBucketTiles);
    int64_t bx0 = floorDiv(x0 - margin, IndexBucketTiles);
    int64_t bx1 = floorDiv(x1 + margin, IndexBucketTiles);
    int64_t bz0 = floorDiv(z0 - margin, IndexBucketTiles);
    int64_t bz1 = floorDiv(z1 + margin, IndexBucketTiles);
    const int64_t countX =
        wrap_.enabled() ? bucketCount(wrap_.tiles) : int64_t(0);
    const int64_t countZ =
        wrap_.wrapsZ() ? bucketCount(wrap_.depth) : int64_t(0);
    if (countX > 0 && bx1 - bx0 + 1 > countX) {
        bx0 = 0;
        bx1 = countX - 1;
    }
    if (countZ > 0 && bz1 - bz0 + 1 > countZ) {
        bz0 = 0;
        bz1 = countZ - 1;
    }
    const double centerX = 0.5 * (x0 + x1);
    const double centerZ = 0.5 * (z0 + z1);

    for (int64_t bz = bz0; bz <= bz1; ++bz) {
        const int64_t cz = wrap_.wrapsZ() ? WorldWrap::mod(bz, countZ) : bz;
        for (int64_t bx = bx0; bx <= bx1; ++bx) {
            const int64_t cx =
                wrap_.enabled() ? WorldWrap::mod(bx, countX) : bx;
            const auto found =
                buckets_.find(preview_symbols::bucketKey(cx, cz));
            if (found == buckets_.end()) continue;
            for (const Entry& entry : found->second) {
                const double x =
                    wrap_.enabled() ? wrap_.imageX(entry.x, centerX) : entry.x;
                const double z =
                    wrap_.wrapsZ() ? wrap_.imageZ(entry.z, centerZ) : entry.z;
                const double radius = double(entry.radius);
                if (x + radius < x0 || x - radius > x1 || z + radius < z0 ||
                    z - radius > z1)
                    continue;
                out.push_back(entry.mark);
            }
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
}

size_t LandmarkIndex::bytes() const {
    size_t total = 0;
    for (const auto& [key, entries] : buckets_) {
        (void)key;
        total +=
            sizeof(key) + sizeof(entries) + entries.capacity() * sizeof(Entry);
    }
    return total;
}

void Data::queryRivers(double x0, double z0, double x1, double z1,
                       double marginTiles,
                       std::vector<RiverSpanRef>& out) const {
    riverIndex.query(x0, z0, x1, z1, marginTiles, out);
    if (out.empty()) return;
    const double centerX = 0.5 * (x0 + x1);
    const double centerZ = 0.5 * (z0 + z1);
    const double expandedX0 = x0 - marginTiles;
    const double expandedX1 = x1 + marginTiles;
    const double expandedZ0 = z0 - marginTiles;
    const double expandedZ1 = z1 + marginTiles;
    out.erase(
        std::remove_if(
            out.begin(), out.end(),
            [&](const RiverSpanRef& ref) {
                if (ref.path >= rivers.size()) return true;
                const RiverPath& path = rivers[ref.path];
                if (size_t(ref.segment) + 1 >= path.points.size()) return true;
                const RiverPoint& a = path.points[ref.segment];
                const RiverPoint& b = path.points[ref.segment + 1];
                const double midX = 0.5 * (double(a.x) + double(b.x));
                const double midZ = 0.5 * (double(a.z) + double(b.z));
                const double shiftX =
                    spatialWrap.enabled()
                        ? spatialWrap.imageX(midX, centerX) - midX
                        : 0.0;
                const double shiftZ =
                    spatialWrap.wrapsZ()
                        ? spatialWrap.imageZ(midZ, centerZ) - midZ
                        : 0.0;
                const double minX = std::min(double(a.x), double(b.x)) + shiftX;
                const double maxX = std::max(double(a.x), double(b.x)) + shiftX;
                const double minZ = std::min(double(a.z), double(b.z)) + shiftZ;
                const double maxZ = std::max(double(a.z), double(b.z)) + shiftZ;
                return maxX < expandedX0 || minX > expandedX1 ||
                       maxZ < expandedZ0 || minZ > expandedZ1;
            }),
        out.end());
}

// Independent path joining for published reach spans. Joining boundary or
// river segments into continuous paths while preserving branches and endpoints
// was inspired by Choochoo's FantasyMapGenerator (Terrain/Terrain.cs, revision
// ddc5305); no upstream code is copied. See THIRD-PARTY-NOTICES.md.
std::vector<RiverPath> stitchRiverPathsFrom(
    const RiverSegmentSource& source, WorldWrap wrap, StitchStats* statsOut,
    const std::function<bool()>& cancelled) {
    anym::measure::ScopedPhase phase("Preview symbols/stitch rivers");
    StitchStats stats;
    std::vector<RiverPath> paths;
    if (!source) {
        if (statsOut) *statsOut = stats;
        return paths;
    }

    const int64_t countX =
        wrap.enabled() ? std::max<int64_t>(1, wrap.tiles / JoinBucketTiles) : 0;
    const int64_t countZ =
        wrap.wrapsZ() ? std::max<int64_t>(1, wrap.depth / JoinBucketTiles) : 0;
    const auto canonicalBucket = [](int64_t bucket, bool wraps, int64_t count) {
        return wraps ? WorldWrap::mod(bucket, count) : bucket;
    };
    const auto bucketIndex = [](double value) {
        return int64_t(std::floor(value / double(JoinBucketTiles)));
    };

    std::unordered_map<uint64_t, std::vector<JoinEndpoint>> open;
    open.reserve(1024);

    const auto removeEndpoint = [&](uint32_t pathIndex) {
        if (paths[pathIndex].points.empty()) return;
        const RiverPoint& point = paths[pathIndex].points.back();
        int64_t bx =
            canonicalBucket(bucketIndex(point.x), wrap.enabled(), countX);
        int64_t bz =
            canonicalBucket(bucketIndex(point.z), wrap.wrapsZ(), countZ);
        auto found = open.find(bucketKey(bx, bz));
        if (found == open.end()) return;
        auto& entries = found->second;
        entries.erase(std::remove_if(entries.begin(), entries.end(),
                                     [pathIndex](const JoinEndpoint& entry) {
                                         return entry.path == pathIndex;
                                     }),
                      entries.end());
        if (entries.empty()) open.erase(found);
    };

    const auto insertEndpoint = [&](uint32_t pathIndex) {
        if (paths[pathIndex].points.empty()) return;
        const RiverPoint& point = paths[pathIndex].points.back();
        int64_t bx =
            canonicalBucket(bucketIndex(point.x), wrap.enabled(), countX);
        int64_t bz =
            canonicalBucket(bucketIndex(point.z), wrap.wrapsZ(), countZ);
        open[bucketKey(bx, bz)].push_back(
            {pathIndex, double(point.x), double(point.z)});
    };

    const auto findTarget = [&](uint32_t reach, double x,
                                double z) -> uint32_t {
        int64_t bx = canonicalBucket(bucketIndex(x), wrap.enabled(), countX);
        int64_t bz = canonicalBucket(bucketIndex(z), wrap.wrapsZ(), countZ);
        uint32_t bestPath = std::numeric_limits<uint32_t>::max();
        double bestDistance = JoinDistance;
        for (int dz = -1; dz <= 1; ++dz) {
            const int64_t cz = canonicalBucket(bz + dz, wrap.wrapsZ(), countZ);
            for (int dx = -1; dx <= 1; ++dx) {
                const int64_t cx =
                    canonicalBucket(bx + dx, wrap.enabled(), countX);
                const auto found = open.find(bucketKey(cx, cz));
                if (found == open.end()) continue;
                ++stats.bucketProbes;
                for (const JoinEndpoint& entry : found->second) {
                    const RiverPath& path = paths[entry.path];
                    if (path.reach != reach || path.points.empty()) continue;
                    // A bucket can briefly hold an endpoint that was already
                    // extended; validate against the live polyline.
                    if (!samePoint(path.points.back(), entry.x, entry.z))
                        continue;
                    ++stats.endpointComparisons;
                    const double deltaX =
                        wrap.enabled() ? wrap.deltaX(x, entry.x) : x - entry.x;
                    const double deltaZ =
                        wrap.wrapsZ() ? wrap.deltaZ(z, entry.z) : z - entry.z;
                    const double distance = std::hypot(deltaX, deltaZ);
                    if (distance < bestDistance ||
                        (distance == bestDistance && entry.path < bestPath)) {
                        bestDistance = distance;
                        bestPath = entry.path;
                    }
                }
            }
        }
        return bestPath;
    };

    const auto process = [&](const RiverSegmentInput& segment) {
        if (segment.reach == 0) return;
        if (cancelled && cancelled()) throw StitchCancelled{};
        ++stats.spans;
        const double fromX = segment.fromX;
        const double fromZ = segment.fromZ;

        uint32_t target = findTarget(segment.reach, fromX, fromZ);
        if (target == std::numeric_limits<uint32_t>::max()) {
            RiverPath path;
            path.reach = segment.reach;
            path.points.push_back(
                {float(fromX), float(fromZ), segment.radius0 * 2.0f});
            paths.push_back(std::move(path));
            target = uint32_t(paths.size() - 1);
        } else {
            removeEndpoint(target);
        }

        // Project this span's start onto the unwrapped polyline. A gap of a
        // fraction of a tile after rounding becomes a short bridge; a seam
        // copy of the same point adds nothing.
        RiverPoint& last = paths[target].points.back();
        const double startDeltaX = wrap.enabled()
                                       ? wrap.deltaX(fromX, double(last.x))
                                       : fromX - double(last.x);
        const double startDeltaZ = wrap.wrapsZ()
                                       ? wrap.deltaZ(fromZ, double(last.z))
                                       : fromZ - double(last.z);
        const double startX = double(last.x) + startDeltaX;
        const double startZ = double(last.z) + startDeltaZ;
        if (std::hypot(startDeltaX, startDeltaZ) > 1e-3)
            paths[target].points.push_back(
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
        if (!samePoint(paths[target].points.back(), x, z))
            paths[target].points.push_back(
                {float(x), float(z), segment.radius1 * 2.0f});
        insertEndpoint(target);
    };

    try {
        source(process);
    } catch (const StitchCancelled&) {
        // The owner discards a cancelled atlas; return what is coherent.
    }

    stats.paths = paths.size();
    phase.addWork(stats.endpointComparisons);
    anym::measure::count("river stitch endpoint comparisons",
                         stats.endpointComparisons);
    anym::measure::count("river stitch bucket probes", stats.bucketProbes);
    anym::measure::count("river stitch spans", stats.spans);
    anym::measure::count("river stitch paths", paths.size());
    if (statsOut) *statsOut = stats;
    return paths;
}

std::vector<RiverPath> stitchRiverPaths(
    std::span<const RiverSegmentInput> segments, WorldWrap wrap,
    StitchStats* stats) {
    RiverSegmentSource source = [segments](const RiverSegmentSink& sink) {
        for (const RiverSegmentInput& segment : segments) sink(segment);
    };
    return stitchRiverPathsFrom(source, wrap, stats);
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
