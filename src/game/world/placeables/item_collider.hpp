#pragma once

#include <optional>
#include <vector>

#include "items/item_definition.hpp"

// Shared geometry for authored item colliders (docs/handoff/items.md, step 11).
//
// Model import stores oriented boxes and convex point hulls in item-local
// space. Picking and the static Jolt bodies convert them through the same
// helpers, so a world ray and a physical contact see one convex shape. Render
// LODs, visible triangles and support markers never participate.
namespace anym::placeables {

struct ItemLocalRayHit {
    double distance = 0.0;
    Vec3d point{};
    Vec3d normal{};
    items::SupportRole role = items::SupportRole::None;
};

// The authored corners of a manual box, an imported oriented box, or the
// convex hull points of an imported collider.
std::vector<Vec3d> collisionPartPoints(const items::CollisionPart& part);

// Ray against one authored collider. `direction` is unit length. Returns the
// entry point and outward face normal, plus the support role when the hit lies
// on one of the part's authored floor or wall regions.
std::optional<ItemLocalRayHit> raycastCollisionPart(
    const items::CollisionPart& part, const Vec3d& origin,
    const Vec3d& direction, double maxDistance);

}  // namespace anym::placeables
