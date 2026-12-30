#include <BS_thread_pool.hpp>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <map>
#include <numbers>
#include <numeric>
#include <queue>
#include <unordered_set>
#include <utility>

#include "core/measurement.hpp"
#include "world/generation/features/landform_program.hpp"
#include "world/generation/terrain_sampler.hpp"
#include "world/hydrology/generated_hydrology.hpp"

namespace {
constexpr float BankWidth = 3;
constexpr int RiverFillAllowance = 2;
constexpr int ProfileWindow = 32;
constexpr unsigned SpringUnits = 8;

uint64_t bucketKey(int x, int z) {
    return (uint64_t(unsigned(z)) << 32) | unsigned(x);
}

struct Projection {
    float t, distance;
};

Projection project(double x, double z, Vec2i from, Vec2i to, int periodX,
                   int periodZ) {
    const float dx = to.x - from.x, dz = to.y - from.y;
    double offsetX = x - from.x;
    if (periodX > 0 && (offsetX < -periodX * .5 || offsetX >= periodX * .5))
        offsetX = WorldWrap::deltaf(x, from.x, periodX);
    double offsetZ = z - from.y;
    if (periodZ > 0 && (offsetZ < -periodZ * .5 || offsetZ >= periodZ * .5))
        offsetZ = WorldWrap::deltaf(z, from.y, periodZ);
    const float px = offsetX, pz = offsetZ;
    const float t =
        std::clamp((dx * px + dz * pz) / (dx * dx + dz * dz), 0.f, 1.f);
    // Coordinates are bounded by the atlas, so squared tile distances
    // cannot overflow. Avoid the general-purpose hypot in this inner loop.
    const float xGap = px - dx * t, zGap = pz - dz * t;
    return {t, std::sqrt(xGap * xGap + zGap * zGap)};
}

double pointSegmentDistanceSq(double px, double pz, double ax, double az,
                              double bx, double bz) {
    const double dx = bx - ax, dz = bz - az;
    const double length2 = dx * dx + dz * dz;
    const double t =
        length2 > 0
            ? std::clamp(((px - ax) * dx + (pz - az) * dz) / length2, 0.0, 1.0)
            : 0.0;
    const double qx = ax + t * dx - px;
    const double qz = az + t * dz - pz;
    return qx * qx + qz * qz;
}

double pointRectDistanceSq(double px, double pz, double x0, double z0,
                           double x1, double z1) {
    const double dx = px < x0 ? x0 - px : (px > x1 ? px - x1 : 0.0);
    const double dz = pz < z0 ? z0 - pz : (pz > z1 ? pz - z1 : 0.0);
    return dx * dx + dz * dz;
}

bool segmentIntersectsRect(double ax, double az, double bx, double bz,
                           double x0, double z0, double x1, double z1) {
    double t0 = 0.0, t1 = 1.0;
    const double dx = bx - ax, dz = bz - az;
    const auto clip = [&](double p, double q) {
        if (p == 0.0) return q >= 0.0;
        const double r = q / p;
        if (p < 0.0) {
            if (r > t1) return false;
            if (r > t0) t0 = r;
        } else {
            if (r < t0) return false;
            if (r < t1) t1 = r;
        }
        return true;
    };
    return clip(-dx, ax - x0) && clip(dx, x1 - ax) && clip(-dz, az - z0) &&
           clip(dz, z1 - az);
}

// Squared distance between a segment and an axis-aligned rectangle. The river
// index only needs buckets whose rectangle comes within the span's query
// reach; keeping every corner of the padded bounding box multiplied the index
// entries by three to six on large worlds.
double segmentRectDistanceSq(double ax, double az, double bx, double bz,
                             double x0, double z0, double x1, double z1) {
    if (segmentIntersectsRect(ax, az, bx, bz, x0, z0, x1, z1)) return 0.0;
    double best = std::min(pointRectDistanceSq(ax, az, x0, z0, x1, z1),
                           pointRectDistanceSq(bx, bz, x0, z0, x1, z1));
    for (const double cx : {x0, x1})
        for (const double cz : {z0, z1})
            best =
                std::min(best, pointSegmentDistanceSq(cx, cz, ax, az, bx, bz));
    return best;
}
}  // namespace

void GeneratedHydrology::indexDeltas() {
    deltaIndex.clear();
    deltaRegions.assign(
        size_t(std::max(0, width)) * size_t(std::max(0, height)), uint8_t{0});
    const auto markRegion = [&](double x, double z) {
        const int r = regionAt(int(std::floor(x)), int(std::floor(z)));
        if (r >= 0 && size_t(r) < deltaRegions.size()) deltaRegions[r] = 1;
    };
    for (uint32_t i = 0; i < deltas.size(); ++i) {
        const auto& delta = deltas[i];
        if (!delta.outlets.empty() &&
            generatorVersion < WorldMeta::DeltaShoalVersion)
            continue;
        for (int step = 0; step <= 8; ++step) {
            const double u = step / 8.0;
            markRegion(delta.x + delta.dirX * delta.length * u,
                       delta.z + delta.dirZ * delta.length * u);
        }
        const bool wide = generatorVersion >= WorldMeta::WideRiverVersion;
        const int pad = int(std::ceil(delta.length +
                                      delta.halfWidth * (wide ? 2.0 : 1.0))) +
                        (wide ? 8 : 4);
        const int x0 = int(std::floor(delta.x)) - pad;
        const int x1 = int(std::ceil(delta.x)) + pad;
        int z0 = int(std::floor(delta.z)) - pad;
        int z1 = int(std::ceil(delta.z)) + pad;
        if (!wrapZ) {
            z0 = std::max(0, z0);
            z1 = std::min(height * Side - 1, z1);
        }
        for (int z = z0; z <= z1;
             z += RiverIndexBucket - int(WorldWrap::mod(z, RiverIndexBucket)))
            for (int x = x0; x <= x1;
                 x +=
                 RiverIndexBucket - int(WorldWrap::mod(x, RiverIndexBucket))) {
                const auto sample = canonicalTile({x, z});
                const int bx =
                    int(WorldWrap::mod(sample.x, periodX())) / RiverIndexBucket;
                const int bz =
                    (wrapZ ? int(WorldWrap::mod(sample.y, height * Side))
                           : sample.y) /
                    RiverIndexBucket;
                auto& entries = deltaIndex[bucketKey(bx, bz)];
                if (entries.empty() || entries.back() != i)
                    entries.push_back(i);
            }
    }
}

bool GeneratedHydrology::inDeltaRegion(int x, int z) const {
    if (deltaRegions.empty()) return false;
    const int region = regionAt(x, z);
    return region >= 0 && size_t(region) < deltaRegions.size() &&
           deltaRegions[size_t(region)] != 0;
}

const std::vector<uint32_t>* GeneratedHydrology::deltasAt(int x, int z) const {
    if (deltaIndex.empty()) return nullptr;
    if (isSphere()) {
        const auto tile = canonicalTile({x, z});
        x = tile.x;
        z = tile.y;
    }
    if (wrapZ)
        z = int(WorldWrap::mod(z, height * Side));
    else if (z < 0 || z >= height * Side)
        return nullptr;
    const auto key =
        bucketKey(int(WorldWrap::mod(x, periodX())) / RiverIndexBucket,
                  z / RiverIndexBucket);
    const auto it = deltaIndex.find(key);
    return it == deltaIndex.end() ? nullptr : &it->second;
}

const std::vector<uint32_t>* GeneratedHydrology::spansAt(int x, int z) const {
    if (isSphere()) {
        const auto& index = spansCanonical_ ? riverIndex : signedRiverIndex;
        if (index.empty()) return nullptr;
        const int bx = int(std::floor(double(x) / RiverIndexBucket));
        const int bz = int(std::floor(double(z) / RiverIndexBucket));
        const auto it = index.find(bucketKey(bx, bz));
        return it == index.end() ? nullptr : &it->second;
    }
    if (riverIndex.empty()) return nullptr;
    if (wrapZ) {
        z = int(WorldWrap::mod(z, height * Side));
    } else if (z < 0 || z >= height * Side) {
        return nullptr;
    }
    const auto key =
        bucketKey(int(WorldWrap::mod(x, width * Side)) / RiverIndexBucket,
                  z / RiverIndexBucket);
    const auto it = riverIndex.find(key);
    return it == riverIndex.end() ? nullptr : &it->second;
}

std::vector<GeneratedHydrology::RiverPreviewSegment>
GeneratedHydrology::previewRiverSegments() const {
    std::vector<RiverPreviewSegment> out;
    out.reserve(spans.size());
    for (const auto& span : spans) {
        const Vec2i from = span.from();
        const Vec2i to = span.to();
        out.push_back({from.x, from.y, to.x, to.y, span.radius0(),
                       span.radius1(), span.reach});
    }
    return out;
}

std::optional<GeneratedHydrology::Channel> GeneratedHydrology::riverAt(
    int x, int z, Vec2i* station) const {
    if (isSphere() && spansCanonical_) {
        const auto canonical = canonicalTile({x, z});
        x = canonical.x;
        z = canonical.y;
    }
    const auto* candidates = spansAt(x, z);
    if (!candidates) return {};
    std::optional<Channel> result;
    float best = std::numeric_limits<float>::infinity();
    const int deltaSurface =
        !deltas.empty() && generatorVersion < WorldMeta::CertifiedDeltaVersion
            ? deltaSurfaceAt(x, z)
            : -1;
    const bool wideRivers = generatorVersion >= WorldMeta::WideRiverVersion;
    const bool deltaArea =
        !wideRivers && !deltas.empty() && inDeltaRegion(x, z);
    // Dense bends can put hundreds of spans in one bucket. Only the
    // winning projection needs a station, cross section and flow vector.
    const Span* winner = nullptr;
    Projection nearest{};
    const bool sphere = isSphere();
    for (uint32_t i : *candidates) {
        const auto& span = spans[i];
        const Vec2i from = span.from();
        const Vec2i to = span.to();
        Projection p{};
        if (sphere) {
            const float radius0 = span.radius0();
            const float radius1 = span.radius1();
            const float pad =
                std::min(best, std::max(radius0, radius1) + BankWidth);
            const float dx = float(span.deltaX), dz = float(span.deltaZ);
            const float px = float(x - from.x), pz = float(z - from.y);
            if (std::abs(px) > pad + std::abs(dx) ||
                std::abs(pz) > pad + std::abs(dz))
                continue;
            const float t =
                std::clamp((dx * px + dz * pz) / (dx * dx + dz * dz), 0.f, 1.f);
            const float gx = px - dx * t, gz = pz - dz * t;
            const float distance2 = gx * gx + gz * gz;
            const float radius = std::lerp(radius0, radius1, t);
            const float limit = radius + BankWidth;
            if (distance2 > limit * limit) continue;
            p = {t, std::sqrt(distance2)};
        } else {
            p = project(x, z, from, to, width * Side, height * Side);
        }
        const float radius = std::lerp(span.radius0(), span.radius1(), p.t);
        if (p.distance > radius + BankWidth) continue;
        // Wet channel cores take precedence over another channel's bank.
        const float priority =
            p.distance <= radius
                ? p.distance
                : p.distance + (wideRivers ? MaxRiverWidth : 32);
        if (priority >= best) continue;
        best = priority;
        winner = &span;
        nearest = p;
        if (best == 0.f) break;
    }
    if (!winner) return {};
    {
        const auto& span = *winner;
        const Vec2i from = span.from(), to = span.to();
        const auto p = nearest;
        const float radius = std::lerp(span.radius0(), span.radius1(), p.t);
        if (station) {
            const int steps = std::max(std::abs(int(span.deltaX)),
                                       std::abs(int(span.deltaZ)));
            const double u = std::round(p.t * steps) / steps;
            *station = {from.x + int(std::lround(u * span.deltaX)),
                        from.y + int(std::lround(u * span.deltaZ))};
        }
        const bool fall = span.level0 - span.level1 >= MinFallDrop;
        const float t = fall ? (p.t < .5f ? 0.f : 1.f) : p.t;
        int level = int(std::round(std::lerp(span.level0, span.level1, t)));
        // All channels inside a delta share the fan's falling surface. The
        // trunk profile can still carry a local step, which used to leave a
        // wall of water where a side branch or the main mouth met the sea.
        if (deltaSurface >= 0) level = std::min(level, deltaSurface);
        // New channels have a shallow shelf around the wetted edge.
        const float deepRadius = naturalProfiles ? .88f * radius : radius;
        const float across = std::min(1.f, p.distance / deepRadius);
        const float centerDepth = std::lerp(span.depth0, span.depth1, t);
        int depth =
            std::max(1, int(std::round(centerDepth * (1 - across * across))));
        // A delta is shallow throughout, including the trunk where it starts
        // to split; a deep parent cut would stand as a tall water column.
        if (deltaSurface >= 0 || deltaArea) depth = 1;
        const float dx = to.x - from.x, dz = to.y - from.y;
        const float length = std::hypot(dx, dz);
        result = Channel{{level, 0, span.reach, {dx / length, dz / length}},
                         level - depth - 1,
                         p.distance,
                         radius};
        result->water.riverDepth = uint8_t(
            deltaSurface >= 0 || deltaArea ? 1 : std::round(centerDepth));
        result->water.gradedRiver =
            generatorVersion >= WorldMeta::ContainedRiverVersion;
        if (result->water.gradedRiver) {
            result->water.topFill = 128;
        } else if (naturalProfiles) {
            const float grade = std::lerp(span.level0, span.level1, t) - level;
            // The bed gets shallower toward the banks, not the waterline.
            result->water.topFill =
                uint8_t(std::clamp(std::lround(255 * (.5f + grade)), 1l, 255l));
        }
    }
    if (result && result->water.gradedRiver) {
        const auto key =
            bucketKey(int(WorldWrap::mod(x, periodX())),
                      wrapZ ? int(WorldWrap::mod(z, periodZ())) : z);
        if (const auto grade = riverGrade.find(key);
            grade != riverGrade.end()) {
            result->bedY -= result->water.surfaceY - grade->second;
            result->water.surfaceY = grade->second;
        }
    }
    return result;
}

int GeneratedHydrology::bankTop(int x, int z) const {
    int top = -1;
    for (const auto& [dx, dz] :
         std::array<Vec2i, 4>{{{-1, 0}, {1, 0}, {0, -1}, {0, 1}}})
        if (const auto neighbor = riverAt(x + dx, z + dz);
            neighbor && neighbor->distance <= neighbor->radius)
            top = std::max(top, neighbor->water.topTile());
    return top;
}

int GeneratedHydrology::deltaSurfaceAt(double x, double z) const {
    const auto* candidates = deltasAt(int(std::floor(x)), int(std::floor(z)));
    if (!candidates) return -1;
    int surface = -1;
    const bool wideRivers = generatorVersion >= WorldMeta::WideRiverVersion;
    const int datum = wideRivers ? WaterSurface::SeaBoundary : SEA_LEVEL_Y;
    for (uint32_t i : *candidates) {
        const auto& delta = deltas[i];
        if (!delta.outlets.empty()) continue;
        const double dx = WorldWrap::deltaf(x, delta.x, periodX());
        const double dz = WorldWrap::deltaf(z, delta.z, periodZ());
        const double along = dx * delta.dirX + dz * delta.dirZ;
        // Extend the level clamp through the fan's seaward mouth. The reach
        // can continue several tiles past the first wet station; ending the
        // clamp at a fixed four-tile margin left the trunk at its old river
        // level just offshore and produced a vertical water wall there.
        if (along < -2.0 || along > delta.length + delta.halfWidth + 8.0)
            continue;
        const double across = -dx * delta.dirZ + dz * delta.dirX;
        const double t = std::clamp(along / delta.length, 0.0, 1.0);
        const double width =
            delta.halfWidth * (wideRivers ? 1.0 : .25 + .75 * t);
        if (std::abs(across) > width) continue;
        const double eased = t * t * (3.0 - 2.0 * t);
        const int level =
            std::max(datum, int(std::lround(std::lerp(double(delta.stage),
                                                      double(datum), eased))));
        surface = surface < 0 ? level : std::min(surface, level);
    }
    return surface;
}

bool GeneratedHydrology::inDeltaPlain(double x, double z) const {
    return deltaSurfaceAt(x, z) >= 0;
}

