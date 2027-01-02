#include "world/sky/sky_diffuse_map.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <numbers>

namespace {
constexpr float Open = -30000.f;
constexpr int ReachTiles = 48;
constexpr float FineCell = 4.f;

// All probes lie on the same fine-grid boundary. Build the crossed
// intervals once in probe-relative tiles, including the 48-tile endpoint.
// Stagger the rings like DiffuseSkylight to reduce axis-aligned streaks.
struct Interval {
    int dx, dz;
    float low, high;
};
const auto Rays = [] {
    std::array<std::vector<Interval>, 32> rays;
    for (int ring = 0; ring < 4; ++ring) {
        const float vy = (ring + .5f) / 4.f;
        const float horizontal = std::sqrt(1 - vy * vy);
        for (int i = 0; i < 8; ++i) {
            const float a =
                (i + .125f + .25f * ring) * std::numbers::pi_v<float> / 4;
            const float vx = horizontal * std::cos(a),
                        vz = horizontal * std::sin(a);
            const float stepX = FineCell / std::abs(vx),
                        stepZ = FineCell / std::abs(vz);
            float nextX = stepX, nextZ = stepZ, enter = 0;
            int x = vx < 0 ? -1 : 0, z = vz < 0 ? -1 : 0;
            while (enter < ReachTiles) {
                const float leave = std::min({nextX, nextZ, float(ReachTiles)});
                rays[ring * 8 + i].push_back({x, z, enter * vy, leave * vy});
                if (nextX == leave) {
                    x += vx < 0 ? -1 : 1;
                    nextX += stepX;
                }
                if (nextZ == leave) {
                    z += vz < 0 ? -1 : 1;
                    nextZ += stepZ;
                }
                enter = leave;
            }
        }
    }
    return rays;
}();

constexpr uint16_t packHalf(float height) {
    const auto bits = std::bit_cast<uint32_t>(height);
    const uint32_t sign = (bits >> 16) & 0x8000;
    const int exponent = int((bits >> 23) & 0xff) - 127;
    const uint32_t mantissa = bits & 0x7fffff;
    if (exponent > 15) {
        const uint32_t nan = exponent == 128 && mantissa ? 0x200 : 0;
        return uint16_t(sign | 0x7c00 | nan);
    }
    if (exponent >= -14) {
        const uint32_t base = uint32_t(exponent + 15) << 10;
        return uint16_t(sign | (base + ((mantissa + 0x1000) >> 13)));
    }
    if (exponent < -25) return uint16_t(sign);
    const int shift = -exponent - 1;
    const uint32_t significand = mantissa | 0x800000;
    return uint16_t(sign | ((significand + (1u << (shift - 1))) >> shift));
}
}  // namespace

