#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "items/item_store.hpp"
#include "world/placeables/loose_drops.hpp"
#include "world/placeables/placement.hpp"

// Support loss and loose drops (docs/handoff/items.md, step 13).
//
// Removing a supporter revalidates every dependent record in stable order.
// Each item definition chooses `drop` or `break`; a drop keeps the same unique
// item and becomes one loose world drop, while a break retires it with no
// remains. Operation IDs make a retried or reloaded cascade idempotent: an
// existing drop for the same item or the same operation/source is reused
// rather than duplicated.
namespace anym::placeables {

enum class SupportLossMotion : uint8_t {
    // Leave the drop moving at its placed pose for a local Jolt body.
    Falling = 0,
    // Resolve the first resident floor below and store a durable settled pose.
    Settle = 1,
};

struct SupportLossOptions {
    SupportLossMotion motion = SupportLossMotion::Falling;
    // Maximum vertical search for the durable settlement result.
    double max_fall_tiles = 512.0;
    // Non-zero retries an earlier operation and reuses its drops.
    uint64_t operation = 0;
};

struct SupportRetirement {
    PlacedItemId placed = 0;
    items::ItemId item = 0;
    items::UnsupportedBehavior behavior = items::UnsupportedBehavior::Break;
    LooseDropId drop = 0;
    bool item_destroyed = false;

    bool operator==(const SupportRetirement&) const = default;
};

struct SupportLossResult {
    bool ok = true;
    uint64_t operation = 0;
    // Every placed ID removed by the operation, including its roots.
    std::vector<PlacedItemId> retired;
    // Records whose configured unsupported behavior ran.
    std::vector<SupportRetirement> affected;
    std::vector<LooseDropId> drops;
    std::vector<std::string> diagnostics;
};

// Coordinates the placed store, the unique item store and the loose-drop
// store. Callers must keep all three authoritative stores alive.
class SupportLoss {
   public:
    SupportLoss(PlacedItemStore& placed, items::ItemStore& items,
                LooseDropStore& drops);
    ~SupportLoss() = default;

    SupportLoss(const SupportLoss&) = delete;
    SupportLoss& operator=(const SupportLoss&) = delete;

    // Removes records that already left the world (picked up, inserted into an
    // inventory, or explicitly retired by another system). Their own
    // unsupported behavior does not run; their dependents are revalidated.
    SupportLossResult removePlaced(PlacedItemId id,
                                   const PlacementTerrain& terrain,
                                   SupportLossOptions options = {});
    SupportLossResult removePlaced(std::span<const PlacedItemId> ids,
                                   const PlacementTerrain& terrain,
                                   SupportLossOptions options = {});

    // Retires a loose drop and its world item together.
    bool removeDrop(LooseDropId id);

    // Explicitly loses support for these records. Each record runs its own
    // configured drop/break behavior, then its dependents are revalidated.
    SupportLossResult loseSupport(PlacedItemId id,
                                  const PlacementTerrain& terrain,
                                  SupportLossOptions options = {});
    SupportLossResult loseSupport(std::span<const PlacedItemId> ids,
                                  const PlacementTerrain& terrain,
                                  SupportLossOptions options = {});

    // Revalidates every record whose support comes from terrain (or a direct
    // ceiling tile). Call this after a solid tile is removed; records attached
    // to a placed supporter are handled by removePlaced/loseSupport instead.
    // The whole terrain-supported set is checked so wrapped seam images and
    // unloaded dependents cannot be missed; an empty changed list is a no-op.
    SupportLossResult terrainChanged(std::span<const WorldCell> changed,
                                     const PlacementTerrain& terrain,
                                     SupportLossOptions options = {});

    // Settles one falling drop on the first resident solid cell below it.
    // Returns false when the terrain is unloaded or no floor is found, leaving
    // the drop Falling for a later retry or local physics.
    static bool settleDrop(LooseDropStore& drops, const PlacedItemStore& placed,
                           const PlacementTerrain& terrain, LooseDropId id,
                           double maxFallTiles = 512.0);
    static std::size_t settleDrops(LooseDropStore& drops,
                                   const PlacedItemStore& placed,
                                   const PlacementTerrain& terrain,
                                   double maxFallTiles = 512.0);

   private:
    struct Graph {
        std::map<PlacedItemId, PlacedItemId> parent;
        std::map<PlacedItemId, std::vector<PlacedItemId>> dependents;
    };

    Graph buildGraph() const;
    uint64_t beginOperation(const SupportLossOptions& options);
    void enqueueDependents(const Graph& graph, PlacedItemId id,
                           std::set<PlacedItemId>& pending) const;
    bool ancestorRetired(const Graph& graph, PlacedItemId id,
                         const std::set<PlacedItemId>& retired) const;
    bool retireWithBehavior(PlacedItemId id, const Graph& graph,
                            const PlacementTerrain& terrain,
                            const SupportLossOptions& options,
                            uint64_t operation, SupportLossResult& result);
    void cascade(std::set<PlacedItemId>& pending, const Graph& graph,
                 const PlacementTerrain& terrain,
                 const SupportLossOptions& options, uint64_t operation,
                 SupportLossResult& result);

    PlacedItemStore& placed_;
    items::ItemStore& items_;
    LooseDropStore& drops_;
};

}  // namespace anym::placeables
