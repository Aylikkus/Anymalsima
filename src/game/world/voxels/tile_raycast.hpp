#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>

#include "world/chunk/chunk_manager.hpp"

struct TileRaycastHit {
    int tx, ty, tz;  // canonical tile coordinates, Y up
    Tile tile;
    TileShape shape;
    float distance;
    Vec3 position;  // world-space position in the ray's copy of the world
    Vec3 normal;    // geometric outward normal, zero for an inside hit
    TilePos placementOffset;
    tile_geometry::PieceId pieceId;
    SolidCellRevision revision;
};

// The direction is unit length. Liquid-only cells retain whole-cell picking.
// Grid ties visit Z, Y, then X, as in the original traversal. Within a shaped
// cell the geometry's canonical plane order breaks ties. Traversal runs in the
// caller's signed unwrapped chart; canonical cell ownership uses the integer
// topology rule, and a Rotate180 image is intersected in canonical cell
// coordinates. The reported tile/placement/revision are canonical; the hit
// position and normal stay in the caller's unwrapped frame.
inline std::optional<TileRaycastHit> castTileRay(ChunkManager& chunks,
                                                 double originX, double originY,
                                                 double originZ, float dirX,
                                                 float dirY, float dirZ,
                                                 float maxDistance = 64.0f,
                                                 bool hitLiquids = true) {
    const std::array<double, 3> origin{originX, originY, originZ};
    const std::array<double, 3> dir{dirX, dirY, dirZ};
    const SurfaceTopology& topology = chunks.topology();
    std::array<int, 3> tile{};
    std::array<int, 3> step{};
    std::array<double, 3> next{}, stride{};
    for (size_t axis = 0; axis < tile.size(); ++axis) {
        tile[axis] = static_cast<int>(std::floor(origin[axis]));
        step[axis] = dir[axis] >= 0 ? 1 : -1;
        const int boundary = tile[axis] + (step[axis] > 0);
        const double infinity = std::numeric_limits<double>::infinity();
        next[axis] =
            dir[axis] == 0 ? infinity : (boundary - origin[axis]) / dir[axis];
        stride[axis] = dir[axis] == 0 ? infinity : std::abs(1 / dir[axis]);
    }

    double entry = 0;
    std::array<float, 3> enteredFace{};
    bool first = true;
    while (entry < maxDistance) {
        size_t axis = 2;
        if (next[1] < next[axis]) axis = 1;
        if (next[0] < next[axis]) axis = 0;
        const TileImage image =
            topology.canonicalTile(tile[0], tile[2], tile[1]);
        const bool rotated = image.turn == SurfaceTurn::Rotate180;
        const auto selected =
            chunks.solidCellAt({image.canonical.x, tile[1], image.canonical.z});
        if (selected && (selected->cell.hasSolid() ||
                         (hitLiquids && !selected->cell.base.tile.isAir()))) {
            const auto* cell = &selected->cell.base;
            const Vec3 gridNormal{enteredFace[0], enteredFace[1],
                                  enteredFace[2]};
            const Vec3 canonicalGrid =
                rotated ? Vec3{-gridNormal.x, gridNormal.y, -gridNormal.z}
                        : gridNormal;
            std::optional<tile_geometry::RayHit> hit{
                tile_geometry::RayHit{0, canonicalGrid}};
            auto hitTile = cell->tile;
            auto hitShape = cell->shape;
            tile_geometry::PieceId pieceId =
                selected->cell.simple ? selected->cell.simple->geometry.id : 0;
            if (selected->cell.usesGeometry()) {
                const Vec3 canonicalDirection{
                    static_cast<float>(rotated ? -dir[0] : dir[0]),
                    static_cast<float>(dir[1]),
                    static_cast<float>(rotated ? -dir[2] : dir[2])};
                auto local = [&](size_t i) {
                    double value = std::clamp(
                        origin[i] - tile[i] + dir[i] * entry, 0.0, 1.0);
                    if (rotated && (i == 0 || i == 2)) value = 1.0 - value;
                    return static_cast<float>(value);
                };
                const Vec3 start{local(0), local(1), local(2)};
                const float limit =
                    float(std::min(next[axis], double(maxDistance)) - entry);
                if (selected->cell.compound || selected->cell.environment) {
                    const auto piece = selected->cell.geometry().intersectRay(
                        start, canonicalDirection, 0, limit);
                    if (piece) {
                        hit = piece->hit;
                        if (!first && hit->normal == Vec3{})
                            hit->normal = canonicalGrid;
                        pieceId = piece->id;
                        hitTile.block_id = piece->blockId;
                        for (const auto& part : selected->cell.pieces())
                            if (part.geometry.id == pieceId)
                                hitShape = part.geometry.shape;
                    } else {
                        hit.reset();
                    }
                } else if (!first ||
                           !tile_geometry::contains(cell->shape, start)) {
                    hit = tile_geometry::intersectRay(
                        cell->shape, start, canonicalDirection, 0, limit);
                    if (hit && hit->normal == Vec3{})
                        hit->normal = canonicalGrid;
                }
            }
            if (hit && entry + hit->t < maxDistance) {
                const double t = entry + hit->t;
                Vec3 n = hit->normal;
                if (rotated) n = {-n.x, n.y, -n.z};
                const TilePos normalOffset =
                    n.y != 0 ? TilePos{0, n.y > 0 ? 1 : -1, 0}
                             : TilePos{int(std::lround(n.x)), 0,
                                       int(std::lround(n.z))};
                TilePos placementOffset = normalOffset;
                if (topology.isSphere() && normalOffset != TilePos{}) {
                    const TilePos unwrappedPlacement{tile[0] + normalOffset.x,
                                                     tile[1] + normalOffset.y,
                                                     tile[2] + normalOffset.z};
                    const TileImage placed = topology.canonicalTile(
                        unwrappedPlacement.x, unwrappedPlacement.z,
                        unwrappedPlacement.y);
                    placementOffset = {
                        placed.canonical.x - int(image.canonical.x),
                        placed.canonical.y - tile[1],
                        placed.canonical.z - int(image.canonical.z)};
                }
                return TileRaycastHit{int(image.canonical.x),
                                      tile[1],
                                      int(image.canonical.z),
                                      hitTile,
                                      hitShape,
                                      static_cast<float>(t),
                                      {float(origin[0] + dir[0] * t),
                                       float(origin[1] + dir[1] * t),
                                       float(origin[2] + dir[2] * t)},
                                      n,
                                      placementOffset,
                                      pieceId,
                                      selected->revision};
            }
        }

        first = false;
        entry = next[axis];
        next[axis] += stride[axis];
        tile[axis] += step[axis];
        enteredFace = {};
        enteredFace[axis] = static_cast<float>(-step[axis]);
    }
    return std::nullopt;
}