std::vector<uint32_t> GeneratedHydrology::DeltaFan::splitDischarge(
    uint32_t units) const {
    const auto total =
        std::accumulate(outlets.begin(), outlets.end(), uint32_t(0),
                        [](uint32_t sum, const DeltaOutlet& branch) {
                            return sum + branch.capacity;
                        });
    if (!total) return {};
    std::vector<uint32_t> split;
    split.reserve(outlets.size());
    uint32_t capacity = 0, assigned = 0;
    for (const auto& outlet : outlets) {
        capacity += outlet.capacity;
        const auto through = uint32_t(uint64_t(units) * capacity / total);
        split.push_back(through - assigned);
        assigned = through;
    }
    return split;
}

double GeneratedHydrology::carve(int x, int z, double originalY) const {
    const auto river = riverAt(x, z);
    const bool graded = generatorVersion >= WorldMeta::RiverOutletVersion;
    double bed = originalY;
    const bool core = river && river->distance <= river->radius;
    const int rim =
        river && !core && generatorVersion >= WorldMeta::ContainedRiverVersion
            ? bankTop(x, z)
            : -1;
    if (river) {
        bed = river->bedY;
        if (!core) {
            const double t = (river->distance - river->radius) / BankWidth;
            const bool blendBelowSurface =
                graded && generatorVersion < WorldMeta::GroundedSpringVersion;
            // Follow the fitted waterline instead of leaving a wall at
            // the provisional span height. Retain one block of clearance
            // for water arriving from the next higher step.
            double edge = river->water.topTile() - (blendBelowSurface ? 1 : 0);
            if (generatorVersion >= WorldMeta::LevelRiverVersion && rim >= 0)
                edge = std::min(edge, double(rim + 1));
            bed = std::lerp(edge, std::max(originalY, edge),
                            graded ? t * t * (3 - 2 * t) : t);
        }
        bed = std::clamp(bed, std::max(0., originalY - MaxRiverCut), originalY);
    }
    if (rim >= 0) {
        // Never let a provisional waterline raise its own sill during
        // fitting. Older worlds allow a small amount of bank fill.
        if (generatorVersion >= WorldMeta::IncisedRiverVersion)
            bed = std::max(bed, std::min(originalY, double(rim)));
        else if (rim <= std::floor(originalY) + RiverFillAllowance)
            bed = std::max(bed, double(rim));
    }
    if (boundedBanks && !graded) {
        if (core) {
            // Fill deeply eroded ground underneath the channel. Otherwise
            // the depth cap can cut dry holes into a flowing bed.
            bed = std::max(bed,
                           double(river->water.surfaceY - MaxRiverDepth - 1));
            if (bed >= river->water.topTile())
                bed = std::max(bed, double(bankTop(x, z)));
        } else {
            const auto high = riverCeilings.find(regionAt(x, z));
            // A neighbor can still reach this bank where the channel width
            // changes, even if the current point lies outside its own span.
            if (high != riverCeilings.end() && bed < high->second &&
                (river || hasChannel(x - 1, z - 1, x + 2, z + 2)))
                bed = std::max(bed, double(bankTop(x, z)));
        }
    }
    // The whole delta region uses the shallow distributary bed, including a
    // short trunk stretch inland of the drawn fan. Otherwise a deep parent
    // slot just above the fork still reads as a tall water column.
    const bool wideRivers = generatorVersion >= WorldMeta::WideRiverVersion;
    const bool deltaCore =
        generatorVersion < WorldMeta::CertifiedDeltaVersion && river &&
        river->distance <= river->radius &&
        (wideRivers ? inDeltaPlain(x, z) : inDeltaRegion(x, z));
    if (const auto* candidates = deltasAt(x, z)) {
        // A delta is an alluvial plain as well as several channels. Fill the
        // dry ground between distributaries up to one block above the local
        // stage; merely lowering high ground left natural pits below the
        // waterline, which read as tall standing water columns. The channel
        // core keeps its own bed and is unified below.
        const int datum = wideRivers ? WaterSurface::SeaBoundary : SEA_LEVEL_Y;
        for (uint32_t i : *candidates) {
            const auto& delta = deltas[i];
            if (!delta.outlets.empty()) {
                if (core || !river || river->water.reach != delta.reach)
                    continue;
                const auto tile = topology.canonicalTile(x, z);
                const auto image = topology.nearestTileImage(
                    tile.canonical, int64_t(delta.x), int64_t(delta.z));
                const double dx = image.unwrapped.x - delta.x;
                const double dz = image.unwrapped.z - delta.z;
                const double t =
                    (dx * delta.dirX + dz * delta.dirZ) / delta.length;
                const double across = -dx * delta.dirZ + dz * delta.dirX;
                if (t < .45 || t > 1.12 ||
                    std::abs(across) > .70 * delta.halfWidth)
                    continue;

                // Keep the original land between channels close to the
                // waterline, with the crest grading down toward the sea.
                const double crest = std::clamp(
                    river->water.topTile() +
                        std::clamp((1.04 - t) * 2.0, 0.0, 1.0),
                    std::max(0.0, originalY - MaxRiverCut), originalY);
                const double blend = std::clamp((t - .45) / .22, 0.0, 1.0);
                bed = std::lerp(bed, crest, blend * blend * (3 - 2 * blend));
                // A bar can continue over a shallow part of the shelf.
                // Deeper ocean stays open, and the central channel widths
                // determine the dry strip before deposition is considered.
                if (t >= .65 && t <= 1.04 &&
                    originalY >= river->water.topTile() - 1 &&
                    originalY < river->water.topTile())
                    return river->water.topTile();
                continue;
            }
            const double dx = WorldWrap::deltaf(x, delta.x, periodX());
            const double dz = WorldWrap::deltaf(z, delta.z, periodZ());
            const double along = dx * delta.dirX + dz * delta.dirZ;
            const double across = -dx * delta.dirZ + dz * delta.dirX;
            if (along < -2.0 || along > delta.length + 4.0) continue;
            const double t = std::clamp(along / delta.length, 0.0, 1.0);
            const double width =
                delta.halfWidth * (wideRivers ? 1.0 : .25 + .75 * t);
            if (std::abs(across) > width) continue;
            const double eased = t * t * (3.0 - 2.0 * t);
            const int surface = std::max(
                datum, int(std::lround(std::lerp(double(delta.stage),
                                                 double(datum), eased))));
            const double braid =
                (SoilGenerator::field(x, z, 9, delta.seed ^ 0x44454c54u,
                                      periodX(), periodZ()) -
                 .5) *
                .9;
            // The alluvial bank stands at least one whole block above the
            // integer water surface. A fractional bank at the same level
            // would floor to the water top and read as a sheet standing on
            // the plain.
            const double plain = std::max(double(SEA_LEVEL_Y + 1),
                                          surface + 1.0 + std::max(0.0, braid));
            if (!core) bed = std::max(bed, plain);
        }
    }
    // Delta channels are depositional, not incised: fill a low natural
    // pocket under the bed too, so the wetted column is a two-block branch
    // profile rather than a deep hole reaching several blocks down.
    if (deltaCore && river) bed = double(river->water.surfaceY - 2);
    if (bed == originalY) return originalY;
    const auto standing = standingWaterAt(x, z, int(originalY));
    if (graded ? standing.fills(standing.topTile(), int(originalY))
               : standing.wet())
        return originalY;
    return bed;
}

std::pair<int, WaterSurface> GeneratedHydrology::sampleRiverColumn(
    int x, int z) const {
    if (!spansAt(x, z)) return {-1, {}};
    return sampleColumn(x, z);
}

int GeneratedHydrology::sampleGround(int x, int z) const {
    if (isSphere() && generatorVersion >= WorldMeta::SphereWetlandVersion) {
        const auto tile = canonicalTile({x, z});
        x = tile.x;
        z = tile.y;
    }
    const int region = regionAt(x, z);
    if (region < 0) return -1;
    const auto data = terrain(region);
    const double original = TerrainSampler(data).surface(x, z);
    return int(std::floor(carve(x, z, original)));
}

std::pair<int, WaterSurface> GeneratedHydrology::sampleColumn(int x,
                                                              int z) const {
    const int groundY = sampleGround(x, z);
    if (groundY < 0) return {-1, {}};
    return {groundY, waterAt(x, z, groundY)};
}

bool GeneratedHydrology::springRockAt(int x, int y, int z) const {
    if (springRock.empty()) return false;
    if (isSphere()) {
        const auto canonical = canonicalTile({x, z});
        x = canonical.x;
        z = canonical.y;
    } else if (wrapZ) {
        z = int(WorldWrap::mod(z, height * Side));
    }
    const auto it = springRock.find(
        bucketKey(isSphere() ? x : int(WorldWrap::mod(x, width * Side)), z));
    return it != springRock.end() && it->second == y;
}

bool GeneratedHydrology::regionHasRiverWater(int region,
                                             RiverPreviewMask* preview) const {
    if (preview) preview->reset();
    if (!riverCeilings.contains(region)) return false;
    const int x0 = (region % width) * Side;
    const int z0 = (region / width) * Side;
    const auto data = terrain(region);
    TerrainSampler sampler(data, true);
    const auto wetAt = [&](int x, int z) {
        const auto channel = riverAt(x, z);
        if (!channel || channel->distance > channel->radius) return false;
        const int groundY = int(std::floor(carve(x, z, sampler.surface(x, z))));
        return waterAt(x, z, groundY).reach != 0;
    };
    static_assert(RiverBucket % RiverPreviewStep == 0);
    for (int dz = 0; dz < Side; dz += RiverPreviewStep)
        for (int dx = 0; dx < Side; dx += RiverPreviewStep) {
            const int left = x0 + dx, top = z0 + dz;
            if (!spansAt(left, top)) continue;
            bool wet = false;
            for (int z = top; z < top + RiverPreviewStep && !wet; ++z)
                for (int x = left; x < left + RiverPreviewStep && !wet; ++x)
                    wet = wetAt(x, z);
            if (!wet) continue;
            if (!preview) return true;
            preview->set(dz / RiverPreviewStep * RiverPreviewSide +
                         dx / RiverPreviewStep);
        }
    return preview && preview->any();
}

bool GeneratedHydrology::hasChannel(
    int x0, int z0, int x1, int z1,
    std::span<const uint32_t> reachFilter) const {
    if (riverIndex.empty() || x0 >= x1 || z0 >= z1) return false;
    const double cx = (double(x0) + x1 - 1) * .5;
    const double cz = (double(z0) + z1 - 1) * .5;
    const double half = std::hypot(x1 - x0 - 1, z1 - z0 - 1) * .5;
    for (int rz = z0; rz < z1;) {
        const int stepZ =
            RiverIndexBucket - int(WorldWrap::mod(rz, RiverIndexBucket));
        const int zLimit = std::min(z1, rz + stepZ);
        for (int rx = x0; rx < x1;) {
            const int stepX =
                RiverIndexBucket - int(WorldWrap::mod(rx, RiverIndexBucket));
            const int xLimit = std::min(x1, rx + stepX);
            if (riverCeilings.contains(regionAt(rx, rz)))
                for (int z = rz; z < zLimit; z += stepZ)
                    for (int x = rx; x < xLimit;
                         x +=
                         RiverIndexBucket - WorldWrap::mod(x, RiverIndexBucket))
                        if (const auto* candidates = spansAt(x, z))
                            for (uint32_t i : *candidates) {
                                const auto& s = spans[i];
                                if (!reachFilter.empty() &&
                                    std::find(reachFilter.begin(),
                                              reachFilter.end(),
                                              s.reach) == reachFilter.end())
                                    continue;
                                if (project(cx, cz, s.from(), s.to(),
                                            isSphere() ? 0 : width * Side,
                                            isSphere() ? 0 : height * Side)
                                        .distance <=
                                    std::max(s.radius0(), s.radius1()) +
                                        BankWidth + half)
                                    return true;
                            }
            rx = xLimit;
        }
        rz = zLimit;
    }
    return false;
}

int GeneratedHydrology::channelFloorLevel(int x, int z, int radius) const {
    int level = WORLD_HEIGHT_Y + 1;
    // Work scales with indexed segments, independent of the number of
    // terrain columns this coarse vertex represents.
    for (int rz = z - radius; rz < z + radius;
         rz += RiverIndexBucket - int(WorldWrap::mod(rz, RiverIndexBucket)))
        for (int rx = x - radius; rx < x + radius;
             rx += RiverIndexBucket - WorldWrap::mod(rx, RiverIndexBucket))
            if (const auto* entries = spansAt(rx, rz))
                for (uint32_t id : *entries) {
                    const auto& span = spans[id];
                    const auto p =
                        project(x - .5, z - .5, span.from(), span.to(),
                                isSphere() ? 0 : width * Side,
                                isSphere() ? 0 : height * Side);
                    if (p.distance <= std::max(span.radius0(), span.radius1()) +
                                          (radius - .5f) * 1.414214f)
                        level = std::min(level, int(span.level1));
                }
    return level <= WORLD_HEIGHT_Y ? level : -1;
}

void GeneratedHydrology::indexSpan(uint32_t id) {
    const auto& span = spans[id];
    const Vec2i from = span.from();
    const Vec2i to = span.to();
    const int pad =
        int(std::ceil(std::max(span.radius0(), span.radius1()) + BankWidth));
    const int x0 = std::min(from.x, to.x) - pad;
    int z0 = std::min(from.y, to.y) - pad;
    const int x1 = std::max(from.x, to.x) + pad;
    int z1 = std::max(from.y, to.y) + pad;
    if (!isSphere()) {
        if (!wrapZ) {
            z0 = std::max(0, z0);
            z1 = std::min(height * Side - 1, z1);
        }
    }
    const double reachSq = double(pad) * double(pad);
    const int bx0 = int(std::floor(double(x0) / RiverIndexBucket));
    const int bx1 = int(std::floor(double(x1) / RiverIndexBucket));
    const int bz0 = int(std::floor(double(z0) / RiverIndexBucket));
    const int bz1 = int(std::floor(double(z1) / RiverIndexBucket));
    auto& target =
        isSphere() && !spansCanonical_ ? signedRiverIndex : riverIndex;
    const int period = periodX();
    const auto wrap = [period](int x) {
        if (period <= 0) return x;
        return int(WorldWrap::mod(x, period));
    };
    const auto wrapY = [this](int z) {
        return wrapZ ? int(WorldWrap::mod(z, periodZ())) : z;
    };
    for (int bz = bz0; bz <= bz1; ++bz) {
        const double rz0 = double(bz) * RiverIndexBucket;
        const double rz1 = rz0 + RiverIndexBucket;
        for (int bx = bx0; bx <= bx1; ++bx) {
            const double rx0 = double(bx) * RiverIndexBucket;
            const double rx1 = rx0 + RiverIndexBucket;
            if (segmentRectDistanceSq(from.x, from.y, to.x, to.y, rx0, rz0, rx1,
                                      rz1) > reachSq)
                continue;
            const int qx = isSphere() ? int(rx0) : wrap(int(rx0));
            const int qz = isSphere() ? int(rz0) : wrapY(int(rz0));
            target[bucketKey(int(std::floor(double(qx) / RiverIndexBucket)),
                             int(std::floor(double(qz) / RiverIndexBucket)))]
                .push_back(id);
        }
    }

    // Ceilings are canonical because they are queried by chunk and LOD code.
    if (isSphere() && !spansCanonical_) return;
    for (int z = z0; z <= z1; z += Side - wrapY(z) % Side)
        for (int x = x0; x <= x1; x += Side - WorldWrap::mod(x, Side)) {
            auto& top = riverCeilings[regionAt(wrap(x), wrapY(z))];
            top = std::max(top, span.level0 - 1);
        }
}

