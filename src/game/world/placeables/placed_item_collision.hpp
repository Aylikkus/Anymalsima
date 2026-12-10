#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <unordered_map>

#include "physics/physics.hpp"
#include "world/placeables/placed_item_store.hpp"

// Static Jolt bodies for completed placed items (docs/handoff/items.md,
// step 11).
//
// Bodies live in the caller's active physics world, next to the character and
// terrain colliders, and use the same nearest wrapped image as the character
// that needs them. A record is rebuilt only when its placed revision changes or
// its image moves; render LODs, mesh uploads and chunk residency never decide
// collision. A body is a compound of the authored collision parts, so an arch
// or table with open space remains passable where its collider allows.
//
// The physics world must outlive this object: destruction removes its bodies
// through the same world pointer.
namespace anym::placeables {

struct ItemBodyHit {
    PlacedItemId id = 0;
    uint64_t revision = 0;
};

class PlacedItemCollision {
   public:
    PlacedItemCollision() = default;
    ~PlacedItemCollision();

    PlacedItemCollision(const PlacedItemCollision&) = delete;
    PlacedItemCollision& operator=(const PlacedItemCollision&) = delete;

    // Keeps one static body per completed placed record within
    // `radiusChunks` chunks of each reference. Blueprint and building sites
    // reserve placement but have no body. Passing a new world clears the old
    // one first.
    void refresh(physics::World& world, const PlacedItemStore& store,
                 physics::Vec3 center, int radiusChunks = 2);
    void refresh(physics::World& world, const PlacedItemStore& store,
                 std::span<const physics::Vec3> centers, int radiusChunks = 2);

    void clear();
    std::size_t bodyCount() const { return entries_.size(); }
    // Changes only when a body is created, rebuilt or removed, so a caller can
    // refresh character contacts without diffing poses.
    uint64_t revision() const { return revision_; }

    // Resolves a contact's stable user data back to its placed record. Body
    // user data shares the physics world with voxel slabs and falling wood,
    // so check `isItemBody` before treating it as an item.
    std::optional<ItemBodyHit> resolve(uint64_t userData) const;
    static bool isItemBody(uint64_t userData) {
        return (userData & ItemBodyFlag) != 0;
    }

   private:
    struct ImageKey {
        PlacedItemId id = 0;
        int64_t imageX = 0;
        int64_t imageZ = 0;
        SurfaceTurn turn = SurfaceTurn::Identity;

        auto operator<=>(const ImageKey&) const = default;
        bool operator==(const ImageKey&) const = default;
    };
    struct Entry {
        uint32_t body = 0;
        uint64_t userData = 0;
        uint64_t revision = 0;
    };

    std::map<ImageKey, Entry>::iterator removeEntry(
        std::map<ImageKey, Entry>::iterator entry);

    static constexpr uint64_t ItemBodyFlag = uint64_t(1) << 63;

    physics::World* world_ = nullptr;
    std::map<ImageKey, Entry> entries_;
    std::unordered_map<uint64_t, ImageKey> byUserData_;
    uint64_t nextUserData_ = 1;
    uint64_t revision_ = 0;
};

}  // namespace anym::placeables
