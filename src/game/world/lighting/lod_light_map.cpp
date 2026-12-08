#include "world/lighting/lod_light_map.hpp"

#include <algorithm>
#include <cmath>
#include <queue>

#include "world/world_wrap.hpp"

bool LodLightMap::stale(double eyeX, double eyeZ,
                        uint64_t registryVersion) const {
    return !built || snapped(eyeX) != centreX || snapped(eyeZ) != centreZ ||
           registryVersion != version;
}

void LodLightMap::build(const LightSourceRegistry& registry, double eyeX,
                        double eyeZ, int periodX, int periodZ) {
    centreX = snapped(eyeX);
    centreZ = snapped(eyeZ);
    minX = centreX - Extent / 2.0;
    minZ = centreZ - Extent / 2.0;
    version = registry.version();
    built = true;
    included = 0;
    data.assign(size_t(Size) * Size * 4, 0.f);
    strongest.assign(size_t(Size) * Size, 0.f);
    if (litMark.size() != size_t(Size) * Size)
        litMark.assign(size_t(Size) * Size, 0);
    nextLit.clear();

    // Keep only the lights that matter most to the visible glow. A lava field
    // can register thousands of identical emitters; splatting all of them
    // made a 0.5 s rebuild cost most of a frame.
    struct Candidate {
        const LightSource* source;
        double lx, lz;
        double score;  // distance to the map edge the light can reach
        bool operator<(const Candidate& other) const {
            return score < other.score;  // max-heap: worst candidate on top
        }
    };
    std::priority_queue<Candidate> best;
    registry.forEachNear(
        centreX, centreZ, Extent / 2.0 + LightEmission::NearRange, periodX,
        [&](LightSourceRegistry::Id, const LightSource& s) {
            const auto& e = s.emission;
            if (!e.emits() || e.isFar() || s.sealed()) return;
            const double lx =
                centreX + WorldWrap::deltaf(s.position[0], centreX, periodX);
            const double lz =
                periodZ > 0 ? centreZ + WorldWrap::deltaf(s.position[2],
                                                          centreZ, periodZ)
                            : s.position[2];
            if (lx < minX - e.radius || lx > minX + Extent + e.radius ||
                lz < minZ - e.radius || lz > minZ + Extent + e.radius)
                return;
            const double dx = lx - eyeX, dz = lz - eyeZ;
            const double score = std::hypot(dx, dz) - e.radius;
            const Candidate candidate{&s, lx, lz, score};
            if (best.size() < MaxIncludedLights) {
                best.push(candidate);
            } else if (score < best.top().score) {
                best.pop();
                best.push(candidate);
            }
        },
        periodZ);

    while (!best.empty()) {
        const auto candidate = best.top();
        best.pop();
        const auto& s = *candidate.source;
        const auto& e = s.emission;
        const double tx = (candidate.lx - minX) / TilesPerTexel;
        const double tz = (candidate.lz - minZ) / TilesPerTexel;
        const int reach = int(std::ceil(e.radius / TilesPerTexel)) + 1;
        const int x0 = std::max(0, int(tx) - reach),
                  x1 = std::min(Size - 1, int(tx) + reach);
        const int z0 = std::max(0, int(tz) - reach),
                  z1 = std::min(Size - 1, int(tz) + reach);
        if (x0 > x1 || z0 > z1) continue;
        ++included;
        for (int z = z0; z <= z1; ++z)
            for (int x = x0; x <= x1; ++x) {
                const double cx = minX + (x + 0.5) * TilesPerTexel;
                const double cz = minZ + (z + 0.5) * TilesPerTexel;
                const float v = e.attenuation(
                    float(std::hypot(cx - candidate.lx, cz - candidate.lz)));
                if (v <= 0) continue;
                const size_t i = size_t(z) * Size + x;
                if (!litMark[i]) {
                    litMark[i] = 1;
                    nextLit.push_back(uint32_t(i));
                }
                for (int c = 0; c < 3; ++c) data[i * 4 + c] += e.color[c] * v;
                if (v > strongest[i]) {
                    strongest[i] = v;
                    data[i * 4 + 3] = float(s.position[1]);
                }
            }
    }
    for (const auto index : nextLit) litMark[index] = 0;
    lit.swap(nextLit);
}

std::array<float, 4> LodLightMap::at(double x, double z) const {
    if (!built) return {0, 0, 0, 0};
    const int tx = int(std::floor((x - minX) / TilesPerTexel));
    const int tz = int(std::floor((z - minZ) / TilesPerTexel));
    if (tx < 0 || tz < 0 || tx >= Size || tz >= Size) return {0, 0, 0, 0};
    const size_t i = (size_t(tz) * Size + tx) * 4;
    return {data[i], data[i + 1], data[i + 2], data[i + 3]};
}