void GeneratedHydrology::finalizeSpansForSphere() {
    if (!isSphere() || spansCanonical_) return;
    std::vector<Span> canonical;
    canonical.reserve(spans.size() * 2);
    for (const auto& span : spans) {
        const Vec2i from = span.from();
        const Vec2i to = span.to();
        const int dx = to.x - from.x;
        const int dz = to.y - from.y;
        const int steps = std::max(std::abs(dx), std::abs(dz));
        if (steps == 0) continue;
        bool havePrevious = false;
        Vec2i previous{};
        double previousT = 0.0;
        for (int step = 0; step <= steps; ++step) {
            const double t = double(step) / steps;
            const int x = int(std::lround(from.x + dx * t));
            const int z = int(std::lround(from.y + dz * t));
            const Vec2i point = canonicalTile({x, z});
            if (havePrevious) {
                const int ddx = point.x - previous.x;
                const int ddz = point.y - previous.y;
                if ((ddx || ddz) && std::abs(ddx) <= 1 && std::abs(ddz) <= 1) {
                    const auto lerpInt = [&](int a, int b, double u) {
                        return int(
                            std::lround(std::lerp(double(a), double(b), u)));
                    };
                    canonical.emplace_back(
                        previous, point,
                        lerpInt(span.level0, span.level1, previousT),
                        lerpInt(span.level0, span.level1, t),
                        lerpInt(span.depth0, span.depth1, previousT),
                        lerpInt(span.depth0, span.depth1, t),
                        float(std::lerp(double(span.radius0()),
                                        double(span.radius1()), previousT)),
                        float(std::lerp(double(span.radius0()),
                                        double(span.radius1()), t)),
                        span.reach);
                }
            }
            previous = point;
            previousT = t;
            havePrevious = true;
        }
    }
    spans = std::move(canonical);
    spansCanonical_ = true;
    riverIndex.clear();
    signedRiverIndex.clear();
    signedRiverIndex.rehash(0);
    riverCeilings.clear();
    springRock.clear();
    for (uint32_t i = 0; i < spans.size(); ++i) indexSpan(i);
    for (auto& reach : reaches) {
        reach.spring.tile = canonicalTile(reach.spring.tile);
        reach.outlet = canonicalTile(reach.outlet);
        if (reach.lakeSource)
            reach.lakeSource->tile = canonicalTile(reach.lakeSource->tile);
        for (auto& fall : reach.falls) {
            fall.lip = canonicalTile(fall.lip);
            fall.landing = canonicalTile(fall.landing);
        }
        if (!reach.lakeSource)
            springRock.emplace(
                bucketKey(reach.spring.tile.x, reach.spring.tile.y),
                reach.spring.rockY);
    }
    const std::vector<std::pair<uint64_t, size_t>> oldInflowTiles(
        lakeInflowTiles.begin(), lakeInflowTiles.end());
    lakeInflowTiles.clear();
    for (const auto& [key, inlet] : oldInflowTiles) {
        const int x = int(uint32_t(key));
        const int z = int(int32_t(uint32_t(key >> 32)));
        const Vec2i point = canonicalTile({x, z});
        lakeInflowTiles.try_emplace(bucketKey(point.x, point.y), inlet);
    }
    for (size_t i = 0; i < lakeInflows.size(); ++i) {
        auto& inlet = lakeInflows[i];
        const auto image = topology.canonicalTile(inlet.mouth.x, inlet.mouth.y);
        inlet.mouth = {image.canonical.x, image.canonical.z};
        if (image.turn == SurfaceTurn::Rotate180) {
            inlet.channel.water.flow.x = -inlet.channel.water.flow.x;
            inlet.channel.water.flow.y = -inlet.channel.water.flow.y;
        }
        lakeInflowTiles.try_emplace(bucketKey(inlet.mouth.x, inlet.mouth.y), i);
    }
}

