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

Vec3d inverseRotate(const Rotation& rotation, const Vec3d& point) {
    const Rotation inverse{-rotation.x, -rotation.y, -rotation.z, rotation.w};
    return rotatePoint(inverse, point);
}

WorldAabb rayBounds(const Vec3d& origin, const Vec3d& ray, double distance) {
    const Vec3d end = origin + ray * distance;
    constexpr double pad = 1e-6;
    return {{std::min(origin.x, end.x) - pad, std::min(origin.y, end.y) - pad,
             std::min(origin.z, end.z) - pad},
            {std::max(origin.x, end.x) + pad, std::max(origin.y, end.y) + pad,
             std::max(origin.z, end.z) + pad}};
}

items::SupportRole tileRole(const Vec3& normal) {
    if (normal.y > 0.5f) return items::SupportRole::Floor;
    if (normal.y < -0.5f) return items::SupportRole::None;
    return items::SupportRole::Wall;
}

PlacementSurface surfaceForTile(const TileRaycastHit& hit) {
    PlacementSurface surface;
    surface.kind = PlacementSurface::Kind::TerrainTile;
    surface.terrain_tile = WorldCell{hit.tx, hit.ty, hit.tz};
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
                                              double maxDistance,
                                              bool includeBlueprints) {
    if (!(maxDistance > 0.0) || !finite(origin) || !finite(direction))
        return std::nullopt;
    const Vec3d ray = normalizedOr(direction, {});
    if (!(dot(ray, ray) > 0.5)) return std::nullopt;

    const auto area = rayBounds(origin, ray, maxDistance);

    std::optional<PlacedRayHit> best;
    for (const PlacedItemImage& image : store.images(area, includeBlueprints)) {
        const PlacedItemRecord* record = store.find(image.id);
        if (!record || (!record->active() && !includeBlueprints)) continue;
        const items::PlaceableDefinition* definition = store.placeable(*record);
        if (!definition || definition->collision.empty()) continue;

        const Vec3d itemOrigin = image.pose.position;
        const Rotation rotation = image.pose.rotation;
        const Vec3d localOrigin = inverseRotate(rotation, origin - itemOrigin);
        const Vec3d localDirection = inverseRotate(rotation, ray);
        const double localDistance = maxDistance;

        for (const items::CollisionPart& part : definition->collision) {
            const std::optional<ItemLocalRayHit> hit = raycastCollisionPart(
                part, localOrigin, localDirection, localDistance);
            if (!hit) continue;
            PlacedRayHit candidate;
            candidate.id = image.id;
            candidate.revision = record->revision;
            candidate.turn = image.turn;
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

// Loose drops are reachable removal targets, but never placement supports.
static void pickLooseDrop(WorldRayHit& result, const LooseDropStore& drops,
                          const Vec3d& origin, const Vec3d& ray) {
    for (const LooseDropImage& image :
         drops.images(rayBounds(origin, ray, result.distance))) {
        const auto* drop = drops.find(image.id);
        const auto* definition = drops.placeable(*drop);
        if (!definition) continue;

        const auto localOrigin =
            inverseRotate(image.pose.rotation, origin - image.pose.position);
        const auto localRay = inverseRotate(image.pose.rotation, ray);
        for (const auto& part : definition->collision) {
            const auto hit = raycastCollisionPart(part, localOrigin, localRay,
                                                  result.distance);
            if (!hit || hit->distance >= result.distance) continue;
            result = {};
            result.kind = WorldRayHit::Kind::LooseDrop;
            result.drop = image.id;
            result.distance = hit->distance;
        }
    }
}

std::optional<WorldRayHit> castWorldRay(
    ChunkManager& chunks, const PlacedItemStore* store, const Vec3d& origin,
    const Vec3d& direction, double maxDistance, bool hitLiquids,
    bool includeBlueprints, const LooseDropStore* drops) {
    if (!(maxDistance > 0.0) || !finite(origin) || !finite(direction))
        return std::nullopt;
    const Vec3d ray = normalizedOr(direction, {});
    if (!(dot(ray, ray) > 0.5)) return std::nullopt;

    const std::optional<TileRaycastHit> tile =
        castTileRay(chunks, origin.x, origin.y, origin.z, float(ray.x),
                    float(ray.y), float(ray.z), float(maxDistance), hitLiquids);
    const std::optional<PlacedRayHit> item =
        store ? castPlacedItemRay(*store, origin, ray, maxDistance,
                                  includeBlueprints)
              : std::nullopt;

    WorldRayHit result;
    result.distance = maxDistance;
    if (tile && (!item || item->distance >= double(tile->distance) - 1e-6)) {
        result.kind = WorldRayHit::Kind::Tile;
        result.distance = double(tile->distance);
        result.tile = tile;
        result.surface = surfaceForTile(*tile);
    } else if (item) {
        result.kind = WorldRayHit::Kind::PlacedItem;
        result.distance = item->distance;
        result.item = item;
        result.surface = surfaceForItem(*item);
    }
    if (drops) pickLooseDrop(result, *drops, origin, ray);
    if (result.tile || result.item || result.drop) return result;
    return std::nullopt;
}

}  // namespace anym::placeables
