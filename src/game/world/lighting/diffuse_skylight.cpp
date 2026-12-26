#include "world/lighting/diffuse_skylight.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>

namespace sky {
namespace {
// Equal intervals in sin(elevation) give equal solid angles. Offset
// successive rings to avoid repeatedly sampling the same grid edges.
const auto Directions = [] {
    std::array<Vec3, 49> rays{};
    rays.back() = {0, 1, 0};
    for (int ring = 0; ring < 4; ++ring) {
        const float y = (ring + .5f) / 4;
        const float r = std::sqrt(1 - y * y);
        for (int i = 0; i < 12; ++i) {
            const float a =
                (i + .125f + .25f * ring) * std::numbers::pi_v<float> / 6;
            rays[ring * 12 + i] = {r * std::cos(a), y, r * std::sin(a)};
        }
    }
    return rays;
}();
}  // namespace

voxel_light::Cell DiffuseSkylight::cell(TilePos p, const Column* column) const {
    if (inputs.loaded)
        if (auto actual = inputs.loaded(p)) return *actual;
    return column ? column->cellAt(p.y) : voxel_light::Cell(Opaque);
}

float DiffuseSkylight::trace(TilePos p, Vec3 direction) const {
    // Traverse every crossed voxel, even on shallow rays. Keep arithmetic
    // relative to the probe to preserve sub-tile precision on large maps.
    const float d[] = {direction.x, direction.y, direction.z};
    int offset[3]{};
    float stride[3], next[3];
    for (int i = 0; i < 3; ++i) {
        stride[i] = d[i] == 0 ? std::numeric_limits<float>::infinity()
                              : std::abs(1 / d[i]);
        next[i] = .5f * stride[i];
    }
    int remaining = Opaque;
    float enter = 0;
    for (;;) {
        const float leave = std::min({next[0], next[1], next[2], float(Reach)});
        const auto image = inputs.topology.canonicalTile(
            p.x + offset[0], p.z + offset[2], p.y + offset[1]);
        const auto at = image.canonical;
        const auto* column = inputs.column(at.x, at.z);
        const auto material = cell(at, column);
        if (material.opacity) {
            Vec3 origin{.5f - offset[0], .5f - offset[1], .5f - offset[2]};
            Vec3 local = direction;
            if (image.turn == SurfaceTurn::Rotate180) {
                origin.x = 1 - origin.x;
                origin.z = 1 - origin.z;
                local.x = -local.x;
                local.z = -local.z;
            }
            remaining -=
                voxel_light::rayOpacity(material, origin, local, enter, leave);
            if (remaining <= 0) return 0;
        }
        // At the horizon of the snapshot require an open path overhead.
        if (leave == Reach)
            return column ? std::max(
                                0, remaining + column->direct(at.y) - Opaque) /
                                float(Opaque)
                          : 0;
        for (int i = 0; i < 3; ++i)
            if (next[i] == leave) {
                offset[i] += d[i] > 0 ? 1 : -1;
                next[i] += stride[i];
            }
        enter = leave;
    }
}

float DiffuseSkylight::visibility(TilePos p) {
    auto [it, inserted] = visible.try_emplace(p, 0);
    if (inserted) {
        for (const auto& ray : Directions) it->second += trace(p, ray);
        it->second /= Directions.size();
    }
    return it->second;
}

DiffuseSample DiffuseSkylight::sample(TilePos position) {
    if (!inputs.sunlit || position.y < 0) return {};
    const auto p =
        inputs.topology.canonicalTile(position.x, position.z, position.y)
            .canonical;
    DiffuseSample result{visibility(p)};
    if (result.visibility == 1 || cell(p, inputs.column(p.x, p.z)).opacity)
        return result;

    // One reflection from the brightest nearby floor. Require clear air
    // along the whole segment. Never feed reflected or voxel light back in.
    for (auto& step : voxel_light::Steps) {
        if (step[1]) continue;
        float weight = .24f;
        for (int i = 1; i <= 4; ++i, weight *= .6f) {
            const auto q =
                inputs.topology
                    .canonicalTile(p.x + i * step[0], p.z + i * step[2], p.y)
                    .canonical;
            const auto* column = inputs.column(q.x, q.z);
            if (!column || cell(q, column).opacity) break;
            if (cell({q.x, q.y - 1, q.z}, column).solidOpaque())
                result.bounce =
                    std::max(result.bounce,
                             weight * (visibility(q) - result.visibility));
        }
    }
    return result;
}

DiffuseSkylight::Grid DiffuseSkylight::slice(int chunkX, int y, int chunkZ) {
    Grid grid{};
    size_t index = 0;
    for (int z = 0; z < Chunk::SIZE_Z; z += Spacing)
        for (int x = 0; x < Chunk::SIZE_X; x += Spacing)
            grid[index++] = sample(
                {chunkX * Chunk::SIZE_X + x, y, chunkZ * Chunk::SIZE_Z + z});
    return grid;
}
}  // namespace sky