bool GeneratedHydrology::buildReaches(const std::function<bool()>& cancelled,
                                      bool naturalRivers,
                                      bool connectLakeOutlets) {
    const auto& distributary = features::profiles(featureContext.get()).fan;
    const auto discharge = [](float strength) {
        return std::isfinite(strength) ? std::clamp(strength, 0.f, 512.f) : 0.f;
    };
    struct Station {
        Vec2i tile;
        int ground, level, depth;
        float radius;
        int bank = WORLD_HEIGHT_Y;
        bool landmark = false;
    };
    constexpr int SteepWindow = 8;
    constexpr int SteepDrop = 18;
    const bool drainageNetwork =
        generatorVersion >= WorldMeta::DrainageNetworkVersion;
    const bool graded = generatorVersion >= WorldMeta::RiverOutletVersion;
    const bool groundedSprings =
        generatorVersion >= WorldMeta::GroundedSpringVersion;
    const bool contained = generatorVersion >= WorldMeta::ContainedRiverVersion;
    const bool wideRivers = generatorVersion >= WorldMeta::WideRiverVersion;
    size_t reroutes = 0;
    size_t unresolved = 0;
    size_t blocked = 0;
    constexpr std::array<Vec2i, 4> sides{{{1, 0}, {0, 1}, {-1, 0}, {0, -1}}};
    const auto grade = [&](std::vector<Station>& profile, Reach& reach) {
        if (drainageNetwork) {
            // Work upstream from the real receiver. A short dip can be
            // held by the existing banks. If a saddle exceeds the cut or
            // bank limit, keep the connected downstream part of the route.
            const int sourceCap =
                reach.lakeSource ? profile.front().level : WORLD_HEIGHT_Y;
            const auto gradeEdge = [&](Station& up, const Station& down,
                                       bool lakeShore) {
                if (up.landmark) return false;
                const int slope = up.ground - down.ground;
                const int drop =
                    lakeShore ? MaxFallDrop : std::clamp(slope, 1, MaxFallDrop);
                const int supported = std::min(up.ground, up.bank) + 1;
                const int preferred =
                    lakeShore         ? sourceCap
                    : groundedSprings ? std::clamp(supported + 1, up.ground - 1,
                                                   up.ground + 1)
                                      : up.ground + 1;
                const int level =
                    std::clamp(preferred, down.level,
                               std::min(sourceCap, down.level + drop));
                const int allowance = graded ? RiverFillAllowance + 2 : 12;
                if (level > up.ground + allowance ||
                    level < std::max(2, up.ground - MaxRiverCut + 2))
                    return false;
                up.level = level;
                up.depth = std::min(
                    {up.depth, level - 1, MaxRiverCut + level - up.ground - 1});
                if (groundedSprings && !lakeShore) {
                    up.depth = std::min(up.depth, 5);
                    if (level > supported + 2)
                        up.radius = std::max(
                            1.25f,
                            up.radius - .5f * float(level - supported - 2));
                }
                return true;
            };
            size_t first = profile.size() - 1;
            int attempts = 0;
            while (first > 0) {
                auto& up = profile[first - 1];
                const auto& down = profile[first];
                const bool lakeShore = first == 1 && reach.lakeSource;
                if (gradeEdge(up, down, lakeShore)) {
                    --first;
                    continue;
                }
                if (!graded || first < 2 || (reach.lakeSource && first == 2) ||
                    attempts++ == 8)
                    break;
                // Try a lateral step around a blocked station. The bypass
                // stays in the route's chart, even across a sphere fold.
                const auto step = [&](Vec2i tile, Vec2i side) {
                    tile.x += side.x;
                    tile.y += side.y;
                    if (!isSphere()) {
                        tile.x = int(WorldWrap::mod(tile.x, periodX()));
                        tile.y = int(WorldWrap::mod(tile.y, periodZ()));
                    }
                    return tile;
                };
                bool bypassed = false;
                for (const auto side : sides) {
                    auto target = profile[first - 2];
                    const std::array path{step(down.tile, side),
                                          step(up.tile, side),
                                          step(target.tile, side)};
                    std::array<Station, 3> bypass{};
                    Station previous = down;
                    bool usable = true;
                    for (size_t i = 0; i < path.size(); ++i) {
                        if (path[i] == down.tile || path[i] == up.tile ||
                            path[i] == target.tile) {
                            usable = false;
                            break;
                        }
                        const int region = regionAt(path[i].x, path[i].y);
                        const auto data = terrain(region);
                        const TerrainSampler sampler(data);
                        const int floor =
                            sampler.tileSurface(path[i].x, path[i].y);
                        bypass[i] = {path[i], floor, 0, up.depth, up.radius};
                        bypass[i].landmark =
                            ground[region].features.operations.any(
                                TerrainOp::Dome) ||
                            sampler.fineSurfaceIntersects(path[i].x, path[i].y,
                                                          1);
                        if (!gradeEdge(bypass[i], previous, false)) {
                            usable = false;
                            break;
                        }
                        previous = bypass[i];
                    }
                    if (!usable || !gradeEdge(target, previous, false))
                        continue;
                    profile[first - 2] = target;
                    profile[first - 1] = bypass[2];
                    profile.insert(profile.begin() + first,
                                   {bypass[1], bypass[0]});
                    first -= 2;
                    ++reroutes;
                    bypassed = true;
                    break;
                }
                if (!bypassed) break;
            }
            blocked += first != 0;
            if (first && reach.lakeSource) {
                profile.clear();
                return;
            }
            profile.erase(profile.begin(), profile.begin() + first);
            return;
        }
        // A reach may keep its strongest natural drop. Spread its remaining
        // elevation changes upstream at at most one block per station.
        size_t lip = SIZE_MAX;
        int strongest = SteepDrop - 1;
        for (size_t i = 1; i + SteepWindow < profile.size(); ++i) {
            const size_t end = i + SteepWindow;
            const int high = profile[i].level, low = profile[end].level;
            const int slope = profile[i].ground - profile[end].ground;
            if (slope <= strongest || high - low < SteepDrop) continue;
            strongest = slope;
            lip = i;
        }
        if (lip != SIZE_MAX) {
            const size_t end = lip + SteepWindow;
            const int low = profile[end].level;
            const int high = std::min(profile[lip].level, low + MaxFallDrop);
            profile[lip].level = high;
            size_t landing = lip + 1;
            while (landing < end && profile[landing].ground + 1 >= high)
                ++landing;
            for (size_t i = lip + 1; i < end; ++i)
                profile[i].level = i < landing ? high : low;
            lip = landing - 1;
        }

        std::vector<int> levels(profile.size());
        const auto solve = [&] {
            size_t blocked = SIZE_MAX;
            levels[profile.size() - 1] = profile.back().level;
            for (size_t i = profile.size() - 1; i-- > 0;) {
                levels[i] =
                    std::min(profile[i].level,
                             levels[i + 1] + (i == lip ? MaxFallDrop : 1));
                if (levels[i] <
                    std::max(2, profile[i].ground - MaxRiverCut + 2))
                    blocked = i;
            }
            return blocked;
        };
        if (const size_t blocked = solve(); blocked != SIZE_MAX) {
            profile.resize(blocked + 1);
            reach.end = RiverEnd::Plateau;
            reach.receiver = 0;
            // A shorter route has a higher outlet, reducing each upstream
            // cut. The last retained station retains a feasible local head.
            profile.back().level = std::max(
                profile.back().level, profile.back().ground - MaxRiverCut + 2);
            solve();
        }
        for (size_t i = 0; i < profile.size(); ++i) {
            auto& s = profile[i];
            s.level = levels[i];
            s.depth = std::min(
                {s.depth, s.level - 1, MaxRiverCut + s.level - s.ground - 1});
        }
    };
    const int period = width * Side;
    std::vector<size_t> order(beds.size());
    std::iota(order.begin(), order.end(), 0);
    if (!drainageNetwork)
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            return beds[a].size() > beds[b].size();
        });

    // A delta forks a sea-bound reach just inland of its mouth and spreads
    // several small distributaries across a low alluvial fan. The branches
    // are ordinary spans of the parent reach, so carved ground, detailed
    // water, distant queries and unloaded lookups already agree; the fan
    // record only adds the shared low plain between them.
    const auto addDelta = [&](const std::vector<Station>& profile,
                              const Reach& reach, bool qualifyingMouth) {
        if (isSphere() || generatorVersion < WorldMeta::DeltaVersion ||
            reach.end != RiverEnd::Sea || profile.size() < 8)
            return;
        // The last stations lie in the sea. Walk back to the last station in
        // a land region, not merely the last ground above sea level: a
        // shallow shelf in a water region can rise above the waterline and
        // would otherwise put the fork out in the bay.
        const auto landRegion = [&](Vec2i tile) {
            const int r = regionAt(tile.x, tile.y);
            return r >= 0 && ground[r].land != LandType::DEEP_WATER &&
                   ground[r].land != LandType::WATER &&
                   ground[r].land != LandType::SHORE;
        };
        size_t landEnd = profile.size() - 1;
        if (!drainageNetwork) {
            landEnd = profile.size();
            while (landEnd > 0 && !landRegion(profile[landEnd - 1].tile))
                --landEnd;
            if (landEnd == 0 || landEnd == profile.size()) return;
        }
        // The first station after the last land is the shoreline. The fan
        // grows inland from it; the reach can then continue many tiles into
        // the sea, and using its last station here would put the whole plain
        // out in the bay.
        const Vec2i shore = profile[landEnd].tile;
        const uint32_t seed =
            featureSeed ^ (distributary.salt + reach.id * 0x9e3779b9u);  // DELT
        const double roll = SoilGenerator::unit(0, 0, seed);
        const double desiredLength = std::lerp(34.0, 54.0, roll);
        size_t fork = landEnd - 1;
        double dx = 0, dz = 0, length = 0;
        while (fork > 0) {
            const auto tile = profile[fork].tile;
            dx = WorldWrap::delta(shore.x, tile.x, period);
            dz = WorldWrap::delta(shore.y, tile.y, height * Side);
            length = std::hypot(dx, dz);
            if (length >= desiredLength) break;
            --fork;
        }
        if (length < 20.0) return;
        const double dirX = dx / length, dirZ = dz / length;
        // Only a genuine coastal DELTA flag gets a fan. Check the fork and
        // the mouth region rather than the whole world so fixtures that set
        // the flag stay local.
        const auto flagged = [&](Vec2i tile) {
            for (int oz = -1; oz <= 1; ++oz)
                for (int ox = -1; ox <= 1; ++ox) {
                    const int r =
                        regionAt(tile.x + ox * Side, tile.y + oz * Side);
                    if (r >= 0 && ground[r].features.operations.any(
                                      TerrainOp::Distributary))
                        return true;
                }
            return false;
        };
        if (drainageNetwork) {
            if (!qualifyingMouth) return;
        } else if (!flagged(profile[fork].tile) && !flagged(shore)) {
            return;
        }

        const int stage = std::max(SEA_LEVEL_Y, profile[fork].level);
        const double halfWidth = std::lerp(24.0, 40.0, roll);
        const float startRadius =
            std::clamp(profile[fork].radius * .8f, 2.5f, 4.5f);
        const float endRadius = std::max(1.6f, startRadius * .55f);
        const int branches = 4 + int(SoilGenerator::unit(1, 0, seed) * 4.0);
        for (int branch = 0; branch < branches; ++branch) {
            const double spread =
                branches == 1 ? 0.0 : 2.0 * branch / (branches - 1) - 1.0;
            const double wobble =
                (SoilGenerator::unit(branch + 2, 0, seed) * 2.0 - 1.0) * .22;
            const double side = std::clamp(spread + wobble, -1.0, 1.0);
            // Land the branch mouths beyond the first wet station, in a
            // shallow arc out in the sea, so every distributary joins the
            // coast instead of ending on a dry beach. A bend in the coast can
            // still leave an arc end inland; step it seaward until it is not.
            const double reachOut = length + 14.0 + 10.0 * roll;
            double targetX = profile[fork].tile.x + dirX * reachOut -
                             dirZ * side * halfWidth;
            double targetZ = profile[fork].tile.y + dirZ * reachOut +
                             dirX * side * halfWidth;
            for (int nudge = 0; nudge < 3; ++nudge) {
                const int r = regionAt(int(std::lround(targetX)),
                                       int(std::lround(targetZ)));
                if (r < 0 || ground[r].land == LandType::DEEP_WATER ||
                    ground[r].land == LandType::WATER ||
                    ground[r].land == LandType::SHORE)
                    break;
                targetX += dirX * 16.0;
                targetZ += dirZ * 16.0;
            }
            const double controlX = profile[fork].tile.x + dirX * length * .52 -
                                    dirZ * side * halfWidth * .32;
            const double controlZ = profile[fork].tile.y + dirZ * length * .52 +
                                    dirX * side * halfWidth * .32;
            const int subdivisions = std::max(4, int(length / 2.0));
            std::vector<Vec2i> points;
            std::vector<int> levels;
            points.reserve(size_t(subdivisions) + 1);
            levels.reserve(size_t(subdivisions) + 1);
            for (int step = 0; step <= subdivisions; ++step) {
                const double t = double(step) / subdivisions;
                const double w0 = (1.0 - t) * (1.0 - t);
                const double w1 = 2.0 * (1.0 - t) * t;
                const double w2 = t * t;
                const double px =
                    w0 * profile[fork].tile.x + w1 * controlX + w2 * targetX;
                const double pz =
                    w0 * profile[fork].tile.y + w1 * controlZ + w2 * targetZ;
                const Vec2i tile{
                    int(WorldWrap::mod(std::lround(px), periodX())),
                    int(WorldWrap::mod(std::lround(pz), height * Side))};
                if (!points.empty() && tile == points.back()) continue;
                // Level by seaward distance from the fork, not by progress
                // along this branch. Side branches are longer than the fan
                // axis; using their own t let a mouth still sit above the
                // sea at the shoreline and end in a vertical water wall.
                // Projected distance also matches the fan's carved plain, so
                // every distributary at one cross-section shares a surface.
                const double along = (px - profile[fork].tile.x) * dirX +
                                     (pz - profile[fork].tile.y) * dirZ;
                const double u = std::clamp(along / length, 0.0, 1.0);
                const double eased = u * u * (3.0 - 2.0 * u);
                levels.push_back(
                    std::max(SEA_LEVEL_Y,
                             int(std::round(std::lerp(
                                 double(stage), double(SEA_LEVEL_Y), eased)))));
                points.push_back(tile);
            }
            if (points.size() < 2) continue;
            for (size_t i = 1; i < points.size(); ++i) {
                const double t0 = double(i - 1) / (points.size() - 1);
                const double t1 = double(i) / (points.size() - 1);
                const float radius0 =
                    float(std::lerp(startRadius, endRadius, t0));
                const float radius1 =
                    float(std::lerp(startRadius, endRadius, t1));
                // A distributary is shallower than the trunk. Keeping every
                // branch at one metre of cut also stops the low plain from
                // showing tall vertical water faces.
                const auto from = points[i - 1];
                const auto end = points[i];
                const int dx = WorldWrap::delta(end.x, from.x, periodX());
                const int dz =
                    WorldWrap::delta(end.y, from.y, wrapZ ? periodZ() : 0);
                const Vec2i to{from.x + dx, from.y + dz};
                spans.emplace_back(from, to, levels[i - 1], levels[i], 1, 1,
                                   radius0, radius1, reach.id);
                indexSpan(uint32_t(spans.size() - 1));
            }
        }
        deltas.push_back({double(profile[fork].tile.x),
                          double(profile[fork].tile.y),
                          dirX,
                          dirZ,
                          length,
                          halfWidth,
                          stage,
                          reach.id,
                          seed,
                          {}});
    };

    struct WideDelta {
        size_t fork;
        DeltaFan fan;
        std::vector<Vec2i> mouths;
    };
    const auto planWideDelta =
        [&](const std::vector<Station>& profile, const Reach& reach,
            bool qualifying) -> std::optional<WideDelta> {
        if (!qualifying || reach.end != RiverEnd::Sea || profile.size() < 8)
            return {};
        // Leave enough length for the branches to separate beyond the
        // rounded end of a full-width trunk.
        const auto shore = profile.back().tile;
        const double halfWidth = profile.back().radius;
        if (halfWidth < distributary.half_width_min) return {};
        const double desiredLength = 36.0 + 2.0 * halfWidth;
        size_t fork = profile.size() - 1;
        double dx = 0, dz = 0, length = 0;
        while (fork > 0 && length < desiredLength) {
            const auto tile = profile[--fork].tile;
            dx = WorldWrap::delta(shore.x, tile.x, periodX());
            dz = WorldWrap::delta(shore.y, tile.y, periodZ());
            length = std::hypot(dx, dz);
        }
        if (length < 20.0 + halfWidth) return {};
        const auto start = profile[fork].tile;
        const double dirX = dx / length, dirZ = dz / length;
        const uint32_t seed =
            featureSeed ^ (distributary.salt + reach.id * 0x9e3779b9u);
        WideDelta plan{fork,
                       {double(start.x),
                        double(start.y),
                        dirX,
                        dirZ,
                        length,
                        halfWidth,
                        profile[fork].level,
                        reach.id,
                        seed,
                        {}},
                       {}};
        const int branches = 2 * std::clamp(int(halfWidth / 16.0) + 2, 2, 4);
        for (int i = 0; i < branches; ++i) {
            const double side = halfWidth * ((2.0 * i + 1.0) / branches - 1.0);
            bool connected = false;
            for (double extension = 12.0; extension <= 92.0;
                 extension += 16.0) {
                const Vec2i target{
                    int(WorldWrap::mod(
                        std::lround(shore.x + dirX * extension - dirZ * side),
                        periodX())),
                    int(WorldWrap::mod(
                        std::lround(shore.y + dirZ * extension + dirX * side),
                        periodZ()))};
                const int region = regionAt(target.x, target.y);
                if (!regions[region].possibleOcean) continue;
                if (!certifiedSeaAt(target.x, target.y).wet() &&
                    !surveyedOceanAt(region, target))
                    continue;
                plan.mouths.push_back(target);
                connected = true;
                break;
            }
            // Keep the regular distribution intact when a promontory
            // blocks part of the fan. The reach can still enter the sea.
            if (!connected) return {};
        }
        return plan;
    };

    const auto publishWideDelta = [&](const WideDelta& plan, Reach& reach) {
        const auto& fan = plan.fan;
        const float radius =
            std::max(1.25f, float(fan.halfWidth / (1.65 * plan.mouths.size())));
        for (const auto mouth : plan.mouths) {
            const double dx = WorldWrap::delta(mouth.x, int(fan.x), periodX());
            const double dz = WorldWrap::delta(mouth.y, int(fan.z), periodZ());
            const double along = dx * fan.dirX + dz * fan.dirZ;
            const double across = -dx * fan.dirZ + dz * fan.dirX;
            const int steps =
                std::max(2, int(std::ceil(std::hypot(dx, dz) / 4)));
            Vec2i from{int(fan.x), int(fan.z)};
            int fromStage = fan.stage;
            for (int i = 1; i <= steps; ++i) {
                const double t = double(i) / steps;
                const double seaward = along * t;
                const double spread = across * t * t * (3.0 - 2.0 * t);
                const Vec2i to{
                    int(WorldWrap::mod(std::lround(fan.x + fan.dirX * seaward -
                                                   fan.dirZ * spread),
                                       periodX())),
                    int(WorldWrap::mod(std::lround(fan.z + fan.dirZ * seaward +
                                                   fan.dirX * spread),
                                       periodZ()))};
                if (from == to) continue;
                const double u = std::clamp(seaward / fan.length, 0.0, 1.0);
                const int stage = int(std::lround(std::lerp(
                    double(fan.stage), double(WaterSurface::SeaBoundary),
                    u * u * (3.0 - 2.0 * u))));
                const Vec2i target{
                    from.x + int(WorldWrap::delta(to.x, from.x, periodX())),
                    from.y + int(WorldWrap::delta(to.y, from.y, periodZ()))};
                spans.emplace_back(from, target, fromStage, stage, 1, 1, radius,
                                   radius, reach.id);
                indexSpan(uint32_t(spans.size() - 1));
                from = to;
                fromStage = stage;
            }
        }
        reach.outlet = plan.mouths[plan.mouths.size() / 2];
        deltas.push_back(fan);
    };

    std::unordered_set<uint32_t> lakeOutlets;
    uint32_t nextOutlet = uint32_t(beds.size()) + 1;
    const auto publish = [&](std::vector<Station>& profile, Reach& reach,
                             bool qualifyingMouth) {
        if (profile.size() < 2 || (graded && !reach.receiver) ||
            (groundedSprings && profile.back().landmark) ||
            (drainageNetwork && reach.lakeSource && !reach.receiver))
            return;
        const int sourceLevel = profile.front().level;
        if (naturalRivers) grade(profile, reach);
        if (profile.size() < 2) return;
        if (groundedSprings && !reach.lakeSource) {
            // Keep the downstream grade. Move the source past a perched
            // head instead of lowering it below the next water station.
            const auto head = std::find_if(
                profile.begin(), profile.end() - 1,
                [](const Station& p) { return p.level <= p.ground + 1; });
            if (head == profile.end() - 1) return;
            profile.erase(profile.begin(), head);
            profile.front().depth = 1;
            // A spring starts as a narrow runnel and gains the channel's
            // normal width downstream, without stamping a full-width cap.
            for (size_t i = 0; i < profile.size() && i < 16; ++i)
                profile[i].radius =
                    std::min(profile[i].radius, 1.25f + .5f * float(i));
        }
        if (reach.lakeSource &&
            (!reach.receiver || profile.front().level != sourceLevel))
            return;
        // Legacy profiles concentrate drops once per window.
        for (size_t i = 1; !naturalRivers && i + 1 < profile.size();) {
            size_t end = i + 1;
            while (end + 1 < profile.size() && end - i < ProfileWindow &&
                   profile[i].level - profile[end + 1].level <= MaxFallDrop)
                ++end;
            const int high = profile[i].level, low = profile[end].level;
            size_t landing = i + 1;
            while (landing < end && profile[landing].ground + 1 >= high)
                ++landing;
            if (high - low >= MinFallDrop && high - low <= MaxFallDrop &&
                std::all_of(profile.begin() + landing, profile.begin() + end,
                            [&](const Station& s) {
                                return s.ground - (low - s.depth - 1) <=
                                           MaxRiverCut &&
                                       low > s.depth;
                            })) {
                for (size_t j = i + 1; j < end; ++j)
                    profile[j].level = j < landing ? high : low;
                i = end;
            } else {
                ++i;
            }
        }

        if (!reach.lakeSource) {
            const auto start = profile.front().tile;
            reach.spring = {start, profile.front().level - 2, SpringUnits};
            springRock.emplace(bucketKey(start.x, start.y), reach.spring.rockY);
        } else {
            lakeOutlets.insert(reach.lakeSource->body);
            retainOutletLake(reach.lakeSource->body);
        }
        reach.outlet = profile.back().tile;
        const auto delta =
            wideRivers && !isSphere() &&
                    generatorVersion < WorldMeta::CertifiedDeltaVersion
                ? planWideDelta(profile, reach, qualifyingMouth)
                : std::nullopt;
        const size_t trunkEnd = delta ? delta->fork + 1 : profile.size();
        for (size_t i = 1; i < trunkEnd;) {
            const auto& a = profile[i - 1];
            const auto& b = profile[i];
            const int dx = spanDeltaX(b.tile.x, a.tile.x);
            const int dz = spanDeltaZ(b.tile.y, a.tile.y);
            size_t end = i;
            // Merge flat, straight spans, bounded to one bucket's length.
            if (a.level == b.level && a.depth == b.depth &&
                a.radius == b.radius)
                while (end + 1 < trunkEnd && end - i < RiverBucket - 1 &&
                       profile[end + 1].level == a.level &&
                       profile[end + 1].depth == a.depth &&
                       profile[end + 1].radius == a.radius &&
                       spanDeltaX(profile[end + 1].tile.x,
                                  profile[end].tile.x) == dx &&
                       spanDeltaZ(profile[end + 1].tile.y,
                                  profile[end].tile.y) == dz)
                    ++end;
            const auto& target = profile[end];
            const int tx = a.tile.x + spanDeltaX(target.tile.x, a.tile.x);
            const int tz = a.tile.y + spanDeltaZ(target.tile.y, a.tile.y);
            spans.emplace_back(a.tile, Vec2i{tx, tz}, a.level, target.level,
                               a.depth, target.depth, a.radius, target.radius,
                               reach.id);
            indexSpan(uint32_t(spans.size() - 1));
            if (!contained && a.level - target.level >= MinFallDrop)
                reach.falls.push_back({a.tile, Vec2i{tx, tz}, a.level,
                                       target.level, 2 * b.radius});
            i = end + 1;
        }
        if (delta)
            publishWideDelta(*delta, reach);
        else if (!wideRivers)
            addDelta(profile, reach, qualifyingMouth);
        if (reach.end == RiverEnd::Lake) retainOutletLake(reach.receiver);
        reaches.push_back(std::move(reach));
    };

    struct GroundSamples {
        explicit GroundSamples(TerrainNeighborhood data)
            : data(std::move(data)), sampler(this->data, true) {
            heights.fill(-1);
        }
        TerrainNeighborhood data;
        TerrainSampler sampler;
        std::array<int16_t, Area> heights;
    };
    struct Sample {
        Vec2i tile;
        int ground;
        float scale, radius;
        int bank;
        bool landmark;
    };
    using TerrainCache = std::unordered_map<int, GroundSamples>;
    const auto sampleRoute = [&](size_t route, TerrainCache& terrainCache,
                                 size_t cacheLimit, auto emit) {
        const auto& candidate = beds[route];
        GroundSamples* active = nullptr;
        int lastRegion = -1;
        std::optional<Vec2i> lastTile;
        const auto groundAtTile = [&](Vec2i tile) {
            if (!isSphere()) {
                tile.x = int(WorldWrap::mod(tile.x, period));
                tile.y = int(WorldWrap::mod(tile.y, height * Side));
            }
            const auto local = canonicalTile(tile);
            const int region = regionAt(local.x, local.y);
            if (lastRegion != region) {
                auto it = terrainCache.find(region);
                if (it == terrainCache.end()) {
                    if (terrainCache.size() == cacheLimit) terrainCache.clear();
                    it =
                        terrainCache.try_emplace(region, terrain(region)).first;
                }
                active = &it->second;
                lastRegion = region;
            }
            auto& ground =
                active->heights[local.y % Side * Side + local.x % Side];
            if (ground < 0)
                ground = int16_t(
                    std::floor(active->sampler.surface(tile.x, tile.y)));
            return int(ground);
        };
        const auto intersectsLandmark = [&](Vec2i tile, float radius) {
            if (!groundedSprings) return false;
            groundAtTile(tile);
            const auto p = topology.canonicalTile(tile.x, tile.y).canonical;
            const int region = regionAt(p.x, p.z);
            if (ground[region].features.operations.any(TerrainOp::Dome))
                return true;
            const int pad = int(std::ceil(radius));
            return active->sampler.fineSurfaceIntersects(p.x - pad, p.z - pad,
                                                         2 * pad + 1);
        };
        for (size_t i = 1; i < candidate.size(); ++i) {
            const auto a = candidate[i - 1].tile, b = candidate[i].tile;
            const int dx = spanDeltaX(b.x, a.x), dz = spanDeltaZ(b.y, a.y);
            const int steps = std::max(std::abs(dx), std::abs(dz));
            // Saved preview routes use adjacent region centers (with short
            // fractional steps at mouths). Bound malformed route segments.
            if (steps == 0) continue;
            if (steps > 2 * Side) return true;
            const double length = std::hypot(dx, dz);
            const auto banksAt = [&](Vec2i tile, float radius) {
                if (!groundedSprings) return WORLD_HEIGHT_Y;
                const int offsetX =
                    int(std::lround(-dz * (radius + 1) / length));
                const int offsetZ =
                    int(std::lround(dx * (radius + 1) / length));
                return std::min(
                    groundAtTile({tile.x + offsetX, tile.y + offsetZ}),
                    groundAtTile({tile.x - offsetX, tile.y - offsetZ}));
            };
            const float from = discharge(candidate[i - 1].strength);
            const float to = discharge(candidate[i].strength);
            const auto previousPoint = i >= 2 ? candidate[i - 2].tile : a;
            const auto nextPoint =
                i + 1 < candidate.size() ? candidate[i + 1].tile : b;
            const double tangentX0 =
                i >= 2 ? .5 * (dx - spanDeltaX(previousPoint.x, a.x)) : dx;
            const double tangentZ0 =
                i >= 2 ? .5 * (dz - spanDeltaZ(previousPoint.y, a.y)) : dz;
            const double tangentX1 =
                i + 1 < candidate.size()
                    ? .5 * (dx + spanDeltaX(nextPoint.x, b.x))
                    : dx;
            const double tangentZ1 =
                i + 1 < candidate.size()
                    ? .5 * (dz + spanDeltaZ(nextPoint.y, b.y))
                    : dz;
            const int subdivisions = naturalRivers ? 2 * steps : steps;
            const double phase = SoilGenerator::unit(a.x, a.y, featureSeed) *
                                 2 * std::numbers::pi;
            for (int step = 0; step <= subdivisions; ++step) {
                if ((step % 32 == 0) && cancelled && cancelled()) return false;
                const double t = double(step) / subdivisions;
                const float scale = std::sqrt(std::lerp(from, to, float(t)));
                double px = dx * t, pz = dz * t;
                float widthVariation = 0.f;
                if (naturalRivers) {
                    const double t2 = t * t;
                    const double ease = t2 * (3 - 2 * t);
                    const double h0 = t * (1 - t) * (1 - t);
                    const double h1 = -t2 * (1 - t);
                    const double wave =
                        .085 * std::sin(2 * std::numbers::pi * t + phase) * 16 *
                        t2 * (1 - t) * (1 - t);
                    px =
                        ease * dx + h0 * tangentX0 + h1 * tangentX1 - dz * wave;
                    pz =
                        ease * dz + h0 * tangentZ0 + h1 * tangentZ1 + dx * wave;
                    widthVariation =
                        .55f * float(std::sin(phase + t * 9) * 4 * t * (1 - t));
                }
                float radiusBase = 1.25f + .24f * scale;
                if (wideRivers) {
                    const float runoff =
                        std::lerp(candidate[i - 1].strength,
                                  candidate[i].strength, float(t));
                    const float power = std::isfinite(runoff)
                                            ? std::clamp(runoff, 0.f, 8192.f)
                                            : 0.f;
                    radiusBase = 2.f + .88f * std::sqrt(power);
                }
                const float radius = std::clamp(
                    std::round((radiusBase + widthVariation) * 4) / 4.f, 1.25f,
                    wideRivers ? MaxRiverWidth * .5f : 7.f);
                Vec2i tile;
                if (isSphere()) {
                    tile = {int(std::lround(a.x + px)),
                            int(std::lround(a.y + pz))};
                } else {
                    const int tileY = int(
                        WorldWrap::mod(a.y + std::lround(pz), height * Side));
                    tile = {int(WorldWrap::mod(a.x + std::lround(px), period)),
                            tileY};
                }
                if (drainageNetwork && lastTile && tile == *lastTile) continue;
                if (graded && lastTile && tile.x != lastTile->x &&
                    tile.y != lastTile->y) {
                    // Place an explicit station on the lower of the two
                    // cardinal links through a diagonal corner.
                    const Vec2i xFirst{tile.x, lastTile->y};
                    const Vec2i zFirst{lastTile->x, tile.y};
                    const int xGround = groundAtTile(xFirst);
                    const int zGround = groundAtTile(zFirst);
                    const auto bridge = xGround <= zGround ? xFirst : zFirst;
                    if (!emit({bridge, std::min(xGround, zGround), scale,
                               radius, banksAt(bridge, radius),
                               intersectsLandmark(bridge, radius)},
                              false))
                        return true;
                }
                lastTile = tile;
                if (!emit(Sample{tile, groundAtTile(tile), scale, radius,
                                 banksAt(tile, radius),
                                 intersectsLandmark(tile, radius)},
                          step == 0))
                    return true;
            }
        }
        return true;
    };
    const auto resolveRoute = [&](size_t route, auto sample) {
        if (cancelled && cancelled()) return;
        const auto& candidate = beds[route];
        if (candidate.size() < 2) return;
        const auto start = candidate.front().tile;
        if (const auto channel = riverAt(start.x, start.y);
            channel && channel->distance <= channel->radius)
            return;

        // Saved order establishes receiver stages for the drainage network.
        // Legacy inputs used longest paths first, with saved order as a tie.
        Reach reach{
            uint32_t(route + 1), {}, RiverEnd::ClosedBasin, start, 0, {}};
        std::vector<Station> profile;
        const auto startLakeOutlet = [&](WaterSurface lake, Vec2i tile,
                                         int ground, float radius) {
            profile.clear();
            if (lakeOutlets.contains(lake.body)) return false;
            if (drainageNetwork && !this->lake(lake.body).outlet) return false;
            reach = {nextOutlet++, {}, RiverEnd::ClosedBasin, tile, 0, {}};
            reach.lakeSource = LakeOutlet{lake.body, tile};
            profile.push_back({tile, ground, lake.surfaceY, 1, radius});
            return true;
        };
        const auto& mouth = candidate[candidate.size() - 2];
        const int mx = mouth.tile.x / Side, mz = mouth.tile.y / Side;
        const double deltaRoll =
            SoilGenerator::unit(mx, mz, featureSeed ^ distributary.salt);
        const bool qualifyingMouth =
            distributary.qualifies(wideRivers, mouth.strength, deltaRoll);
        bool ended = false;
        sample([&](const Sample& point, bool newSegment) {
            if (ended && newSegment) return false;
            const auto [tile, ground, scale, radius, bank, landmark] = point;
            if (!profile.empty() && tile == profile.back().tile) return true;
            const auto channel = riverAt(tile.x, tile.y);
            auto standing =
                standingWaterAt(tile.x, tile.y, ground, OceanQuery::Outlet);
            // A nominal shoreline tile can be a solid cube. Keep surveying
            // downstream until the receiver supplies an open water cell.
            if (graded && !standing.fills(standing.topTile(), ground))
                standing = {};
            const bool lake = connectLakeOutlets && standing.body > Sea;
            // At a lake shore the standing body owns the connection,
            // including tiles shared with an already indexed inlet.
            const bool junction =
                !lake && (!graded || !standing.wet()) && channel &&
                channel->distance <= .75f &&
                (!graded || (channel->water.depth(ground) <=
                                 MaxRiverDepth + RiverFillAllowance &&
                             ground - channel->bedY <= MaxRiverCut));
            if (lake && reach.lakeSource &&
                standing.body == reach.lakeSource->body) {
                // The route can briefly leave and re-enter a lake.
                // Keep the last wet station as the outlet's anchor.
                reach.lakeSource->tile = tile;
                profile.resize(1);
                profile.front() = {tile, ground, standing.surfaceY, 1, radius};
                return true;
            }
            if (lake && profile.empty()) {
                if (startLakeOutlet(standing, tile, ground, radius))
                    return true;
                ended = true;
                return false;
            }
            const int previous =
                profile.empty() ? WORLD_HEIGHT_Y : profile.back().level;
            int level = std::min(previous, ground + 1);
            if (reach.lakeSource && profile.size() == 1) level = previous;
            int depth = std::clamp(
                int(std::round(1 + 1.5f * scale *
                                       std::min(1.f, profile.size() / 48.f))),
                1, MaxRiverDepth);
            if (junction || standing.wet()) {
                const auto receiver = junction ? channel->water : standing;
                if (profile.empty()) {
                    ended = true;
                    return false;
                }
                if ((!drainageNetwork && receiver.surfaceY > previous) ||
                    (reach.lakeSource &&
                     (drainageNetwork || lake || junction) &&
                     receiver.surfaceY >= profile.front().level)) {
                    reach.end = RiverEnd::Plateau;
                    ended = true;
                    return false;
                }
                level = receiver.surfaceY;
                if (junction) depth = level - channel->bedY - 1;
                reach.end = junction               ? RiverEnd::Confluence
                            : standing.body == Sea ? RiverEnd::Sea
                                                   : RiverEnd::Lake;
                reach.receiver = junction ? receiver.reach : receiver.body;
                ended = true;
            }
            if (ended || !drainageNetwork)
                depth = std::min(
                    {depth, MaxRiverCut + level - ground - 1, level - 1});
            if (depth < 1 ||
                (!drainageNetwork && previous != WORLD_HEIGHT_Y &&
                 previous - level >
                     (naturalRivers ? MaxRiverCut : MaxFallDrop))) {
                reach.end = RiverEnd::Plateau;
                reach.receiver = 0;
                ended = true;
                return false;
            }
            profile.push_back(
                {tile, ground, level, depth, radius, bank, landmark});
            if (lake) {
                publish(profile, reach, qualifyingMouth);
                ended = !startLakeOutlet(standing, tile, ground, radius);
            }
            return !ended || (!drainageNetwork && !lake && !reach.lakeSource);
        });
        if (drainageNetwork && !reach.receiver && !profile.empty()) {
            unresolved += graded;
            auto& last = profile.back();
            last.level = std::max(2, last.ground + 1);
            last.depth = std::min(last.depth, last.level - 1);
        }
        publish(profile, reach, qualifyingMouth);
    };

    {
        anym::measure::ScopedPhase tracePhase("Hydrology/reach trace",
                                              order.size());
        if (drainageNetwork && !order.empty()) {
            // Terrain sampling is independent. Receiver stages, shared
            // lakes and the span index are resolved in saved order after
            // each batch. Bound scratch by both route and segment count.
            BS::thread_pool workers(
                std::min<size_t>(surveyWorkers, order.size()));
            for (size_t first = 0; first < order.size();) {
                if (cancelled && cancelled()) return false;
                size_t last = first + 1;
                size_t points = beds[order[first]].size();
                while (last < order.size() && last - first < 24 &&
                       points + beds[order[last]].size() <= 512) {
                    points += beds[order[last]].size();
                    ++last;
                }
                std::vector<std::vector<Sample>> samples(last - first);
                try {
                    auto jobs = workers.submit_loop(
                        first, last,
                        [&](size_t i) {
                            auto& result = samples[i - first];
                            TerrainCache cache;
                            sampleRoute(order[i], cache, 8,
                                        [&](const Sample& point, bool) {
                                            result.push_back(point);
                                            return true;
                                        });
                        },
                        last - first);
                    jobs.wait();
                    jobs.get();
                } catch (...) {
                    workers.wait();
                    throw;
                }
                for (size_t i = first; i < last; ++i) {
                    if (cancelled && cancelled()) return false;
                    resolveRoute(order[i], [&](auto emit) {
                        for (const auto& point : samples[i - first])
                            if (!emit(point, false)) break;
                    });
                }
                first = last;
            }
        } else {
            // Legacy saves use their original length order and lazy
            // discovery of junctions and lakes.
            TerrainCache cache;
            for (size_t route : order) {
                if (cancelled && cancelled()) return false;
                bool sampled = true;
                resolveRoute(route, [&](auto emit) {
                    sampled = sampleRoute(route, cache, 64, emit);
                });
                if (!sampled) return false;
            }
        }
    }
    anym::measure::count("hydrology river saddle bypasses", reroutes);
    anym::measure::count("hydrology routes trimmed at a saddle", blocked);
    anym::measure::count("hydrology routes without a wet receiver", unresolved);
    if (graded) {
        finalizeSpansForSphere();
        indexDeltas();
        if (!certifyReaches(cancelled)) return false;
        if (generatorVersion >= WorldMeta::CertifiedDeltaVersion &&
            !buildCertifiedDeltas(cancelled))
            return false;
    }
    {
        anym::measure::ScopedPhase inflowPhase("Hydrology/lake inflow",
                                               reaches.size());
        for (const auto& reach : reaches)
            if (reach.end == RiverEnd::Lake) {
                if (cancelled && cancelled()) return false;
                buildLakeInflow(reach);
            }
    }
    finalizeSpansForSphere();
    return true;
}

