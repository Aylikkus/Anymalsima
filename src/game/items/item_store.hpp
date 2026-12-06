#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "items/item_definition.hpp"

// Stable item identity, weight-limited inventories, the single cargo slot,
// equipment references, ownership and action claims (items.md, step 8).
// Transient EnTT/ECS handles never enter this module: every reference is a
// durable 64-bit ID that can be written to items.dat.
namespace anym::items {

class ItemRegistry;

using ItemId = uint64_t;
using InventoryId = uint64_t;
using ActorId = uint64_t;
using OwnerId = uint64_t;
using ActionId = uint64_t;

inline constexpr double ItemMaxContainerMassKg = 1'000'000'000.0;
inline constexpr std::size_t ItemMaxSlotBytes = 64;
inline constexpr uint32_t ItemMaxSerializedStacks = 1u << 24;

// Optional per-instance state. Definitions decide whether an item can stack;
// two stacks may merge only when these fields (and the owner and definition)
// are equivalent, so a worn pickaxe never absorbs a fresh one.
struct ItemProperties {
    std::optional<double> durability;
    std::optional<double> quality;
    std::optional<int> charges;

    bool operator==(const ItemProperties&) const = default;
};

enum class ItemLocationKind : uint8_t {
    World = 0,
    Inventory = 1,
    Equipment = 2,
    Cargo = 3,
};

// A placed/dropped item lives in World (step 9 adds the placed record that
// refers to its ItemId). Equipment and cargo name their holder directly.
struct ItemLocation {
    ItemLocationKind kind = ItemLocationKind::World;
    InventoryId inventory = 0;
    ActorId holder = 0;
    std::string slot;

    bool operator==(const ItemLocation&) const = default;
};

struct ItemRecord {
    ItemId id = 0;
    std::string definition;
    uint32_t count = 0;
    ItemProperties properties;
    OwnerId owner = 0;
    // Actor physically carrying this instance in cargo/equipment; zero for
    // world and ordinary inventory storage. Kept separate from owner.
    ActorId holder = 0;
    ItemLocation location;
    // Action that currently claims this instance. Zero means free.
    ActionId reservation = 0;

    bool operator==(const ItemRecord&) const = default;
};

struct InventoryRecord {
    InventoryId id = 0;
    OwnerId owner = 0;
    double capacity_kg = 0.0;
    std::vector<ItemId> entries;

    bool operator==(const InventoryRecord&) const = default;
};

struct CargoRecord {
    ActorId holder = 0;
    ItemId item = 0;

    bool operator==(const CargoRecord&) const = default;
};

struct EquipmentRecord {
    ActorId holder = 0;
    std::string slot;
    ItemId item = 0;

    bool operator==(const EquipmentRecord&) const = default;
};

// Plain-data view used by items_codec. It contains no pointers or ECS state.
struct ItemStoreSnapshot {
    uint64_t next_item_id = 1;
    uint64_t next_inventory_id = 1;
    uint64_t next_action_id = 1;
    std::vector<ItemRecord> items;
    std::vector<InventoryRecord> inventories;
    std::vector<CargoRecord> cargo;
    std::vector<EquipmentRecord> equipment;

    bool operator==(const ItemStoreSnapshot&) const = default;
};

// Empty on success, otherwise a human-readable reason. Both the store and the
// codec use this so a malformed file cannot create a half-valid graph.
std::string validateItemStoreSnapshot(const ItemStoreSnapshot& snapshot);

struct ItemTransferResult {
    ItemId item = 0;
    std::string error;

    bool ok() const { return error.empty(); }
    explicit operator bool() const { return ok(); }
};

// Authoritative main-thread owner of unique item instances and their storage.
// A record belongs to exactly one location at a time; transferring it either
// preserves its ID or consumes it into an equivalent target stack.
class ItemStore {
   public:
    explicit ItemStore(const ItemRegistry* registry = nullptr);
    ~ItemStore() = default;

    ItemStore(const ItemStore&) = delete;
    ItemStore& operator=(const ItemStore&) = delete;
    ItemStore(ItemStore&&) noexcept = default;
    ItemStore& operator=(ItemStore&&) noexcept = default;