void SkyDiffuseMap::build(double eyeX, double eyeZ,
                          std::span<const float> ground,
                          std::span<const float> top,
                          std::span<const uint64_t> solid) {
    centreX = snapped(eyeX);
    centreZ = snapped(eyeZ);
    minX = centreX - Extent / 2.0;
    minZ = centreZ - Extent / 2.0;
    built = true;
    const size_t count = size_t(Size) * Size;
    data.assign(count * 4, 0);
    halves.assign(count * 4, 0);
    if (ground.size() != size_t(FineSize) * FineSize ||
        top.size() != ground.size() ||
        solid.size() != ground.size() * FineWords)
        return;

    auto groundAt = [&](int fx, int fz) -> float {
        if (fx < 0 || fz < 0 || fx >= FineSize || fz >= FineSize) return Open;
        return ground[size_t(fz) * FineSize + fx];
    };
    auto topAt = [&](int fx, int fz) -> float {
        if (fx < 0 || fz < 0 || fx >= FineSize || fz >= FineSize) return Open;
        return top[size_t(fz) * FineSize + fx];
    };
    const size_t fineCount = size_t(FineSize) * FineSize;
    std::vector<uint8_t> hasSolid(fineCount, 0);
    for (size_t i = 0; i < fineCount; ++i) {
        const uint64_t* words = &solid[i * FineWords];
        for (int w = 0; w < FineWords; ++w)
            if (words[w]) {
                hasSolid[i] = 1;
                break;
            }
    }
    auto solidRange = [&](int fx, int fz, int y0, int y1) -> bool {
        if (fx < 0 || fz < 0 || fx >= FineSize || fz >= FineSize) return false;
        if (!hasSolid[size_t(fz) * FineSize + fx]) return false;
        y0 = std::max(y0, 0);
        y1 = std::min(y1, FineCellsY - 1);
        if (y0 > y1) return false;
        const uint64_t* column =
            &solid[(size_t(fz) * FineSize + fx) * FineWords];
        const int w0 = y0 >> 6, w1 = y1 >> 6;
        const uint64_t mask0 = ~uint64_t{0} << (y0 & 63);
        const uint64_t mask1 = (y1 & 63) == 63
                                   ? ~uint64_t{0}
                                   : (uint64_t{1} << ((y1 & 63) + 1)) - 1;
        if (w0 == w1) return (column[w0] & mask0 & mask1) != 0;
        if (column[w0] & mask0) return true;
        for (int w = w0 + 1; w < w1; ++w)
            if (column[w]) return true;
        return (column[w1] & mask1) != 0;
    };

    constexpr float RayCount = Rays.size() + 1;
    const auto visibilityPair = [&](int startX, float gy, float ty, int startZ,
                                    float& groundVisible, float& topVisible) {
        float sumGround = 0, sumTop = 0;
        for (const auto& ray : Rays) {
            bool lower = true, upper = true;
            for (const auto& cell : ray) {
                const int x = startX + cell.dx, z = startZ + cell.dz;
                if (x < 0 || z < 0 || x >= FineSize || z >= FineSize) break;
                const auto index = size_t(z) * FineSize + x;
                const float threshold = ground[index] - cell.low - .05f;
                lower &= gy >= threshold;
                upper &= ty >= threshold;
                if (hasSolid[index]) {
                    const auto blocked = [&](float y) {
                        return solidRange(
                            x, z, int((y + cell.low) / FineCell),
                            int((y + cell.high - .001f) / FineCell));
                    };
                    if (lower && blocked(gy)) lower = false;
                    if (upper && blocked(ty)) upper = false;
                }
                if (!lower && !upper) break;
            }
            const auto& end = ray.back();
            const float horizon =
                topAt(startX + end.dx, startZ + end.dz) - end.high - .05f;
            if (lower && gy >= horizon) ++sumGround;
            if (upper && ty >= horizon) ++sumTop;
        }
        // Zenith: any structure cell above the point blocks the ray.
        const int groundCell = std::max(0, int(std::floor(gy / FineCell)));
        if (!solidRange(startX, startZ, groundCell, FineCellsY - 1))
            sumGround += 1;
        const int topCell = std::max(0, int(std::floor(ty / FineCell)));
        if (!solidRange(startX, startZ, topCell, FineCellsY - 1)) sumTop += 1;
        groundVisible = sumGround / RayCount;
        topVisible = sumTop / RayCount;
    };

    std::vector<float> groundExposure(count, 1.f);
    for (int tz = 0; tz < Size; ++tz)
        for (int tx = 0; tx < Size; ++tx) {
            const size_t i = size_t(tz) * Size + tx;
            const int fx = 2 * tx + 1, fz = 2 * tz + 1;
            const float g = groundAt(fx, fz);
            const float t = topAt(fx, fz);
            const bool open = g <= Open + 1;
            if (open) {
                data[i * 4] = 1;
                data[i * 4 + 1] = 1;
                data[i * 4 + 2] = 0;
                data[i * 4 + 3] = 1;
                continue;
            }
            const float groundY = g;
            const float topY = t > Open + 1 && t >= g ? t : g;
            const float refY = std::max(topY, groundY + 24.f);
            float groundVis = 0, topVis = 0;
            visibilityPair(fx, groundY + .5f, refY + .5f, fz, groundVis,
                           topVis);
            groundExposure[i] = groundVis;
            data[i * 4] = groundExposure[i];
            data[i * 4 + 1] = topVis;
            data[i * 4 + 2] = groundY;
            data[i * 4 + 3] = refY;
        }

    // One bounce from a brighter nearby floor, like the detailed field.
    const std::array<std::pair<int, int>, 4> cardinals{
        {{1, 0}, {-1, 0}, {0, 1}, {0, -1}}};
    for (int tz = 0; tz < Size; ++tz)
        for (int tx = 0; tx < Size; ++tx) {
            const size_t i = size_t(tz) * Size + tx;
            const float own = groundExposure[i];
            if (own <= 0 || own >= 1) continue;
            const float ownY = data[i * 4 + 2];
            float bounce = 0;
            float weight = .16f;
            for (int step = 1; step <= 2; ++step, weight *= .6f)
                for (const auto& [dx, dz] : cardinals) {
                    const int nx = tx + dx * step, nz = tz + dz * step;
                    if (nx < 0 || nz < 0 || nx >= Size || nz >= Size) continue;
                    const size_t n = size_t(nz) * Size + nx;
                    const float otherY = data[n * 4 + 2];
                    if (otherY <= Open + 1 || std::abs(otherY - ownY) > 4.f)
                        continue;
                    bounce =
                        std::max(bounce, weight * (groundExposure[n] - own));
                }
            data[i * 4] = std::clamp(own + bounce, 0.f, 1.f);
        }
    // Open texels already wrote their exposure; bounce only changes terrain.
    for (size_t i = 0; i < data.size(); ++i) halves[i] = packHalf(data[i]);
}

float SkyDiffuseMap::exposure(double x, double y, double z) const {
    if (!built || data.empty()) return 0;
    const double u = (x - minX) / Extent, v = (z - minZ) / Extent;
    if (u < 0 || u > 1 || v < 0 || v > 1) return 0;
    const double at = (x - minX) / TilesPerTexel - 0.5;
    const double az = (z - minZ) / TilesPerTexel - 0.5;
    const int bx = int(std::floor(at)), bz = int(std::floor(az));
    const float fx = float(at - bx), fz = float(az - bz);
    const auto fetch = [&](int tx, int tz, int channel) {
        tx = std::clamp(tx, 0, Size - 1);
        tz = std::clamp(tz, 0, Size - 1);
        return data[(size_t(tz) * Size + tx) * 4 + channel];
    };
    const auto channel = [&](int c) {
        const float a = fetch(bx, bz, c), b = fetch(bx + 1, bz, c);
        const float d = fetch(bx, bz + 1, c), e = fetch(bx + 1, bz + 1, c);
        const float top = a + (b - a) * fx;
        const float bottom = d + (e - d) * fx;
        return top + (bottom - top) * fz;
    };
    const float ground = channel(0), upper = channel(1);
    const float groundY = channel(2), upperY = channel(3);
    // The coarse map has no cave cavities. Below the local ground only the
    // detailed diffuse volume knows the real fill, so stay dark here.
    if (y < groundY - 2.0) return 0;
    const float span = std::max(upperY - groundY, 1.f);
    const float k = std::clamp(float((y - groundY) / span), 0.f, 1.f);
    return ground + (upper - ground) * k;
}