bool GeneratedHydrology::buildCertifiedDeltas(
    const std::function<bool()>& cancelled) {
    const auto& distributary = features::profiles(featureContext.get()).fan;
    if (!distributary.enabled) return true;
    const bool shoals = generatorVersion >= WorldMeta::DeltaShoalVersion;
    const auto tileAt = [&](Vec2i tile) {
        return topology.canonicalTile(tile.x, tile.y).canonical;
    };
    const auto pointAt = [&](Vec2i tile) {
        const auto p = tileAt(tile);
        return Vec2i{p.x, p.z};
    };
    struct Branch {
        std::vector<Vec2i> path;
        std::vector<Span> spans;
        uint16_t capacity = 0;
    };
    struct Fan {
        DeltaFan delta;
        size_t cut;
        std::vector<Branch> branches;
        bool valid = true;
    };
    struct LocalTerrain {
        explicit LocalTerrain(TerrainNeighborhood input)
            : data(std::move(input)), sampler(data, true) {}
        TerrainNeighborhood data;
        TerrainSampler sampler;
    };
    std::unordered_map<uint32_t, size_t> last;
    for (size_t i = 0; i < spans.size(); ++i) last[spans[i].reach] = i;
    std::unordered_map<uint32_t, std::vector<Vec2i>> confluences;
    for (const auto& reach : reaches)
        if (reach.end == RiverEnd::Confluence)
            confluences[reach.receiver].push_back(reach.outlet);

    std::vector<Fan> plans;
    for (const auto& reach : reaches) {
        if (cancelled && cancelled()) return false;
        if (reach.end != RiverEnd::Sea) continue;
        const auto tail = last.find(reach.id);
        if (tail == last.end()) continue;
        const auto shore = reach.outlet;
        const auto imageOf = [&](Vec2i tile) {
            return topology.nearestTileImage(tileAt(tile), shore.x, shore.y);
        };
        const double halfWidth = spans[tail->second].radius0();
        if (halfWidth < distributary.half_width_min) continue;
        size_t cut = tail->second;
        double dx = 0, dz = 0, length = 0;
        Vec2i fork{};
        while (spans[cut].reach == reach.id) {
            const auto start = imageOf(spans[cut].from());
            fork = {int(start.unwrapped.x), int(start.unwrapped.z)};
            dx = shore.x - fork.x;
            dz = shore.y - fork.y;
            length = std::hypot(dx, dz);
            if (length >= 22.0 + halfWidth || cut == 0 ||
                spans[cut - 1].reach != reach.id)
                break;
            --cut;
        }
        if (length < 22.0 + halfWidth || length > 110 ||
            spans[cut].level0 > WaterSurface::SeaBoundary + 15)
            continue;
        const double dirX = dx / length, dirZ = dz / length;
        const auto meetsTributary = [&](Vec2i tile) {
            const auto p = imageOf(tile).unwrapped;
            const double x = p.x - fork.x, z = p.z - fork.y;
            const double along = x * dirX + z * dirZ;
            return along >= -halfWidth &&
                   std::hypot(x, z) <= length + 2 * halfWidth;
        };
        if (const auto tributaries = confluences.find(reach.id);
            tributaries != confluences.end() &&
            std::any_of(tributaries->second.begin(), tributaries->second.end(),
                        meetsTributary))
            continue;
        const uint32_t seed =
            featureSeed ^ (distributary.salt + reach.id * 0x9e3779b9u);
        Fan plan{{double(fork.x),
                  double(fork.y),
                  dirX,
                  dirZ,
                  length,
                  halfWidth,
                  spans[cut].level0,
                  reach.id,
                  seed,
                  {}},
                 cut,
                 {}};
        std::unordered_map<int, LocalTerrain> terrainCache;
        const auto surveyAt = [&](Vec2i pos) -> const TerrainSampler& {
            const auto p = pointAt(pos);
            const int id = regionAt(p.x, p.y);
            auto it = terrainCache.find(id);
            if (it == terrainCache.end())
                it = terrainCache.try_emplace(id, terrain(id)).first;
            return it->second.sampler;
        };
        const auto groundAt = [&](Vec2i pos) {
            const auto p = pointAt(pos);
            return surveyAt(p).floorSurface(p.x, p.y);
        };
        const int count = halfWidth >= 16 ? 5 : 3;
        const int limit = int(length + std::min(36.0, 12.0 + halfWidth));
        const double spacing = 1.68 * halfWidth / (count - 1);
        const double barHalfWidth = std::clamp(halfWidth * .09, .65, 1.5);
        for (int i = 0; i < count; ++i) {
            const double wobble = SoilGenerator::unit(i, 1, seed) - .5;
            const double spread =
                (double(2 * i) / (count - 1) - 1.0) + .12 * wobble;
            const double width = halfWidth * (1.0 + .18 * wobble);
            const float radius =
                shoals ? std::max(1.25f, float(spacing * .5 - barHalfWidth))
                       : std::max(1.25f,
                                  float(width * (1.0 - .38 * std::abs(spread)) /
                                        count));
            const int depth = std::abs(spread) < .5 ? 3 : 2;
            Branch branch;
            branch.capacity = uint16_t(std::lround(2 * radius * depth));
            branch.path.push_back(fork);
            bool dry = false;
            bool reachedSea = false;
            int level = plan.delta.stage;
            float lastRadius = shoals ? spans[cut].radius0() : radius;
            const auto add = [&](Vec2i to, int nextLevel, float nextRadius) {
                const auto from = pointAt(branch.path.back());
                auto target = pointAt(to);
                if (from == target) return;
                const int sx = spanDeltaX(target.x, from.x);
                const int sz = spanDeltaZ(target.y, from.y);
                if (std::abs(sx) <= 1 && std::abs(sz) <= 1) {
                    target = {from.x + sx, from.y + sz};
                    branch.spans.emplace_back(from, target, level, nextLevel,
                                              depth, depth, lastRadius,
                                              nextRadius, reach.id);
                }
                branch.path.push_back(to);
                level = nextLevel;
                lastRadius = nextRadius;
            };
            for (int j = 1; j <= 2 * limit && !reachedSea && !dry; ++j) {
                const double along = j * .5;
                const float t = float(std::min(along / length, 1.0));
                // The channels approach their final spacing before the
                // shoreline, so the water follows the mouth in parallel.
                const double s = std::clamp((t - .10) / .70, 0., 1.);
                const double across =
                    shoals
                        ? (.84 * (2 * i - count + 1) / (count - 1) * halfWidth +
                           .35 * wobble) *
                              s * s * (3 - 2 * s)
                        : spread * width * t * (.8 + .5 * t) +
                              wobble * radius * std::sin(std::numbers::pi * t);
                const double taper = std::clamp((t - .18) / .56, 0., 1.);
                const float widthAtStation =
                    shoals ? float(std::min(
                                 std::lerp(double(spans[cut].radius0()),
                                           double(radius),
                                           taper * taper * (3 - 2 * taper)),
                                 std::max(double(radius),
                                          1.18 * halfWidth - std::abs(across))))
                           : radius;
                const Vec2i destination{
                    int(std::lround(fork.x + dirX * along - dirZ * across)),
                    int(std::lround(fork.y + dirZ * along + dirX * across))};
                const auto previous = branch.path.back();
                const auto inspect = [&](Vec2i p) {
                    if (p == branch.path.back() || dry || reachedSea) return;
                    const int floor = groundAt(p);
                    const auto canonical = pointAt(p);
                    if (generatorVersion >= WorldMeta::GroundedSpringVersion) {
                        const int pad = int(std::ceil(widthAtStation));
                        const auto features =
                            ground[regionAt(canonical.x, canonical.y)].features;
                        if (features.operations.any(TerrainOp::Dome) ||
                            surveyAt(canonical).fineSurfaceIntersects(
                                canonical.x - pad, canonical.y - pad,
                                2 * pad + 1)) {
                            dry = true;
                            return;
                        }
                    }
                    const int datum = WaterSurface::SeaBoundary;
                    if (floor < datum - 1 &&
                        standingWaterAt(canonical.x, canonical.y, floor).body ==
                            Sea) {
                        if (level > datum + 1) {
                            dry = true;
                            return;
                        }
                        add(p, datum, widthAtStation);
                        reachedSea = along > length * .42;
                        dry = !reachedSea;
                        return;
                    }
                    const int stage = std::clamp(
                        floor + 1, std::max(datum, level - 1), level);
                    // Favor a shallow cut that follows the coast. A high
                    // promontory or a low inland pocket gets a plain mouth.
                    if (stage < floor - 5 || stage > floor + 5) {
                        dry = true;
                        return;
                    }
                    add(p, stage, widthAtStation);
                };
                if (destination.x != previous.x &&
                    destination.y != previous.y) {
                    const Vec2i a{destination.x, previous.y};
                    const Vec2i b{previous.x, destination.y};
                    inspect(groundAt(a) <= groundAt(b) ? a : b);
                }
                inspect(destination);
            }
            if (!reachedSea || branch.spans.empty()) continue;
            const auto mouth = pointAt(branch.path.back());
            const bool crowded = std::any_of(
                plan.branches.begin(), plan.branches.end(),
                [&](const Branch& prior) {
                    const auto other = prior.path.back();
                    const auto here = branch.path.back();
                    const double separation = radius +
                                              prior.spans.back().radius1() +
                                              (shoals ? .5 : 2.0);
                    return std::hypot(other.x - here.x, other.y - here.y) <
                           separation;
                });
            if (crowded) continue;
            plan.delta.outlets.push_back(
                {pointAt(branch.path[branch.path.size() * 2 / 3]), mouth,
                 branch.capacity});
            plan.branches.push_back(std::move(branch));
        }
        if (plan.branches.size() >= 3) plans.push_back(std::move(plan));
    }
    if (plans.empty()) return true;

    std::unordered_map<uint32_t, Fan*> byReach;
    for (auto& plan : plans) byReach.emplace(plan.delta.reach, &plan);
    const auto plain = std::move(spans);
    // Per-column adjustments describe the original trunks. Inspect the
    // provisional fan geometry with its own authored grade.
    auto trunkGrade = std::exchange(riverGrade, {});
    const auto install = [&] {
        spans.clear();
        riverIndex.clear();
        riverCeilings.clear();
        deltas.clear();
        for (size_t i = 0; i < plain.size(); ++i) {
            const auto it = byReach.find(plain[i].reach);
            if (it == byReach.end() || !it->second->valid ||
                i < it->second->cut) {
                spans.push_back(plain[i]);
            } else if (i == it->second->cut) {
                for (const auto& branch : it->second->branches)
                    spans.insert(spans.end(), branch.spans.begin(),
                                 branch.spans.end());
                deltas.push_back(it->second->delta);
            }
        }
        for (uint32_t i = 0; i < spans.size(); ++i) indexSpan(i);
        indexDeltas();
    };
    install();
    const std::shared_ptr<const GeneratedHydrology> self(
        std::shared_ptr<void>{}, this);
    std::unordered_map<int, LocalTerrain> finalTerrain;
    const auto finalColumn = [&](Vec2i tile) {
        const auto p = pointAt(tile);
        const int id = regionAt(p.x, p.y);
        auto it = finalTerrain.find(id);
        if (it == finalTerrain.end()) {
            if (finalTerrain.size() == 8) finalTerrain.clear();
            auto data = terrain(id);
            data.hydrology = self;
            it = finalTerrain.try_emplace(id, std::move(data)).first;
        }
        const auto& sampler = it->second.sampler;
        const int floor = sampler.floorSurface(p.x, p.y);
        return std::pair{floor, sampler.water(p.x, p.y, floor)};
    };
    bool fallback = false;
    for (auto& plan : plans) {
        if (cancelled && cancelled()) return false;
        for (size_t index = 0; index < plan.branches.size(); ++index) {
            const auto& branch = plan.branches[index];
            auto [ground, water] = finalColumn(branch.path.front());
            if (water.reach != plan.delta.reach || water.depth(ground) <= 0) {
                plan.valid = false;
                break;
            }
            bool joined = false;
            for (size_t i = 1; i < branch.path.size(); ++i) {
                const auto p = branch.path[i];
                const auto [bed, next] = finalColumn(p);
                if (next.depth(bed) <= 0 ||
                    std::min(next.surfaceY, water.surfaceY) <=
                        std::max(ground, bed) + 1)
                    break;
                if (next.body == Sea) {
                    joined = i > branch.path.size() / 2;
                    plan.delta.outlets[index].mouth = pointAt(p);
                    plan.delta.outlets[index].inlet =
                        pointAt(branch.path[i * 2 / 3]);
                    break;
                }
                if (next.reach != plan.delta.reach) break;
                ground = bed;
                water = next;
            }
            if (!joined) {
                plan.valid = false;
                break;
            }
        }
        for (size_t i = 1; i < plan.branches.size() && plan.valid; ++i) {
            const auto& a = plan.branches[i - 1].path;
            const auto& b = plan.branches[i].path;
            bool separated = false;
            for (size_t step = 6; step < 10 && !separated; ++step) {
                const auto p = a[(a.size() - 1) * step / 10];
                const auto q = b[(b.size() - 1) * step / 10];
                const auto [ground, water] =
                    finalColumn({(p.x + q.x) / 2, (p.y + q.y) / 2});
                separated = water.depth(ground) <= 0;
                if (separated && shoals) {
                    const int count =
                        std::max(std::abs(q.x - p.x), std::abs(q.y - p.y));
                    const int maxDry = std::clamp(
                        int(std::ceil(plan.delta.halfWidth * .17)) + 1, 2, 5);
                    int dry = 0;
                    for (int j = 1; j < count && dry <= maxDry; ++j) {
                        const double t = double(j) / count;
                        const auto [bed, surface] = finalColumn(
                            {int(std::lround(std::lerp(p.x, q.x, t))),
                             int(std::lround(std::lerp(p.y, q.y, t)))});
                        dry += surface.depth(bed) <= 0;
                    }
                    separated = dry > 0 && dry <= maxDry;
                }
            }
            plan.valid = separated && plan.delta.outlets[i - 1].mouth !=
                                          plan.delta.outlets[i].mouth;
        }
        fallback |= !plan.valid;
    }
    if (fallback) {
        install();
    } else {
        for (auto& fan : deltas)
            fan.outlets = std::move(byReach.at(fan.reach)->delta.outlets);
    }
    if (!deltas.empty()) {
        const bool contained =
            generatorVersion >= WorldMeta::ContainedRiverVersion;
        const auto trunks = contained ? reaches : std::vector<Reach>{};
        if (contained) riverGrade = trunkGrade;
        if (!certifyReaches(cancelled, plain)) return false;
        if (contained && trunks.size() != reaches.size()) {
            // A fan can expose a bank of its trunk or a neighboring reach.
            // Restore the previously certified mouths if the combined fan
            // geometry fails the final survey.
            reaches = trunks;
            riverGrade = std::move(trunkGrade);
            for (auto& plan : plans) plan.valid = false;
            install();
            springRock.clear();
            for (const auto& reach : reaches)
                if (!reach.lakeSource)
                    springRock.emplace(
                        bucketKey(reach.spring.tile.x, reach.spring.tile.y),
                        reach.spring.rockY);
        }
    } else {
        riverGrade = std::move(trunkGrade);
    }
    anym::measure::count("hydrology certified delta fans", deltas.size());
    return true;
}

