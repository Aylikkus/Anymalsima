#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "world/placeables/loose_drops.hpp"
#include "world/placeables/placement.hpp"
#include "world/voxels/tile_raycast.hpp"

// Unified tile and placed-item picking (docs/handoff/items.md, step 11).
//
// `castWorldRay` returns the nearest authored surface, whether it belongs to a
// voxel tile or to a placed item's physical collider. Tile traversal and its
// shaped/liquid behavior stay exactly as `castTileRay` reports them; placed
// items resolve their nearest wrapped image the same way characters and the
// placement validator do.
namespace anym::placeables {

struct PlacedRayHit {
    PlacedItemId id = 0;
    uint64_t revision = 0;
    // The signed image that produced this hit. Storage and mutation still use
    // `id`; the pair stays available until the nearest hit is chosen.
    SurfaceTurn turn = SurfaceTurn::Identity;
    std::string part;
    items::SupportRole role = items::SupportRole::None;
    double distance = 0.0;
    // World-space point and outward normal in the ray's wrapped image.
    Vec3d point{};
    Vec3d normal{};
    // The same surface in the record's item-local space.
    Vec3d local_point{};
    Vec3d local_normal{};
};

struct WorldRayHit {
    enum class Kind : uint8_t { Tile, PlacedItem, LooseDrop };

    Kind kind = Kind::Tile;
    double distance = 0.0;
    std::optional<TileRaycastHit> tile;
    std::optional<PlacedRayHit> item;
    LooseDropId drop = 0;
    // Ready to hand to `alignToSurface` or an interaction session.
    PlacementSurface surface;
};

// Nearest authored item collider along a world ray. `direction` is normalized
// internally. Returns nullopt for a non-finite or zero ray or no hit within
// `maxDistance`.
std::optional<PlacedRayHit> castPlacedItemRay(const PlacedItemStore& store,
                                              const Vec3d& origin,
                                              const Vec3d& direction,
                                              double maxDistance = 64.0,
                                              bool includeBlueprints = false);

// Nearest tile or item surface. `store` may be null for a terrain-only world.
// Pass `drops` to include loose items for removal. A loose hit has an ID and
// distance only. Ties prefer terrain, then placed items.
std::optional<WorldRayHit> castWorldRay(
    ChunkManager& chunks, const PlacedItemStore* store, const Vec3d& origin,
    const Vec3d& direction, double maxDistance = 64.0, bool hitLiquids = true,
    bool includeBlueprints = false, const LooseDropStore* drops = nullptr);

}  // namespace anym::placeables
