#include "world/placeables/picking.hpp"

#include <algorithm>
#include <cmath>

#include "items/item_registry.hpp"
#include "world/placeables/item_collider.hpp"

namespace anym::placeables {
namespace {

bool finite(const Vec3d& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) &&
           std::isfinite(value.z);
}

double dot(const Vec3d& a, const Vec3d& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec3d normalizedOr(const Vec3d& value, const Vec3d& fallback) {
    const double size = std::sqrt(dot(value, value));
    if (!(size > 1e-12)) return fallback;
    return value * (1.0 / size);
}

Rotation recordRotation(const PlacedItemRecord& record) {
    if (record.pose.mode == items::PlacementMode::Snapped)
        return yawRotation(record.pose.snapped.yaw);
    return record.pose.free.rotation;
}

Vec3d recordOrigin(const PlacedItemRecord& record) {
    if (record.pose.mode == items::PlacementMode::Snapped)
        return {double(record.pose.snapped.x), double(record.pose.snapped.y),
                double(record.pose.snapped.z)};
    return record.pose.free.position;
}

Vec3d inverseRotate(const Rotation& rotation, const Vec3d& point) {
    const Rotation inverse{-rotation.x, -rotation.y, -rotation.z, rotation.w};
    return rotatePoint(inverse, point);
}

Vec3d wrappedShift(const PlacedItemStore& store, const WorldAabb& bounds,
                   const Vec3d& reference) {
    const WorldWrap wrap = store.worldWrap();
    const Vec3d center = bounds.center();
    const double shiftX =
        wrap.tiles > 0
            ? reference.x + wrap.deltaX(center.x, reference.x) - center.x
            : 0.0;
    const double shiftZ =
        wrap.depth > 0
            ? reference.z + wrap.deltaZ(center.z, reference.z) - center.z
            : 0.0;
    return {shiftX, 0.0, shiftZ};
}

items::SupportRole tileRole(const Vec3& normal) {
    if (normal.y > 0.5f) return items::SupportRole::Floor;
    if (normal.y < -0.5f) return items::SupportRole::None;
    return items::SupportRole::Wall;
}

PlacementSurface surfaceForTile(const TileRaycastHit& hit) {
    PlacementSurface surface;
    surface.kind = PlacementSurface::Kind::TerrainTile;
    surface.tile_x = hit.tx;
    surface.tile_y = hit.ty;
    surface.tile_z = hit.tz;
    surface.point = Vec3d(hit.position);
    surface.normal = Vec3d(hit.normal);
    surface.role = tileRole(hit.normal);
    return surface;
}

PlacementSurface surfaceForItem(const PlacedRayHit& hit) {
    PlacementSurface surface;
    surface.kind = PlacementSurface::Kind::PlacedCollider;
    surface.supporter = hit.id;
    surface.part = hit.part;
    surface.point = hit.point;
    surface.normal = hit.normal;
    surface.role = hit.role;
    return surface;
}

bool closer(const PlacedRayHit& candidate, const PlacedRayHit* current) {
    if (!current) return true;
    if (candidate.distance < current->distance) return true;
    if (candidate.distance > current->distance) return false;
    return candidate.id < current->id;
}

}  // namespace

std::optional<PlacedRayHit> castPlacedItemRay(const PlacedItemStore& store,
                                              const Vec3d& origin,
                                              const Vec3d& direction,
                                              double maxDistance) {
    if (!(maxDistance > 0.0) || !finite(origin) || !finite(direction))
        return std::nullopt;
    const Vec3d ray = normalizedOr(direction, {});
    if (!(dot(ray, ray) > 0.5)) return std::nullopt;

    const Vec3d end = origin + ray * maxDistance;
    const double pad = 1e-6;
    const WorldAabb area{
        {std::min(origin.x, end.x) - pad, std::min(origin.y, end.y) - pad,
         std::min(origin.z, end.z) - pad},
        {std::max(origin.x, end.x) + pad, std::max(origin.y, end.y) + pad,
         std::max(origin.z, end.z) + pad}};

    std::optional<PlacedRayHit> best;
    for (PlacedItemId id : store.query(area)) {
        const PlacedItemRecord* record = store.find(id);
        if (!record || !record->active()) continue;
        const items::PlaceableDefinition* definition = store.placeable(*record);
        if (!definition || definition->collision.empty()) continue;
        const std::optional<WorldAabb> bounds = store.worldBounds(id);
        if (!bounds) continue;

        const Vec3d shift = wrappedShift(store, *bounds, origin);
        const Vec3d itemOrigin = recordOrigin(*record) + shift;
        const Rotation rotation = recordRotation(*record);
        const Vec3d localOrigin = inverseRotate(rotation, origin - itemOrigin);
        const Vec3d localDirection = inverseRotate(rotation, ray);
        const double localDistance = maxDistance;

        for (const items::CollisionPart& part : definition->collision) {
            const std::optional<ItemLocalRayHit> hit = raycastCollisionPart(
                part, localOrigin, localDirection, localDistance);
            if (!hit) continue;
            PlacedRayHit candidate;
            candidate.id = id;
            candidate.revision = record->revision;
            candidate.part = part.name;
            candidate.role = hit->role;
            candidate.distance = hit->distance;
            candidate.local_point = hit->point;
            candidate.local_normal = hit->normal;
            candidate.point = itemOrigin + rotatePoint(rotation, hit->point);
            candidate.normal = normalizedOr(rotatePoint(rotation, hit->normal),
                                            {0.0, 1.0, 0.0});
            if (closer(candidate, best ? &*best : nullptr)) best = candidate;
        }
    }
    return best;
}

std::optional<WorldRayHit> castWorldRay(ChunkManager& chunks,
                                        const PlacedItemStore* store,
                                        const Vec3d& origin,
                                        const Vec3d& direction,
                                        double maxDistance, bool hitLiquids) {
    if (!(maxDistance > 0.0) || !finite(origin) || !finite(direction))
        return std::nullopt;
    const Vec3d ray = normalizedOr(direction, {});
    if (!(dot(ray, ray) > 0.5)) return std::nullopt;

    const std::optional<TileRaycastHit> tile =
        castTileRay(chunks, origin.x, origin.y, origin.z, float(ray.x),
                    float(ray.y), float(ray.z), float(maxDistance), hitLiquids);
    const std::optional<PlacedRayHit> item =
        store ? castPlacedItemRay(*store, origin, ray, maxDistance)
              : std::nullopt;

    WorldRayHit result;
    if (tile && (!item || item->distance >= double(tile->distance) - 1e-6)) {
        result.kind = WorldRayHit::Kind::Tile;
        result.distance = double(tile->distance);
        result.tile = tile;
        result.surface = surfaceForTile(*tile);
        return result;
    }
    if (item) {
        result.kind = WorldRayHit::Kind::PlacedItem;
        result.distance = item->distance;
        result.item = item;
        result.surface = surfaceForItem(*item);
        return result;
    }
    return std::nullopt;
}

}  // namespace anym::placeables