bool GeneratedHydrology::certifyReaches(const std::function<bool()>& cancelled,
                                        std::span<const Span> trunks) {
    anym::measure::ScopedPhase phase("Hydrology/certify reaches",
                                     reaches.size());
    constexpr std::array<Vec2i, 4> sides{{{1, 0}, {0, 1}, {-1, 0}, {0, -1}}};
    constexpr int Corridor = 2;
    const bool contained = generatorVersion >= WorldMeta::ContainedRiverVersion;
    const auto canonical = [&](Vec2i tile) {
        const auto image = topology.canonicalTile(tile.x, tile.y);
        return Vec2i{image.canonical.x, image.canonical.z};
    };
    struct Column {
        int ground;
        WaterSurface water;
    };
    struct RegionSampler {
        explicit RegionSampler(TerrainNeighborhood input)
            : data(std::move(input)), sampler(data, true) {}
        TerrainNeighborhood data;
        TerrainSampler sampler;
    };

    size_t dryRoutes = 0;
    size_t uncontained = 0;
    size_t missingReceivers = 0;
    // Use the same padded region footprint for parallel fitting and for
    // invalidation. It covers the banks, shoulders and terrain probes.
    using Regions = std::unordered_set<int>;
    const auto include = [&](Regions& touched, const Span& span) {
        const auto a = span.from(), b = span.to();
        const int pad =
            int(std::ceil(std::max(span.radius0(), span.radius1()))) + 16;
        const auto region = [](int v) {
            return int(std::floor(double(v) / Side));
        };
        for (int z = region(std::min(a.y, b.y) - pad);
             z <= region(std::max(a.y, b.y) + pad); ++z)
            for (int x = region(std::min(a.x, b.x) - pad);
                 x <= region(std::max(a.x, b.x) + pad); ++x) {
                const auto image = topology.canonicalRegion(x, z);
                touched.insert(image.canonicalZ * width + image.canonicalX);
            }
    };
    Regions changed;
    // A fan replaces the mouth. Both the old cut and the new branches
    // can change ownership of neighbouring columns.
    if (contained && !trunks.empty()) {
        std::unordered_set<uint32_t> fans;
        for (const auto& fan : deltas) fans.insert(fan.reach);
        for (const auto& span : trunks)
            if (fans.contains(span.reach)) include(changed, span);
        for (const auto& span : spans)
            if (fans.contains(span.reach)) include(changed, span);
    }
    for (;;) {
        if (reaches.empty()) {
            riverGrade.clear();
            break;
        }
        std::unordered_map<uint32_t, std::vector<const Span*>> byReach;
        for (const auto& reach : reaches) byReach.try_emplace(reach.id);
        for (const auto& span : spans) byReach[span.reach].push_back(&span);
        std::unordered_set<uint32_t> certified;
        struct Inspection {
            std::vector<std::pair<uint64_t, uint16_t>> grades;
            bool connected = false;
            bool escaped = false;
        };
        std::vector<Inspection> results(reaches.size());
        const auto inspect = [&](size_t index, bool fitting) -> bool {
            if (cancelled && cancelled()) return false;
            auto& reach = reaches[index];
            auto& result = results[index];
            const auto& route = std::as_const(byReach).at(reach.id);
            const bool confluence = reach.end == RiverEnd::Confluence;
            std::unordered_map<int, RegionSampler> samplers;
            const auto terrainAt = [&](Vec2i tile) -> const TerrainSampler& {
                const int region = regionAt(tile.x, tile.y);
                auto it = samplers.find(region);
                if (it == samplers.end()) {
                    if (samplers.size() == 16) samplers.clear();
                    auto input = terrain(region);
                    // The samplers are local to this build of the hydrology.
                    input.hydrology = std::shared_ptr<const GeneratedHydrology>(
                        std::shared_ptr<void>{}, this);
                    it = samplers.try_emplace(region, std::move(input)).first;
                }
                return it->second.sampler;
            };
            std::unordered_map<uint64_t, Column> columns;
            struct CachedChannel {
                std::optional<Channel> channel;
                Vec2i station{};
            };
            std::unordered_map<uint64_t, CachedChannel> channels;
            const auto channelAt = [&](Vec2i tile) -> const CachedChannel& {
                const Vec2i p = canonical(tile);
                const auto key = bucketKey(p.x, p.y);
                auto it = channels.find(key);
                if (it == channels.end()) {
                    Vec2i station{};
                    auto channel = riverAt(p.x, p.y, &station);
                    it = channels
                             .emplace(key, CachedChannel{std::move(channel),
                                                         station})
                             .first;
                }
                return it->second;
            };
            const auto sphereWater = [&](Vec2i tile, int groundY) {
                const Vec2i p = canonical(tile);
                const auto& cached = channelAt(p);
                auto standing = standingWaterAt(p.x, p.y, groundY);
                if (cached.channel) {
                    const auto& channel = *cached.channel;
                    if (channel.distance <= channel.radius &&
                        (!boundedBanks || !standing.wet()) &&
                        channel.water.surfaceY > standing.surfaceY &&
                        channel.water.surfaceY > groundY + 1 &&
                        (generatorVersion < WorldMeta::GroundedSpringVersion ||
                         groundY >= channel.bedY - 2) &&
                        channel.water.depth(groundY) <= MaxRiverDepth)
                        return channel.water;
                }
                return standing;
            };
            const auto sample = [&](Vec2i tile) -> Column {
                const auto key = bucketKey(tile.x, tile.y);
                if (const auto it = columns.find(key); it != columns.end())
                    return it->second;
                const auto& terrain = terrainAt(tile);
                const int floor = terrain.floorSurface(tile.x, tile.y);
                WaterSurface water;
                if (isSphere()) {
                    if (terrain.volcanoDry(tile.x, tile.y)) {
                        water = {};
                    } else {
                        water = sphereWater(tile, floor);
                        if (generatorVersion >=
                                WorldMeta::SphereNaturalShapeVersion &&
                            water.wet() && water.surfaceY <= floor + 1 &&
                            !terrain.surfaceShape(tile.x, tile.y).code())
                            water = {};
                    }
                } else {
                    water = terrain.water(tile.x, tile.y, floor);
                }
                const Column column{floor, water};
                if (contained) columns.emplace(key, column);
                return column;
            };
            // Bound the grade on the rasterized width. A centerline with
            // one-block drops can still have several blocks of difference
            // between adjacent cells where spans overlap at a tight bend.
            std::unordered_map<uint64_t, int> grade;
            const auto scanChannel = [&](auto visit) {
                std::map<int, std::vector<std::pair<int, int>>> rows;
                for (const auto* span : route) {
                    if (cancelled && cancelled()) return false;
                    const auto a = span->from(), b = span->to();
                    const float radius =
                        std::max(span->radius0(), span->radius1());
                    const int pad = int(std::ceil(radius));
                    for (int z = std::min(a.y, b.y) - pad;
                         z <= std::max(a.y, b.y) + pad; ++z)
                        rows[z].emplace_back(std::min(a.x, b.x) - pad,
                                             std::max(a.x, b.x) + pad);
                }
                std::unordered_set<uint64_t> checked;
                for (auto& [z, intervals] : rows) {
                    if (cancelled && cancelled()) return false;
                    std::sort(intervals.begin(), intervals.end());
                    int visited = std::numeric_limits<int>::min();
                    for (const auto [left, right] : intervals) {
                        for (int x = std::max(left, visited + 1); x <= right;
                             ++x) {
                            const auto tile = canonical({x, z});
                            const auto key = bucketKey(tile.x, tile.y);
                            if (checked.insert(key).second && !visit(tile, key))
                                return true;
                        }
                        visited = std::max(visited, right);
                    }
                }
                return true;
            };
            if (fitting) {
                const bool levelSections =
                    generatorVersion >= WorldMeta::LevelRiverVersion;
                struct Section {
                    int stage = WORLD_HEIGHT_Y;
                    std::vector<uint64_t> tiles;
                };
                std::unordered_map<uint64_t, Section> sections;
                const auto stationKey = [&](Vec2i point) {
                    const auto p = canonical(point);
                    return bucketKey(p.x, p.y);
                };
                if (!scanChannel([&](Vec2i tile, uint64_t key) {
                        // Reject the empty corners of padded span rectangles
                        // before sampling terrain, water and bank neighbours.
                        const auto& cached = channelAt(tile);
                        if (!cached.channel ||
                            cached.channel->water.reach != reach.id ||
                            cached.channel->distance > cached.channel->radius)
                            return true;
                        const auto column = sample(tile);
                        if (column.water.reach != reach.id) return true;
                        int level = column.water.surfaceY;
                        if (generatorVersion >=
                            WorldMeta::IncisedRiverVersion) {
                            const int ground =
                                terrainAt(tile).uncarvedSurface(tile.x, tile.y);
                            level = std::min(level, std::max(2, ground + 1));
                        }
                        grade.emplace(key, level);
                        if (levelSections) {
                            sections[stationKey(cached.station)]
                                .tiles.push_back(key);
                        }
                        return true;
                    }))
                    return false;
                using Entry = std::pair<int, uint64_t>;
                std::priority_queue<Entry, std::vector<Entry>, std::greater<>>
                    pending;
                std::unordered_map<uint64_t, int> bankSills;
                const auto neighborKey = [&](uint64_t key, Vec2i side) {
                    const auto tile =
                        canonical({int(uint32_t(key)) + side.x,
                                   int(uint32_t(key >> 32)) + side.y});
                    return bucketKey(tile.x, tile.y);
                };
                for (auto& [key, level] : grade) {
                    for (const auto side : sides) {
                        const auto next = neighborKey(key, side);
                        if (grade.contains(next)) continue;
                        const auto bank = sample(
                            {int(uint32_t(next)), int(uint32_t(next >> 32))});
                        const int sill =
                            std::max(bank.ground + 1, bank.water.surfaceY);
                        level = std::max(2, std::min(level, sill));
                        if (!bank.water.wet()) {
                            // Look past a narrow lip on the low side of a
                            // hillside. Follow nearby soil for up to three
                            // blocks of relief, without chasing a cliff or
                            // sampling along the downstream slope.
                            const auto flow = columns.at(key).water.flow;
                            if (levelSections &&
                                std::abs(flow.x * side.x + flow.y * side.y) <
                                    .8f) {
                                auto shoulder = next;
                                for (int d = 2; d <= BankWidth; ++d) {
                                    shoulder = neighborKey(shoulder, side);
                                    if (grade.contains(shoulder)) break;
                                    const Vec2i pos{
                                        int(uint32_t(shoulder)),
                                        int(uint32_t(shoulder >> 32))};
                                    if (sample(pos).water.wet()) break;
                                    const int soil =
                                        terrainAt(pos).uncarvedSurface(pos.x,
                                                                       pos.y);
                                    level = std::min(
                                        level,
                                        std::max({2, sill - 3, soil + 1}));
                                }
                            }
                            const auto [entry, inserted] =
                                bankSills.try_emplace(key, sill);
                            if (!inserted)
                                entry->second = std::min(entry->second, sill);
                        }
                    }
                }
                // First bound the drop between touching cells. At bends the
                // inner bank can have a much shorter path downhill.
                const auto stitch = [&]() {
                    size_t visited = 0;
                    while (!pending.empty()) {
                        if (++visited % 4096 == 0 && cancelled && cancelled())
                            return false;
                        const auto [level, key] = pending.top();
                        pending.pop();
                        if (level != grade.at(key)) continue;
                        for (const auto side : sides) {
                            const auto next = neighborKey(key, side);
                            const auto target = grade.find(next);
                            // Banks also contain the falling entry above this
                            // column's resting surface.
                            const auto bank = bankSills.find(key);
                            const int allowed =
                                bank == bankSills.end()
                                    ? level + 1
                                    : std::max(
                                          2, std::min(level + 1, bank->second));
                            if (target == grade.end() ||
                                target->second <= allowed)
                                continue;
                            target->second = allowed;
                            pending.emplace(allowed, next);
                        }
                    }
                    return true;
                };
                for (const auto [key, level] : grade)
                    pending.emplace(level, key);
                if (!stitch()) return false;
                if (levelSections) {
                    // Fit terraces to the lower side of the bounded grade.
                    // Reapplying the section minimum after every ramp
                    // adjustment would let the inside of a bend cut far
                    // upstream through the outside of the next bend.
                    for (auto& [id, section] : sections)
                        for (const auto key : section.tiles)
                            section.stage =
                                std::min(section.stage, grade.at(key));
                    // Spans run downstream. Branches start from their own
                    // fork, so one delta arm cannot lower its siblings.
                    for (const auto* span : route) {
                        const int steps = std::max(std::abs(int(span->deltaX)),
                                                   std::abs(int(span->deltaZ)));
                        int ceiling = WORLD_HEIGHT_Y;
                        for (int i = 0; i <= steps; ++i) {
                            const double t = double(i) / steps;
                            const Vec2i point{
                                span->fromX +
                                    int(std::lround(t * span->deltaX)),
                                span->fromZ +
                                    int(std::lround(t * span->deltaZ))};
                            const auto found = sections.find(stationKey(point));
                            if (found == sections.end()) continue;
                            auto& stage = found->second.stage;
                            ceiling = stage = std::min(ceiling, stage);
                        }
                    }
                    for (const auto& [id, section] : sections)
                        for (const auto key : section.tiles)
                            if (auto& level = grade.at(key);
                                level > section.stage) {
                                level = section.stage;
                                pending.emplace(level, key);
                            }
                    // Only the approaches to a drop need adjusting again.
                    if (!stitch()) return false;
                }
                for (const auto [key, level] : grade) {
                    const auto& original = channelAt(
                        {int(uint32_t(key)), int(uint32_t(key >> 32))});
                    if (original.channel &&
                        level < original.channel->water.surfaceY)
                        result.grades.emplace_back(key, uint16_t(level));
                }
                return true;
            }
            std::unordered_set<uint64_t> corridor;
            for (const auto* span : route) {
                if (cancelled && cancelled()) return false;
                const auto from = span->from();
                const auto to = span->to();
                const int steps =
                    std::max(std::abs(to.x - from.x), std::abs(to.y - from.y));
                for (int step = 0; step <= steps; ++step) {
                    const double t = double(step) / steps;
                    const int x = int(std::lround(std::lerp(from.x, to.x, t)));
                    const int z = int(std::lround(std::lerp(from.y, to.y, t)));
                    for (int dz = -Corridor; dz <= Corridor; ++dz)
                        for (int dx = -Corridor; dx <= Corridor; ++dx) {
                            const auto p = canonical({x + dx, z + dz});
                            corridor.insert(bucketKey(p.x, p.y));
                        }
                }
            }
            const auto source = canonical(
                reach.lakeSource ? reach.lakeSource->tile : reach.spring.tile);
            const auto belongs = [&](const Column& column) {
                return column.water.depth(column.ground) > 0 &&
                       (column.water.reach == reach.id ||
                        (reach.lakeSource &&
                         column.water.body == reach.lakeSource->body));
            };
            std::vector<std::pair<Vec2i, Column>> queue;
            const auto first = sample(source);
            if (contained && !reach.lakeSource && first.water.reach == reach.id)
                reach.spring.rockY = first.water.topTile() - 1;
            const bool grounded =
                generatorVersion < WorldMeta::GroundedSpringVersion ||
                reach.lakeSource ||
                (first.ground == reach.spring.rockY &&
                 first.water.depth(first.ground) == 1);
            if (grounded && belongs(first)) queue.emplace_back(source, first);
            corridor.erase(bucketKey(source.x, source.y));
            bool connected = false;
            for (size_t i = 0; i < queue.size() && !connected; ++i) {
                if (i % 256 == 0 && cancelled && cancelled()) return false;
                const auto [tile, from] = queue[i];
                for (const auto dir : sides) {
                    const auto next =
                        canonical({tile.x + dir.x, tile.y + dir.y});
                    const auto key = bucketKey(next.x, next.y);
                    if (!corridor.contains(key)) continue;
                    const auto to = sample(next);
                    if (to.water.depth(to.ground) <= 0) continue;
                    const bool overlap =
                        std::min(from.water.surfaceY, to.water.surfaceY) >
                        std::max(from.ground, to.ground) + 1;
                    if (!overlap &&
                        !from.water.fallsToward(to.water, dir.x, dir.y))
                        continue;
                    const bool receives = confluence
                                              ? to.water.reach == reach.receiver
                                              : to.water.body == reach.receiver;
                    if (from.water.reach == reach.id && receives &&
                        from.water.surfaceY >= to.water.surfaceY &&
                        (!reach.lakeSource ||
                         first.water.surfaceY > to.water.surfaceY)) {
                        reach.outlet = next;
                        connected = true;
                        break;
                    }
                    if (belongs(to)) {
                        corridor.erase(key);
                        queue.emplace_back(next, to);
                    }
                }
            }
            if (connected && contained) {
                if (!scanChannel([&](Vec2i tile, uint64_t) {
                        const auto from = sample(tile);
                        if (from.water.reach != reach.id) return true;
                        for (const auto [dx, dz] : sides) {
                            const auto next =
                                canonical({tile.x + dx, tile.y + dz});
                            const auto to = sample(next);
                            const int top = from.water.topTile();
                            if (to.ground > top ||
                                (to.ground == top &&
                                 !terrainAt(next)
                                      .surfaceShape(next.x, next.y)
                                      .code()) ||
                                to.water.fills(top, to.ground))
                                continue;
                            if (to.water.fills(top - 1, to.ground)) {
                                // Within a reach the joined ramp covers
                                // this face, including across a bend.
                                if ((to.water.reach == reach.id &&
                                     from.water.height() - to.water.height() <=
                                         1.01f) ||
                                    from.water.fallsToward(to.water, dx, dz))
                                    continue;
                            }
                            connected = false;
                            result.escaped = true;
                            return false;
                        }
                        return true;
                    }))
                    return false;
            }
            result.connected = connected;
            return true;
        };

        // A change can propagate along an entire graded channel and then
        // into a neighbouring channel. Follow overlaps to closure before
        // retaining grades or connectivity outside the affected regions.
        const bool incremental = contained && !changed.empty();
        std::vector<Regions> touched(reaches.size());
        std::unordered_map<int, std::vector<size_t>> owners;
        for (size_t i = 0; contained && i < reaches.size(); ++i) {
            if (cancelled && cancelled()) return false;
            for (const auto* span : byReach.at(reaches[i].id))
                include(touched[i], *span);
            if (incremental)
                for (int key : touched[i]) owners[key].push_back(i);
        }
        std::vector<bool> affected(reaches.size(), !incremental);
        if (incremental) {
            std::vector<int> pending(changed.begin(), changed.end());
            for (size_t j = 0; j < pending.size(); ++j) {
                for (size_t i : owners[pending[j]]) {
                    if (affected[i]) continue;
                    affected[i] = true;
                    for (int key : touched[i])
                        if (changed.insert(key).second) pending.push_back(key);
                }
            }
            std::erase_if(riverGrade, [&](const auto& entry) {
                return changed.contains(regionAt(int(uint32_t(entry.first)),
                                                 int(entry.first >> 32)));
            });
            changed.clear();
        } else {
            riverGrade.clear();
        }

        std::vector<size_t> indices;
        std::vector<std::vector<size_t>> waves;
        std::unordered_map<int, size_t> nextWave;
        for (size_t i = 0; i < reaches.size(); ++i) {
            if (!affected[i]) {
                results[i].connected = true;
                continue;
            }
            indices.push_back(i);
            if (!contained) continue;
            size_t wave = 0;
            for (int key : touched[i]) wave = std::max(wave, nextWave[key]);
            for (int key : touched[i]) nextWave[key] = wave + 1;
            if (waves.size() <= wave) waves.resize(wave + 1);
            waves[wave].push_back(i);
        }

        // The workers own their terrain caches and write distinct results.
        // Publish grades only after the readers of the previous map finish.
        BS::thread_pool workers(
            std::min<size_t>(surveyWorkers, reaches.size()));
        const auto run = [&](const std::vector<size_t>& indices, bool fitting) {
            if (indices.size() == 1) return inspect(indices.front(), fitting);
            std::atomic<bool> stopped = false;
            try {
                auto jobs = workers.submit_loop(
                    size_t{0}, indices.size(),
                    [&](size_t j) {
                        if (!stopped.load() && !inspect(indices[j], fitting))
                            stopped.store(true);
                    },
                    indices.size());
                jobs.wait();
                jobs.get();
            } catch (...) {
                workers.wait();
                throw;
            }
            return !stopped.load();
        };
        for (const auto& wave : waves) {
            if (!run(wave, true)) return false;
            for (size_t i : wave) {
                riverGrade.insert(results[i].grades.begin(),
                                  results[i].grades.end());
                results[i].grades.clear();
            }
        }
        // With grades fixed, connectivity can be checked independently.
        // Accept confluences in receiver-first order as before.
        riverChecks += indices.size();
        reusedRiverChecks += reaches.size() - indices.size();
        if (!indices.empty() && !run(indices, false)) return false;
        for (size_t i = 0; i < reaches.size(); ++i) {
            const auto& reach = reaches[i];
            if (reach.end == RiverEnd::Confluence &&
                !certified.contains(reach.receiver)) {
                ++missingReceivers;
                continue;
            }
            if (results[i].escaped) ++uncontained;
            if (results[i].connected)
                certified.insert(reach.id);
            else
                ++dryRoutes;
        }
        if (certified.size() == reaches.size()) {
            if (contained)
                for (const auto& reach : reaches)
                    if (!reach.lakeSource)
                        springRock.insert_or_assign(
                            bucketKey(reach.spring.tile.x, reach.spring.tile.y),
                            reach.spring.rockY);
            break;
        }
        for (size_t i = 0; contained && i < reaches.size(); ++i)
            if (!certified.contains(reaches[i].id))
                changed.insert(touched[i].begin(), touched[i].end());
        const auto rejected = [&](const auto& element) {
            return !certified.contains(element.reach);
        };
        std::erase_if(spans, rejected);
        std::erase_if(deltas, rejected);
        std::erase_if(reaches, [&](const Reach& reach) {
            return !certified.contains(reach.id);
        });
        riverIndex.clear();
        riverCeilings.clear();
        springRock.clear();
        for (uint32_t i = 0; i < spans.size(); ++i) indexSpan(i);
        for (const auto& reach : reaches)
            if (!reach.lakeSource)
                springRock.emplace(
                    bucketKey(reach.spring.tile.x, reach.spring.tile.y),
                    reach.spring.rockY);
        indexDeltas();
    }
    anym::measure::count("hydrology rejected dry river routes", dryRoutes);
    anym::measure::count("hydrology rejected uncontained river routes",
                         uncontained);
    anym::measure::count("hydrology rejected missing confluences",
                         missingReceivers);
    return true;
}