    // Definitions supply mass, stack grouping and equipment slots. Unknown
    // saved keys remain preserved but cannot be created or placed into a
    // weight-checked inventory at runtime.
    void setRegistry(const ItemRegistry* registry) { registry_ = registry; }
    const ItemRegistry* registry() const { return registry_; }

    ItemId createItem(std::string_view definition, uint32_t count = 1,
                      ItemProperties properties = {}, OwnerId owner = 0,
                      std::string* error = nullptr);
    bool removeItem(ItemId id);

    InventoryId createInventory(OwnerId owner, double capacityKg,
                                std::string* error = nullptr);
    bool removeInventory(InventoryId id, std::string* error = nullptr,
                         bool moveContentsToWorld = true);
    bool setInventoryCapacity(InventoryId id, double capacityKg,
                              std::string* error = nullptr);

    // Move part or all of a stack. `count == 0` moves the whole record.
    // Capacity and stack limits are checked before any mutation, and a move
    // releases an existing action reservation.
    ItemTransferResult moveToInventory(ItemId id, InventoryId inventory,
                                       uint32_t count = 0);
    // Cargo and equipment hold one persistent instance, never a stack.
    ItemTransferResult moveToCargo(ItemId id, ActorId holder);
    ItemTransferResult moveToEquipment(ItemId id, ActorId holder,
                                       std::string slot);
    ItemTransferResult moveToWorld(ItemId id);
    ItemTransferResult drop(ItemId id) { return moveToWorld(id); }

    const ItemRecord* find(ItemId id) const;
    ItemRecord* find(ItemId id);
    const InventoryRecord* findInventory(InventoryId id) const;
    InventoryRecord* findInventory(InventoryId id);

    std::span<const ItemId> inventoryEntries(InventoryId id) const;
    double inventoryMass(InventoryId id) const;
    double equipmentMass(ActorId holder) const;
    double cargoMass(ActorId holder) const;
    double itemMass(ItemId id) const;
    const ItemDefinition* definition(ItemId id) const;

    // Consumes part or all of one stack for construction delivery or cooking.
    // Reserved items refuse consumption so an action never loses its input.
    bool consumeItem(ItemId id, uint32_t count);

    ItemId cargoItem(ActorId holder) const;
    ItemId equipmentItem(ActorId holder, std::string_view slot) const;
    std::vector<EquipmentRecord> equipmentFor(ActorId holder) const;

    // Claims are owned by one action ID. Reserving an already-claimed item
    // fails, so two workers cannot claim the same unique tool.
    bool reserve(ItemId id, ActionId action);
    bool release(ItemId id, ActionId action);
    void releaseAction(ActionId action);
    bool isReserved(ItemId id) const;
    ActionId reservation(ItemId id) const;
    ActionId allocateActionId();
    ActionId peekNextActionId() const { return next_action_id_; }

    // Death/incapacitation/unload: return carried cargo and worn equipment to
    // the world and clear their claims exactly once.
    void releaseHolder(ActorId holder);

    ItemStoreSnapshot snapshot() const;
    // Replaces the whole store. Throws SerializationError when the snapshot
    // has duplicate IDs, dangling membership or inconsistent locations.
    void restore(const ItemStoreSnapshot& snapshot);
    void clear();

   private:
    const ItemDefinition* resolvedDefinition(std::string_view key) const;
    ItemId allocateItemId();
    InventoryId allocateInventoryId();
    void detachLocation(const ItemRecord& record);
    double unitMass(const ItemRecord& record) const;

    const ItemRegistry* registry_ = nullptr;
    std::map<ItemId, ItemRecord> items_;
    std::map<InventoryId, InventoryRecord> inventories_;
    std::map<ActorId, ItemId> cargo_;
    std::map<std::pair<ActorId, std::string>, ItemId> equipment_;
    uint64_t next_item_id_ = 1;
    uint64_t next_inventory_id_ = 1;
    uint64_t next_action_id_ = 1;
};

}  // namespace anym::items
