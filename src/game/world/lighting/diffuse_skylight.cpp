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

namespace {
bool solidAt(const voxel_light::Cell& cell, Vec3 local) {
    if (!cell.opacity) return false;
    // A zero-length segment reports occupancy at its start only.
    return voxel_light::rayOpacity(cell, local, {0, 1, 0}, 0, 0) > 0;
}

float exitDistance(Vec3 local, Vec3 direction) {
    float exit = std::numeric_limits<float>::infinity();
    const float l[] = {local.x, local.y, local.z};
    const float d[] = {direction.x, direction.y, direction.z};
    for (int i = 0; i < 3; ++i) {
        if (d[i] > 0)
            exit = std::min(exit, (1 - l[i]) / d[i]);
        else if (d[i] < 0)
            exit = std::min(exit, -l[i] / d[i]);
    }
    return exit;
}
}  // namespace

voxel_light::Cell DiffuseSkylight::cell(TilePos p, const Column* column) const {
    if (inputs.loaded)
        if (auto actual = inputs.loaded(p)) return *actual;
    return column ? column->cellAt(p.y) : voxel_light::Cell(Opaque);
}

float DiffuseSkylight::trace(TilePos p, Vec3 local, Vec3 direction) const {
    // Traverse every crossed voxel, even on shallow rays. Keep arithmetic
    // relative to the probe to preserve sub-tile precision on large maps.
    const float d[] = {direction.x, direction.y, direction.z};
    const float l[] = {local.x, local.y, local.z};
    int offset[3]{};
    float stride[3], next[3];
    for (int i = 0; i < 3; ++i) {
        stride[i] = d[i] == 0 ? std::numeric_limits<float>::infinity()
                              : std::abs(1 / d[i]);
        next[i] = d[i] > 0   ? (1 - l[i]) * stride[i]
                  : d[i] < 0 ? l[i] * stride[i]
                             : std::numeric_limits<float>::infinity();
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
            Vec3 origin{local.x - offset[0], local.y - offset[1],
                        local.z - offset[2]};
            Vec3 ray = direction;
            if (image.turn == SurfaceTurn::Rotate180) {
                origin.x = 1 - origin.x;
                origin.z = 1 - origin.z;
                ray.x = -ray.x;
                ray.z = -ray.z;
            }
            remaining -=
                voxel_light::rayOpacity(material, origin, ray, enter, leave);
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
        for (const auto& ray : Directions)
            it->second += trace(p, {.5f, .5f, .5f}, ray);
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

DiffuseSample DiffuseSkylight::sampleAt(TilePos position, Vec3 local) {
    if (!inputs.sunlit || position.y < 0) return {};
    const auto image =
        inputs.topology.canonicalTile(position.x, position.z, position.y);
    const auto p = image.canonical;
    local.x = std::clamp(local.x, 0.f, 1.f);
    local.y = std::clamp(local.y, 0.f, 1.f);
    local.z = std::clamp(local.z, 0.f, 1.f);
    if (image.turn == SurfaceTurn::Rotate180) {
        local.x = 1 - local.x;
        local.z = 1 - local.z;
    }
    float visibility = 0;
    for (const auto& ray : Directions) visibility += trace(p, local, ray);
    visibility /= Directions.size();
    DiffuseSample result{visibility};
    const auto material = cell(p, inputs.column(p.x, p.z));
    if (result.visibility == 1 || solidAt(material, local)) return result;

    // Bounce along clear horizontal paths. A shaped or compound cell checks
    // its own geometry from the probe to the cell boundary before leaving.
    for (auto& step : voxel_light::Steps) {
        if (step[1]) continue;
        const Vec3 direction{float(step[0]), 0, float(step[2])};
        if (material.opacity &&
            voxel_light::rayOpacity(material, local, direction, 0,
                                    exitDistance(local, direction)) > 0)
            continue;
        float weight = .24f;
        for (int i = 1; i <= 4; ++i, weight *= .6f) {
            const auto q =
                inputs.topology
                    .canonicalTile(p.x + i * step[0], p.z + i * step[2], p.y)
                    .canonical;
            const auto* column = inputs.column(q.x, q.z);
            if (!column || cell(q, column).opacity) break;
            if (cell({q.x, q.y - 1, q.z}, column).solidOpaque())
                result.bounce = std::max(
                    result.bounce,
                    weight * (this->visibility(q) - result.visibility));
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
