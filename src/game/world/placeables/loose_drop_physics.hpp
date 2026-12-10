#pragma once

#include <compare>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <vector>

#include "items/item_store.hpp"
#include "physics/physics.hpp"
#include "world/placeables/loose_drops.hpp"

// Local Jolt bodies for falling loose drops (docs/handoff/items.md, step 13).
//
// Bodies live in the caller's active physics world next to terrain and static
// placed-item colliders. Only Falling drops near the reference receive a body;
// a distant Settled drop stays ordinary saved data. When a body comes to rest
// the caller commits its pose through LooseDropStore::settle and the body is
// released.
namespace anym::placeables {

struct DropSettle {
    LooseDropId id = 0;
    FreePose pose;

    bool operator==(const DropSettle&) const = default;
};

class LooseDropBodies {
   public:
    LooseDropBodies() = default;
    ~LooseDropBodies();

    LooseDropBodies(const LooseDropBodies&) = delete;
    LooseDropBodies& operator=(const LooseDropBodies&) = delete;

    // Keeps one dynamic body per Falling drop within `radiusChunks` chunks of
    // the reference, using the nearest wrapped image. Sleeping or settled drops
    // are not given a body. Passing a new world clears the old one first.
    void refresh(physics::World& world, const LooseDropStore& drops,
                 const items::ItemStore& items, physics::Vec3 center,
                 int radiusChunks = 2);
    void refresh(physics::World& world, const LooseDropStore& drops,
                 const items::ItemStore& items,
                 std::span<const physics::Vec3> centers, int radiusChunks = 2);

    // Polls bodies after the caller steps the world. A body that is sleeping
    // or has stayed below the velocity thresholds for `quietSteps` is removed
    // and its final free pose returned. The caller commits each result with
    // LooseDropStore::settle.
    std::vector<DropSettle> takeSettled(const LooseDropStore& drops,
                                        int quietSteps = 20);

    void clear();
    std::size_t bodyCount() const { return entries_.size(); }
    bool hasBody(LooseDropId id) const;

   private:
    struct ImageKey {
        LooseDropId id = 0;
        int64_t imageX = 0;
        int64_t imageZ = 0;
        SurfaceTurn turn = SurfaceTurn::Identity;

        auto operator<=>(const ImageKey&) const = default;
        bool operator==(const ImageKey&) const = default;
    };
    struct Entry {
        uint32_t body = 0;
        uint64_t revision = 0;
        int quietSteps = 0;
    };

    std::map<ImageKey, Entry>::iterator removeEntry(
        std::map<ImageKey, Entry>::iterator entry);

    physics::World* world_ = nullptr;
    std::map<ImageKey, Entry> entries_;
};

}  // namespace anym::placeables