const GeneratedHydrology::LakeInflow* GeneratedHydrology::lakeInflowAt(
    int x, int z) const {
    if (isSphere()) {
        const auto canonical = canonicalTile({x, z});
        x = canonical.x;
        z = canonical.y;
    } else if (wrapZ) {
        z = int(WorldWrap::mod(z, height * Side));
    }
    const auto it = lakeInflowTiles.find(bucketKey(x, z));
    return it == lakeInflowTiles.end() ? nullptr : &lakeInflows[it->second];
}

void GeneratedHydrology::buildLakeInflow(const Reach& reach) {
    const auto mouth = reach.outlet;
    const auto channel = riverAt(mouth.x, mouth.y);
    if (!channel || channel->water.reach != reach.id) return;
    const Vec2i canonicalMouth = canonicalTile(mouth);
    const auto compact = reachLakeMasks.find(reach.receiver);
    const auto wet = compact == reachLakeMasks.end()
                         ? footprint((uint64_t(reach.receiver) << 1) | 1)
                         : nullptr;
    if (wet ? wet->ocean : compact->second.ocean) return;
    const auto& masks = wet ? wet->masks : compact->second.masks;
    constexpr size_t Budget = 256;
    struct SurveyRegion {
        explicit SurveyRegion(TerrainNeighborhood input)
            : data(std::move(input)), sampler(data) {}
        TerrainNeighborhood data;
        TerrainSampler sampler;
    };
    std::unordered_map<int, SurveyRegion> neighborhoods;
    std::unordered_map<uint64_t, int> floors;
    const auto floor = [&](Vec2i p) {
        const int region = regionAt(p.x, p.y);
        if (region < 0) return WORLD_HEIGHT_Y;
        const auto mask = masks.find(region);
        if (mask == masks.end() ||
            !mask->second.test(p.y % Side * Side + p.x % Side))
            return WORLD_HEIGHT_Y;
        const auto key = bucketKey(p.x, p.y);
        if (const auto it = floors.find(key); it != floors.end())
            return it->second;
        if (floors.size() >= Budget) return WORLD_HEIGHT_Y;
        auto it = neighborhoods.find(region);
        if (it == neighborhoods.end())
            it = neighborhoods.try_emplace(region, terrain(region)).first;
        const int y = int(std::floor(it->second.sampler.surface(p.x, p.y)));
        return floors.emplace(key, y).first->second;
    };
    if (floor(canonicalMouth) >= WORLD_HEIGHT_Y) return;
    const auto id = lakeInflows.size();
    lakeInflows.push_back({reach.receiver, canonicalMouth, *channel});
    lakeInflowTiles.try_emplace(bucketKey(canonicalMouth.x, canonicalMouth.y),
                                id);
    const int period = periodX();
    auto landing = canonicalMouth;
    // A single thin thread crosses the exposed inlet shelf. Follow the
    // nearest downhill exit on each flat without crossing a dry sill.
    for (int elevation = floor(landing);;) {
        std::vector<Vec2i> flat{landing};
        std::vector<size_t> parent{0};
        std::unordered_set<uint64_t> seen{bucketKey(landing.x, landing.y)};
        bool descended = false;
        for (size_t i = 0; i < flat.size() && !descended; ++i) {
            const auto p = flat[i];
            for (const auto d :
                 std::array<Vec2i, 4>{{{-1, 0}, {1, 0}, {0, -1}, {0, 1}}}) {
                Vec2i q{p.x + d.x, p.y + d.y};
                if (isSphere()) {
                    q = canonicalStep(p, d);
                } else {
                    if (wrapZ) q.y = int(WorldWrap::mod(q.y, height * Side));
                    q.x = int(WorldWrap::mod(q.x, period));
                }
                const int y = floor(q);
                if (y < elevation) {
                    lakeInflowTiles.try_emplace(bucketKey(q.x, q.y), id);
                    for (auto at = i; at; at = parent[at])
                        lakeInflowTiles.try_emplace(
                            bucketKey(flat[at].x, flat[at].y), id);
                    landing = q;
                    elevation = y;
                    descended = true;
                    break;
                }
                if (y == elevation && seen.insert(bucketKey(q.x, q.y)).second) {
                    flat.push_back(q);
                    parent.push_back(i);
                }
            }
        }
        if (!descended) break;
    }
}

