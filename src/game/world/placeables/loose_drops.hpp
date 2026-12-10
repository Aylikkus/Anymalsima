#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "items/item_store.hpp"
#include "world/placeables/placed_item_store.hpp"
#include "world/topology/surface_topology.hpp"
#include "world/world_wrap.hpp"

// Loose item drops (docs/handoff/items.md, step 13).
//
// A loose drop is the world form of a unique item after it leaves a placed
// record: it has a free pose, an optional motion while a local physics body
// simulates it, and a durable settled pose for distant or reloaded drops.
// The ItemStore remains the owner of the unique item; this store only records
// where that item is and whether it is still moving.
namespace anym::placeables {

using LooseDropId = uint64_t;

enum class LooseDropPhase : uint8_t { Falling = 0, Settled = 1 };

inline constexpr std::size_t LooseDropMaxKeyBytes = 128;

struct LooseDrop {
    LooseDropId id = 0;
    items::ItemId item = 0;
    // Cached stable definition key. The item record stays authoritative, but
    // the key lets bounds and settlement work even while a definition is
    // temporarily unresolved.
    std::string definition;
    FreePose pose;
    Vec3d linear_velocity{};
    Vec3d angular_velocity{};
    LooseDropPhase phase = LooseDropPhase::Falling;
    // Support-loss operation that produced this drop. A retried operation
    // reuses the existing drop instead of creating a second copy of its item.
    uint64_t operation = 0;
    // Retired placed record that produced this drop; zero for a direct drop.
    PlacedItemId source = 0;
    // Monotonic revision for presentation and physics invalidation.
    uint64_t revision = 0;

    bool operator==(const LooseDrop&) const = default;
};

struct LooseDropSnapshot {
    LooseDropId next_drop_id = 1;
    uint64_t next_operation_id = 1;
    uint64_t revision = 1;
    std::vector<LooseDrop> drops;

    bool operator==(const LooseDropSnapshot&) const = default;
};

// Empty on success, otherwise a human-readable reason.
std::string validateLooseDropSnapshot(const LooseDropSnapshot& snapshot);

struct LooseDropInit {
    items::ItemId item = 0;
    std::string definition;
    FreePose pose;
    Vec3d linear_velocity{};
    Vec3d angular_velocity{};
    uint64_t operation = 0;
    PlacedItemId source = 0;
};

// One visible signed image of a loose drop. As with placed items, a sphere
// side midpoint can require two images of one saved drop.
struct LooseDropImage {
    LooseDropId id = 0;
    uint64_t revision = 0;
    FreePose pose;
    WorldAabb bounds;
    SurfaceTurn turn = SurfaceTurn::Identity;

    bool operator==(const LooseDropImage&) const = default;
};

// Authoritative main/simulation-owner loose-drop store. No EnTT, Jolt, bgfx or
// Luau handle enters a record. Drops are kept by stable ID and a unique item
// appears in at most one drop.
class LooseDropStore {
   public:
    explicit LooseDropStore(const items::ItemRegistry* registry = nullptr);
    ~LooseDropStore() = default;

    LooseDropStore(const LooseDropStore&) = delete;
    LooseDropStore& operator=(const LooseDropStore&) = delete;
    LooseDropStore(LooseDropStore&&) noexcept = default;
    LooseDropStore& operator=(LooseDropStore&&) noexcept = default;

    void setRegistry(const items::ItemRegistry* registry);
    const items::ItemRegistry* registry() const { return registry_; }

    void setWorldWrap(WorldWrap wrap);
    void setTopology(SurfaceTopology topology);
    const SurfaceTopology& topology() const { return topology_; }
    WorldWrap worldWrap() const { return topology_.wrap(); }
    FreePose canonicalPose(const FreePose& pose) const;

    LooseDropId create(LooseDropInit init, std::string* error = nullptr);
    bool remove(LooseDropId id);
    bool settle(LooseDropId id, const FreePose& pose,
                std::string* error = nullptr);
    // Updates motion while a local physics body owns the drop.
    bool setMotion(LooseDropId id, const Vec3d& linear, const Vec3d& angular,
                   std::string* error = nullptr);

    const LooseDrop* find(LooseDropId id) const;
    LooseDrop* find(LooseDropId id);
    const LooseDrop* findByItem(items::ItemId item) const;
    const LooseDrop* findByOperationSource(uint64_t operation,
                                           PlacedItemId source) const;
    std::span<const LooseDrop* const> records() const { return recordView_; }
    const std::map<LooseDropId, LooseDrop>& recordMap() const { return drops_; }

    const items::PlaceableDefinition* placeable(const LooseDrop& drop) const;
    std::optional<items::LocalBounds> localBounds(const LooseDrop& drop) const;
    std::optional<WorldAabb> worldBounds(const LooseDrop& drop) const;
    std::optional<WorldAabb> worldBounds(LooseDropId id) const;

    // Exact transformed-AABB overlap. Results are unique and sorted by drop
    // ID even when two required images of one drop reach the area.
    std::vector<LooseDropId> query(const WorldAabb& area) const;
    // Every required signed image whose transformed bounds overlap `area`.
    std::vector<LooseDropImage> images(const WorldAabb& area) const;
    std::optional<LooseDropImage> nearestImage(const LooseDrop& drop,
                                               double focusX,
                                               double focusZ) const;
    std::optional<LooseDropImage> nearestImage(LooseDropId id, double focusX,
                                               double focusZ) const;

    uint64_t allocateOperationId();
    uint64_t peekNextOperationId() const { return next_operation_id_; }
    uint64_t revision() const { return revision_; }

    LooseDropSnapshot snapshot() const;
    // Throws SerializationError on malformed snapshots.
    void restore(const LooseDropSnapshot& snapshot);
    void clear();

   private:
    void advanceRevision();
    void bumpRevision(LooseDrop& drop);
    void canonicalize(FreePose& pose) const;
    bool validatePose(const FreePose& pose, std::string* error) const;
    void rebuildRecordView();
    LooseDropImage imageFor(const LooseDrop& drop,
                            const PointImage& image) const;

    const items::ItemRegistry* registry_ = nullptr;
    SurfaceTopology topology_{};
    std::map<LooseDropId, LooseDrop> drops_;
    std::vector<const LooseDrop*> recordView_;
    LooseDropId next_drop_id_ = 1;
    uint64_t next_operation_id_ = 1;
    uint64_t revision_ = 1;
};

}  // namespace anym::placeables