Bytes GeneratedHydrology::encodeRiverProfiles(int generatorVersion) const {
    BinaryWriter out;
    out.write(int32_t(generatorVersion));
    const auto point = [&](Vec2i tile) {
        out.write(int32_t(tile.x));
        out.write(int32_t(tile.y));
    };
    out.writeVarint(reaches.size());
    for (const auto& reach : reaches) {
        out.write(reach.id);
        point(reach.spring.tile);
        out.write(int32_t(reach.spring.rockY));
        out.write(uint32_t(reach.spring.unitsPerStep));
        out.write(uint8_t(reach.end));
        point(reach.outlet);
        out.write(reach.receiver);
        out.write(bool(reach.lakeSource));
        if (reach.lakeSource) {
            out.write(reach.lakeSource->body);
            point(reach.lakeSource->tile);
        }
        out.writeVarint(reach.falls.size());
        for (const auto& fall : reach.falls) {
            point(fall.lip);
            point(fall.landing);
            out.write(int32_t(fall.lipY));
            out.write(int32_t(fall.landingY));
            out.write(fall.width);
        }
    }
    // Spans in one reach share their endpoints. Encode deltas and carry
    // the previous endpoint's elevation, depth, and width forward.
    constexpr uint8_t NewChain = 254, LongDelta = 255;
    const auto profile = [&](int level, int depth, uint8_t radius) {
        out.write(uint16_t(level | ((depth - 1) << 11)));
        out.write(radius);
    };
    out.writeVarint(spans.size());
    const Span* previous = nullptr;
    for (const auto& span : spans) {
        const Vec2i from = span.from();
        const Vec2i to = span.to();
        if (!previous || span.reach != previous->reach ||
            from.y != (wrapZ ? WorldWrap::mod(previous->to().y, periodZ())
                             : previous->to().y) ||
            from.x != WorldWrap::mod(previous->to().x, periodX()) ||
            span.level0 != previous->level1 ||
            span.depth0 != previous->depth1 ||
            span.radiusQ0 != previous->radiusQ1) {
            out.write(NewChain);
            point(from);
            out.write(span.reach);
            profile(span.level0, span.depth0, span.radiusQ0);
        }
        const int dx = to.x - from.x;
        const int dz = to.y - from.y;
        if (std::abs(dx) <= 7 && std::abs(dz) <= 7) {
            out.write(uint8_t((dz + 7) * 15 + dx + 7));
        } else {
            out.write(LongDelta);
            point({dx, dz});
        }
        profile(span.level1, span.depth1, span.radiusQ1);
        previous = &span;
    }
    out.writeVarint(lakeInflows.size());
    for (const auto& inlet : lakeInflows) {
        out.write(inlet.body);
        point(inlet.mouth);
        const auto& channel = inlet.channel;
        out.write(int16_t(channel.water.surfaceY));
        out.write(channel.water.reach);
        out.write(channel.water.flow.x);
        out.write(channel.water.flow.y);
        out.write(channel.water.topFill);
        out.write(channel.water.riverDepth);
        out.write(int16_t(channel.bedY));
        out.write(channel.distance);
        out.write(channel.radius);
    }
    std::vector<std::pair<uint64_t, size_t>> tiles(lakeInflowTiles.begin(),
                                                   lakeInflowTiles.end());
    std::sort(tiles.begin(), tiles.end());
    out.writeVarint(tiles.size());
    for (const auto& [tile, inlet] : tiles) {
        out.write(tile);
        out.writeVarint(inlet);
    }
    if (generatorVersion >= WorldMeta::DeltaVersion) {
        out.writeVarint(deltas.size());
        for (const auto& delta : deltas) {
            out.write(delta.x);
            out.write(delta.z);
            out.write(delta.dirX);
            out.write(delta.dirZ);
            out.write(delta.length);
            out.write(delta.halfWidth);
            out.write(int32_t(delta.stage));
            out.write(delta.reach);
            out.write(delta.seed);
            if (generatorVersion >= WorldMeta::CertifiedDeltaVersion) {
                out.writeVarint(delta.outlets.size());
                for (const auto& outlet : delta.outlets) {
                    point(outlet.inlet);
                    point(outlet.mouth);
                    out.write(outlet.capacity);
                }
            }
        }
    }
    if (generatorVersion >= WorldMeta::ContainedRiverVersion) {
        std::vector<std::pair<uint64_t, uint16_t>> grade(riverGrade.begin(),
                                                         riverGrade.end());
        std::sort(grade.begin(), grade.end());
        out.writeVarint(grade.size());
        for (const auto [column, level] : grade) {
            out.write(column);
            out.write(level);
        }
    }
    return out.take();
}

bool GeneratedHydrology::restoreRiverProfiles(ByteView bytes,
                                              int generatorVersion) {
    try {
        const bool wideRivers = generatorVersion >= WorldMeta::WideRiverVersion;
        const float maxWidth = wideRivers ? float(MaxRiverWidth) : 14.f;
        BinaryReader in(bytes);
        if (in.read<int32_t>() != generatorVersion) return false;
        const auto check = [](bool valid) {
            if (!valid) throw SerializationError("invalid river profile cache");
        };
        const auto count = [&](size_t recordBytes) {
            const auto size = in.readVarint();
            check(size <= in.remaining() / recordBytes);
            return size_t(size);
        };
        const auto inWorld = [&](Vec2i p) {
            return p.x >= 0 && p.x < periodX() && p.y >= 0 &&
                   p.y < height * Side;
        };
        const auto point = [&](bool canonical = true) {
            const Vec2i p{in.read<int32_t>(), in.read<int32_t>()};
            if (canonical) check(inWorld(p));
            return p;
        };
        const auto validLevel = [](int level) {
            return level > 0 && level <= WORLD_HEIGHT_Y;
        };

        std::unordered_set<uint32_t> ids;
        std::vector<Reach> loadedReaches(count(35));
        for (auto& reach : loadedReaches) {
            reach.id = in.read<uint32_t>();
            reach.spring.tile = point();
            reach.spring.rockY = in.read<int32_t>();
            reach.spring.unitsPerStep = in.read<uint32_t>();
            reach.end = RiverEnd(in.read<uint8_t>());
            reach.outlet = point();
            reach.receiver = in.read<uint32_t>();
            check(reach.id &&
                  unsigned(reach.end) <= unsigned(RiverEnd::ClosedBasin));
            check(reach.spring.rockY >= 0 &&
                  reach.spring.rockY < WORLD_HEIGHT_Y &&
                  reach.spring.unitsPerStep <= SpringUnits);
            if (reach.end == RiverEnd::Lake)
                check(basins.contains(reach.receiver));
            if (reach.end == RiverEnd::Confluence)
                check(ids.contains(reach.receiver));
            check(ids.insert(reach.id).second);
            if (in.read<bool>()) {
                reach.lakeSource = LakeOutlet{in.read<uint32_t>(), point()};
                check(basins.contains(reach.lakeSource->body));
            }
            reach.falls.resize(count(28));
            for (auto& fall : reach.falls) {
                fall = {point(), point(false), in.read<int32_t>(),
                        in.read<int32_t>(), in.read<float>()};
                check(std::abs(int64_t(fall.landing.x) - fall.lip.x) <=
                          RiverBucket &&
                      std::abs(int64_t(fall.landing.y) - fall.lip.y) <=
                          RiverBucket &&
                      (wrapZ ||
                       (fall.landing.y >= 0 && fall.landing.y < periodZ())) &&
                      validLevel(fall.lipY) && validLevel(fall.landingY) &&
                      fall.lipY > fall.landingY && fall.width > 0 &&
                      fall.width <= maxWidth);
            }
        }
        constexpr uint8_t NewChain = 254, LongDelta = 255;
        struct Profile {
            int level, depth;
            float radius;
        };
        const auto profile = [&] {
            const auto packed = in.read<uint16_t>();
            const auto radius = in.read<uint8_t>();
            const int level = packed & 2047;
            check(validLevel(level) && radius >= 5 &&
                  (wideRivers || radius <= 28));
            return Profile{level, (packed >> 11) + 1,
                           Span::decodeRadius(radius)};
        };
        std::vector<Span> loadedSpans;
        const auto spanCount = count(4);
        loadedSpans.reserve(spanCount);
        Vec2i from{};
        Profile start{};
        uint32_t reach = 0;
        for (size_t i = 0; i < spanCount; ++i) {
            auto delta = in.read<uint8_t>();
            if (delta == NewChain) {
                from = point();
                reach = in.read<uint32_t>();
                check(ids.contains(reach));
                start = profile();
                delta = in.read<uint8_t>();
            }
            check(reach && (delta < 225 || delta == LongDelta));
            const auto offset = delta == LongDelta ? point(false)
                                                   : Vec2i{int(delta % 15) - 7,
                                                           int(delta / 15) - 7};
            check((offset.x || offset.y) &&
                  std::abs(int64_t(offset.x)) <= RiverBucket &&
                  std::abs(int64_t(offset.y)) <= RiverBucket);
            // The span uses a local, unwrapped endpoint. Only the next
            // span's origin belongs in canonical map coordinates.
            const Vec2i to{from.x + offset.x, from.y + offset.y};
            const int nextZ =
                wrapZ ? int(WorldWrap::mod(to.y, periodZ())) : to.y;
            check(nextZ >= 0 && nextZ < height * Side);
            const auto end = profile();
            loadedSpans.emplace_back(from, to, start.level, end.level,
                                     start.depth, end.depth, start.radius,
                                     end.radius, reach);
            from = {int(WorldWrap::mod(to.x, periodX())), nextZ};
            start = end;
        }
        std::vector<LakeInflow> loadedInflows(count(38));
        for (auto& inlet : loadedInflows) {
            inlet.body = in.read<uint32_t>();
            inlet.mouth = point();
            auto& channel = inlet.channel;
            channel.water = {in.read<int16_t>(),
                             0,
                             in.read<uint32_t>(),
                             {in.read<float>(), in.read<float>()}};
            channel.water.topFill = in.read<uint8_t>();
            channel.water.riverDepth = in.read<uint8_t>();
            channel.bedY = in.read<int16_t>();
            channel.distance = in.read<float>();
            channel.radius = in.read<float>();
            check(basins.contains(inlet.body) &&
                  ids.contains(channel.water.reach) &&
                  validLevel(channel.water.surfaceY) && channel.water.topFill &&
                  channel.water.riverDepth <= MaxRiverDepth &&
                  std::abs(channel.water.flow.x) <= 1 &&
                  std::abs(channel.water.flow.y) <= 1 && channel.bedY >= 0 &&
                  channel.bedY < channel.water.surfaceY &&
                  channel.distance >= 0 && channel.distance <= 10.f &&
                  channel.radius >= 1.25f && channel.radius <= maxWidth * .5f);
        }
        std::unordered_map<uint64_t, size_t> loadedTiles;
        const auto tiles = count(9);
        loadedTiles.reserve(tiles);
        for (size_t i = 0; i < tiles; ++i) {
            const auto key = in.read<uint64_t>();
            const auto id = in.readVarint();
            check(uint32_t(key) < unsigned(periodX()) &&
                  key >> 32 < unsigned(height * Side) &&
                  id < loadedInflows.size());
            check(loadedTiles.emplace(key, size_t(id)).second);
        }
        std::vector<DeltaFan> loadedDeltas;
        if (generatorVersion >= WorldMeta::DeltaVersion) {
            loadedDeltas.resize(
                count(6 * sizeof(double) + 3 * sizeof(uint32_t)));
            for (auto& delta : loadedDeltas) {
                delta.x = in.read<double>();
                delta.z = in.read<double>();
                delta.dirX = in.read<double>();
                delta.dirZ = in.read<double>();
                delta.length = in.read<double>();
                delta.halfWidth = in.read<double>();
                delta.stage = in.read<int32_t>();
                delta.reach = in.read<uint32_t>();
                delta.seed = in.read<uint32_t>();
                const double magnitude = std::hypot(delta.dirX, delta.dirZ);
                check(std::isfinite(delta.x) && std::isfinite(delta.z) &&
                      std::isfinite(delta.length) &&
                      std::isfinite(delta.halfWidth) && delta.length > 0 &&
                      delta.halfWidth > 0 && std::abs(magnitude - 1.0) < 1e-3 &&
                      validLevel(delta.stage) && ids.contains(delta.reach));
                if (generatorVersion >= WorldMeta::CertifiedDeltaVersion) {
                    delta.outlets.resize(count(18));
                    check(delta.outlets.size() >= 3 &&
                          delta.outlets.size() <= 5);
                    std::unordered_set<uint64_t> mouths;
                    for (auto& outlet : delta.outlets) {
                        outlet.inlet = point();
                        outlet.mouth = point();
                        outlet.capacity = in.read<uint16_t>();
                        check(outlet.capacity > 0 &&
                              mouths
                                  .insert(
                                      bucketKey(outlet.mouth.x, outlet.mouth.y))
                                  .second);
                    }
                }
            }
        }
        decltype(riverGrade) loadedGrade;
        if (generatorVersion >= WorldMeta::ContainedRiverVersion) {
            const auto size = count(10);
            loadedGrade.reserve(size);
            for (size_t i = 0; i < size; ++i) {
                const auto column = in.read<uint64_t>();
                const auto level = in.read<uint16_t>();
                check(inWorld({int(uint32_t(column)),
                               int(uint32_t(column >> 32))}) &&
                      validLevel(level) &&
                      loadedGrade.emplace(column, level).second);
            }
        }
        check(in.atEnd());
        reaches = std::move(loadedReaches);
        lakeInflows = std::move(loadedInflows);
        lakeInflowTiles = std::move(loadedTiles);
        deltas = std::move(loadedDeltas);
        spans = std::move(loadedSpans);
        riverGrade = std::move(loadedGrade);
        spansCanonical_ = isSphere();
        for (uint32_t i = 0; i < spans.size(); ++i) indexSpan(i);
        for (const auto& reach : reaches)
            if (!reach.lakeSource)
                springRock.emplace(
                    bucketKey(reach.spring.tile.x, reach.spring.tile.y),
                    reach.spring.rockY);
        return true;
    } catch (const SerializationError&) {
        // A missing or obsolete cache can always be reconstructed from RIVR.
        return false;
    }
}
