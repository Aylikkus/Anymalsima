#include "items/item_store.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

#include "items/item_registry.hpp"
#include "serialization/binary_stream.hpp"

namespace anym::items {
namespace {

bool validProperties(const ItemProperties& properties) {
    return (!properties.durability || std::isfinite(*properties.durability)) &&
           (!properties.quality || std::isfinite(*properties.quality));
}

bool validSlot(std::string_view slot) {
    if (slot.empty() || slot.size() > ItemMaxSlotBytes) return false;
    for (char c : slot) {
        const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        const bool digit = c >= '0' && c <= '9';
        if (!letter && !digit && c != '_' && c != '-') return false;
    }
    return true;
}

bool stackEquivalent(const ItemRecord& a, const ItemRecord& b) {
    return a.definition == b.definition && a.properties == b.properties &&
           a.owner == b.owner;
}

const std::vector<ItemId>& emptyEntries() {
    static const std::vector<ItemId> empty;
    return empty;
}

std::string fail(std::string* error, std::string message) {
    if (error) *error = message;
    return message;
}

}  // namespace

std::string validateItemStoreSnapshot(const ItemStoreSnapshot& snapshot) {
    std::unordered_map<ItemId, const ItemRecord*> items;
    for (const ItemRecord& record : snapshot.items) {
        if (record.id == 0) return "item id must be non-zero";
        if (!items.emplace(record.id, &record).second)
            return "duplicate item id";
        if (record.definition.empty() ||
            record.definition.size() > ItemMaxKeyBytes)
            return "item definition key is missing or too long";
        if (record.count == 0 || record.count > ItemMaxStackSize)
            return "item count is outside the supported range";
        if (!validProperties(record.properties))
            return "item properties are not finite";
        switch (record.location.kind) {
            case ItemLocationKind::World:
                if (record.location.inventory != 0 ||
                    record.location.holder != 0 ||
                    !record.location.slot.empty())
                    return "world item has container fields";
                if (record.holder != 0) return "world item has a holder";
                break;
            case ItemLocationKind::Inventory:
                if (record.location.inventory == 0)
                    return "inventory item has no inventory";
                if (record.location.holder != 0 ||
                    !record.location.slot.empty())
                    return "inventory item has a holder or equipment slot";
                if (record.holder != 0)
                    return "inventory item has a physical holder";
                break;
            case ItemLocationKind::Equipment:
                if (record.location.holder == 0 ||
                    record.location.inventory != 0 ||
                    record.location.slot.empty())
                    return "equipment item has no holder or slot";
                break;
            case ItemLocationKind::Cargo:
                if (record.location.holder == 0 ||
                    record.location.inventory != 0 ||
                    !record.location.slot.empty())
                    return "cargo item has an invalid location";
                break;
            default:
                return "item location kind is invalid";
        }
    }

    std::unordered_map<InventoryId, const InventoryRecord*> inventories;
    std::unordered_map<ItemId, InventoryId> membership;
    for (const InventoryRecord& inventory : snapshot.inventories) {
        if (inventory.id == 0) return "inventory id must be non-zero";
        if (!inventories.emplace(inventory.id, &inventory).second)
            return "duplicate inventory id";
        if (!std::isfinite(inventory.capacity_kg) ||
            inventory.capacity_kg < 0 ||
            inventory.capacity_kg > ItemMaxContainerMassKg)
            return "inventory capacity is outside the supported range";
        std::unordered_set<ItemId> seen;
        for (ItemId id : inventory.entries) {
            if (id == 0) return "inventory entry has no item id";
            if (!seen.insert(id).second)
                return "duplicate item in one inventory";
            if (!membership.emplace(id, inventory.id).second)
                return "item belongs to more than one inventory";
            const auto found = items.find(id);
            if (found == items.end()) return "inventory names a missing item";
            const ItemLocation& location = found->second->location;
            if (location.kind != ItemLocationKind::Inventory ||
                location.inventory != inventory.id)
                return "inventory entry disagrees with its item location";
        }
    }

    std::unordered_set<ActorId> cargoHolders;
    for (const CargoRecord& cargo : snapshot.cargo) {
        if (cargo.holder == 0) return "cargo slot has no holder";
        if (!cargoHolders.insert(cargo.holder).second)
            return "duplicate cargo slot";
        const auto found = items.find(cargo.item);
        if (found == items.end()) return "cargo names a missing item";
        const ItemRecord& record = *found->second;
        if (record.location.kind != ItemLocationKind::Cargo ||
            record.location.holder != cargo.holder ||
            record.holder != cargo.holder || record.count != 1)
            return "cargo slot and item location disagree";
    }

    std::unordered_set<std::string> equipmentSlots;
    for (const EquipmentRecord& equipment : snapshot.equipment) {
        if (equipment.holder == 0) return "equipment slot has no holder";
        if (!validSlot(equipment.slot)) return "invalid equipment slot name";
        const std::string key =
            std::to_string(equipment.holder) + '\n' + equipment.slot;
        if (!equipmentSlots.insert(key).second)
            return "duplicate equipment slot";
        const auto found = items.find(equipment.item);
        if (found == items.end()) return "equipment names a missing item";
        const ItemRecord& record = *found->second;
        if (record.location.kind != ItemLocationKind::Equipment ||
            record.location.holder != equipment.holder ||
            record.location.slot != equipment.slot ||
            record.holder != equipment.holder || record.count != 1)
            return "equipment slot and item location disagree";
    }

    // Every container reference must be answered by the item itself.
    for (const auto& [id, record] : items) {
        switch (record->location.kind) {
            case ItemLocationKind::Inventory: {
                const auto member = membership.find(id);
                if (member == membership.end() ||
                    member->second != record->location.inventory)
                    return "item is missing from its inventory entries";
                break;
            }
            case ItemLocationKind::Cargo:
                if (!cargoHolders.contains(record->location.holder))
                    return "cargo item has no cargo slot";
                if (record->holder != record->location.holder ||
                    record->count != 1)
                    return "cargo item has an invalid holder or count";
                break;
            case ItemLocationKind::Equipment:
                if (!equipmentSlots.contains(
                        std::to_string(record->location.holder) + '\n' +
                        record->location.slot))
                    return "equipment item has no equipment slot";
                if (record->holder != record->location.holder ||
                    record->count != 1)
                    return "equipment item has an invalid holder or count";
                break;
            case ItemLocationKind::World:
                if (membership.contains(id))
                    return "world item is listed by an inventory";
                break;
        }
    }

    if (snapshot.next_item_id == 0 || snapshot.next_inventory_id == 0 ||
        snapshot.next_action_id == 0)
        return "next id counters must be non-zero";
    return {};
}

ItemStore::ItemStore(const ItemRegistry* registry) : registry_(registry) {}

const ItemDefinition* ItemStore::resolvedDefinition(
    std::string_view key) const {
    if (!registry_) return nullptr;
    const ItemDefinition* definition = registry_->find(key);
    return definition && definition->valid ? definition : nullptr;
}

const ItemDefinition* ItemStore::definition(ItemId id) const {
    const ItemRecord* record = find(id);
    return record ? resolvedDefinition(record->definition) : nullptr;
}

double ItemStore::unitMass(const ItemRecord& record) const {
    const ItemDefinition* resolved = resolvedDefinition(record.definition);
    return resolved ? resolved->mass_kg : -1.0;
}

double ItemStore::itemMass(ItemId id) const {
    const ItemRecord* record = find(id);
    if (!record) return 0.0;
    const double unit = unitMass(*record);
    return unit < 0 ? 0.0 : unit * double(record->count);
}

double ItemStore::equipmentMass(ActorId holder) const {
    double mass = 0.0;
    for (const EquipmentRecord& equipment : equipmentFor(holder))
        mass += itemMass(equipment.item);
    return mass;
}

double ItemStore::cargoMass(ActorId holder) const {
    const ItemId item = cargoItem(holder);
    return item == 0 ? 0.0 : itemMass(item);
}

bool ItemStore::consumeItem(ItemId id, uint32_t count) {
    const auto found = items_.find(id);
    if (found == items_.end() || count == 0) return false;
    ItemRecord& record = found->second;
    if (record.reservation != 0 || count > record.count) return false;
    if (count == record.count) {
        detachLocation(record);
        items_.erase(found);
        return true;
    }
    record.count -= count;
    return true;
}

ItemId ItemStore::allocateItemId() {
    while (next_item_id_ == 0 || items_.contains(next_item_id_))
        ++next_item_id_;
    return next_item_id_++;
}

InventoryId ItemStore::allocateInventoryId() {
    while (next_inventory_id_ == 0 || inventories_.contains(next_inventory_id_))
        ++next_inventory_id_;
    return next_inventory_id_++;
}

ItemId ItemStore::createItem(std::string_view key, uint32_t count,
                             ItemProperties properties, OwnerId owner,
                             std::string* error) {
    if (error) error->clear();
    const ItemDefinition* resolved = resolvedDefinition(key);
    if (!resolved) {
        fail(error, "cannot create an item with an unknown definition");
        return 0;
    }
    if (count == 0 || count > uint32_t(resolved->stack_size)) {
        fail(error, "item count is outside the definition's stack size");
        return 0;
    }
    if (!(resolved->mass_kg > 0)) {
        fail(error, "item definition has no positive mass");
        return 0;
    }
    if (!validProperties(properties)) {
        fail(error, "item properties must be finite");
        return 0;
    }

    ItemRecord record;
    record.id = allocateItemId();
    record.definition = std::string(key);
    record.count = count;
    record.properties = std::move(properties);
    record.owner = owner;
    items_.emplace(record.id, std::move(record));
    return record.id;
}

bool ItemStore::removeItem(ItemId id) {
    const auto found = items_.find(id);
    if (found == items_.end()) return false;
    detachLocation(found->second);
    items_.erase(found);
    return true;
}

InventoryId ItemStore::createInventory(OwnerId owner, double capacityKg,
                                       std::string* error) {
    if (error) error->clear();
    if (!std::isfinite(capacityKg) || capacityKg < 0 ||
        capacityKg > ItemMaxContainerMassKg) {
        fail(error, "inventory capacity is outside the supported range");
        return 0;
    }
    InventoryRecord record;
    record.id = allocateInventoryId();
    record.owner = owner;
    record.capacity_kg = capacityKg;
    const InventoryId id = record.id;
    inventories_.emplace(id, std::move(record));
    return id;
}

bool ItemStore::removeInventory(InventoryId id, std::string* error,
                                bool moveContentsToWorld) {
    if (error) error->clear();
    const auto found = inventories_.find(id);
    if (found == inventories_.end()) {
        fail(error, "inventory does not exist");
        return false;
    }
    if (!found->second.entries.empty()) {
        if (!moveContentsToWorld) {
            fail(error, "inventory still contains items");
            return false;
        }
        const std::vector<ItemId> entries = found->second.entries;
        for (ItemId item : entries) {
            const ItemTransferResult result = moveToWorld(item);
            if (!result.ok()) {
                fail(error, result.error);
                return false;
            }
        }
    }
    inventories_.erase(found);
    return true;
}

bool ItemStore::setInventoryCapacity(InventoryId id, double capacityKg,
                                     std::string* error) {
    if (error) error->clear();
    const auto found = inventories_.find(id);
    if (found == inventories_.end()) {
        fail(error, "inventory does not exist");
        return false;
    }
    if (!std::isfinite(capacityKg) || capacityKg < 0 ||
        capacityKg > ItemMaxContainerMassKg) {
        fail(error, "inventory capacity is outside the supported range");
        return false;
    }
    if (inventoryMass(id) > capacityKg + 1e-9) {
        fail(error, "inventory already weighs more than the new capacity");
        return false;
    }
    found->second.capacity_kg = capacityKg;
    return true;
}

void ItemStore::detachLocation(const ItemRecord& record) {
    switch (record.location.kind) {
        case ItemLocationKind::World:
            break;
        case ItemLocationKind::Inventory:
            if (auto inventory = inventories_.find(record.location.inventory);
                inventory != inventories_.end())
                std::erase(inventory->second.entries, record.id);
            break;
        case ItemLocationKind::Cargo:
            if (auto cargo = cargo_.find(record.location.holder);
                cargo != cargo_.end() && cargo->second == record.id)
                cargo_.erase(cargo);
            break;
        case ItemLocationKind::Equipment: {
            const auto key =
                std::make_pair(record.location.holder, record.location.slot);
            if (auto equipment = equipment_.find(key);
                equipment != equipment_.end() && equipment->second == record.id)
                equipment_.erase(equipment);
            break;
        }
    }
}

ItemTransferResult ItemStore::moveToInventory(ItemId id, InventoryId inventory,
                                              uint32_t count) {
    const auto itemIt = items_.find(id);
    if (itemIt == items_.end()) return {0, "item does not exist"};
    const auto inventoryIt = inventories_.find(inventory);
    if (inventoryIt == inventories_.end())
        return {0, "inventory does not exist"};

    const ItemRecord& current = itemIt->second;
    const ItemDefinition* resolved = resolvedDefinition(current.definition);
    if (!resolved) return {0, "cannot move an item with an unknown definition"};
    if (count == 0) count = current.count;
    if (count == 0 || count > current.count)
        return {0, "transfer count is outside the stack"};
    const bool whole = count == current.count;
    const bool sameInventory =
        current.location.kind == ItemLocationKind::Inventory &&
        current.location.inventory == inventory;
    if (!whole && (current.location.kind == ItemLocationKind::Cargo ||
                   current.location.kind == ItemLocationKind::Equipment))
        return {0, "a cargo or equipment instance cannot be split"};

    const double unitMass = resolved->mass_kg;
    if (!(unitMass > 0)) return {0, "item definition has no positive mass"};
    if (!sameInventory) {
        const double added = inventoryMass(inventory) + unitMass * count;
        if (added > inventoryIt->second.capacity_kg + 1e-9)
            return {0, "inventory weight capacity would be exceeded"};
    }

    ItemRecord carrier = current;
    // Moving between containers releases an action claim. A partial split
    // leaves the source record in place, so clear its claim too.
    carrier.reservation = 0;
    if (whole) {
        detachLocation(carrier);
        items_.erase(itemIt);
    } else {
        itemIt->second.count -= count;
        itemIt->second.reservation = 0;
    }

    InventoryRecord& target = inventoryIt->second;
    const uint32_t stackSize = uint32_t(resolved->stack_size);
    uint32_t remaining = count;
    ItemId resultId = id;
    bool merged = false;

    // Fill equivalent stacks that are not claimed by an action and are not
    // the source record of a partial split.
    const std::vector<ItemId> candidates = target.entries;
    for (ItemId candidate : candidates) {
        if (candidate == id) continue;
        const auto found = items_.find(candidate);
        if (found == items_.end()) continue;
        ItemRecord& targetRecord = found->second;
        if (!stackEquivalent(targetRecord, carrier)) continue;
        if (targetRecord.reservation != 0) continue;
        if (targetRecord.count >= stackSize) continue;
        const uint32_t room = stackSize - targetRecord.count;
        const uint32_t take = std::min(room, remaining);
        if (take == 0) continue;
        targetRecord.count += take;
        remaining -= take;
        if (!merged) {
            merged = true;
            resultId = targetRecord.id;
        }
        if (remaining == 0) break;
    }

    while (remaining > 0) {
        ItemRecord record = carrier;
        if (!whole || merged)
            record.id = allocateItemId();
        else
            record.id = id;
        record.count = std::min(remaining, stackSize);
        record.location = ItemLocation{};
        record.location.kind = ItemLocationKind::Inventory;
        record.location.inventory = inventory;
        record.holder = 0;
        record.reservation = 0;
        resultId = record.id;
        remaining -= record.count;
        target.entries.push_back(record.id);
        items_.emplace(record.id, std::move(record));
    }

    return {resultId, {}};
}

ItemTransferResult ItemStore::moveToCargo(ItemId id, ActorId holder) {
    const auto itemIt = items_.find(id);
    if (itemIt == items_.end()) return {0, "item does not exist"};
    if (holder == 0) return {0, "cargo needs a holder"};
    ItemRecord& current = itemIt->second;
    if (current.count != 1)
        return {0, "the cargo slot holds one persistent instance"};
    if (!resolvedDefinition(current.definition))
        return {0, "cannot move an item with an unknown definition"};

    const auto cargo = cargo_.find(holder);
    if (cargo != cargo_.end() && cargo->second != id)
        return {0, "the cargo slot is already occupied"};
    if (current.location.kind == ItemLocationKind::Cargo &&
        current.location.holder == holder)
        return {id, {}};

    detachLocation(current);
    current.location = ItemLocation{};
    current.location.kind = ItemLocationKind::Cargo;
    current.location.holder = holder;
    current.holder = holder;
    current.reservation = 0;
    cargo_[holder] = id;
    return {id, {}};
}

ItemTransferResult ItemStore::moveToEquipment(ItemId id, ActorId holder,
                                              std::string slot) {
    const auto itemIt = items_.find(id);
    if (itemIt == items_.end()) return {0, "item does not exist"};
    if (holder == 0) return {0, "equipment needs a holder"};
    if (!validSlot(slot)) return {0, "invalid equipment slot name"};
    ItemRecord& current = itemIt->second;
    if (current.count != 1)
        return {0, "equipment holds one persistent instance"};
    const ItemDefinition* resolved = resolvedDefinition(current.definition);
    if (!resolved) return {0, "cannot move an item with an unknown definition"};
    if (!resolved->equipment) return {0, "item has no equipment slots"};
    if (std::find(resolved->equipment->slots.begin(),
                  resolved->equipment->slots.end(),
                  slot) == resolved->equipment->slots.end())
        return {0, "item is not compatible with this anatomy slot"};

    const auto key = std::make_pair(holder, slot);
    const auto equipment = equipment_.find(key);
    if (equipment != equipment_.end() && equipment->second != id)
        return {0, "the equipment slot is already occupied"};
    if (current.location.kind == ItemLocationKind::Equipment &&
        current.location.holder == holder && current.location.slot == slot)
        return {id, {}};

    detachLocation(current);
    current.location = ItemLocation{};
    current.location.kind = ItemLocationKind::Equipment;
    current.location.holder = holder;
    current.location.slot = std::move(slot);
    current.holder = holder;
    current.reservation = 0;
    equipment_[key] = id;
    return {id, {}};
}

ItemTransferResult ItemStore::moveToWorld(ItemId id) {
    const auto itemIt = items_.find(id);
    if (itemIt == items_.end()) return {0, "item does not exist"};
    ItemRecord& record = itemIt->second;
    detachLocation(record);
    record.location = ItemLocation{};
    record.holder = 0;
    record.reservation = 0;
    return {id, {}};
}

const ItemRecord* ItemStore::find(ItemId id) const {
    const auto found = items_.find(id);
    return found == items_.end() ? nullptr : &found->second;
}

ItemRecord* ItemStore::find(ItemId id) {
    const auto found = items_.find(id);
    return found == items_.end() ? nullptr : &found->second;
}

const InventoryRecord* ItemStore::findInventory(InventoryId id) const {
    const auto found = inventories_.find(id);
    return found == inventories_.end() ? nullptr : &found->second;
}

InventoryRecord* ItemStore::findInventory(InventoryId id) {
    const auto found = inventories_.find(id);
    return found == inventories_.end() ? nullptr : &found->second;
}

std::span<const ItemId> ItemStore::inventoryEntries(InventoryId id) const {
    const InventoryRecord* inventory = findInventory(id);
    return inventory ? std::span<const ItemId>(inventory->entries)
                     : std::span<const ItemId>(emptyEntries());
}

double ItemStore::inventoryMass(InventoryId id) const {
    const InventoryRecord* inventory = findInventory(id);
    if (!inventory) return 0.0;
    double mass = 0.0;
    for (ItemId item : inventory->entries) mass += itemMass(item);
    return mass;
}

ItemId ItemStore::cargoItem(ActorId holder) const {
    const auto found = cargo_.find(holder);
    return found == cargo_.end() ? 0 : found->second;
}

ItemId ItemStore::equipmentItem(ActorId holder, std::string_view slot) const {
    const auto found = equipment_.find({holder, std::string(slot)});
    return found == equipment_.end() ? 0 : found->second;
}

std::vector<EquipmentRecord> ItemStore::equipmentFor(ActorId holder) const {
    std::vector<EquipmentRecord> result;
    for (const auto& [key, item] : equipment_) {
        if (key.first != holder) continue;
        result.push_back({holder, key.second, item});
    }
    return result;
}

bool ItemStore::reserve(ItemId id, ActionId action) {
    if (action == 0) return false;
    const auto found = items_.find(id);
    if (found == items_.end()) return false;
    ActionId& reservation = found->second.reservation;
    if (reservation != 0 && reservation != action) return false;
    reservation = action;
    if (action >= next_action_id_)
        next_action_id_ = action == std::numeric_limits<ActionId>::max()
                              ? action
                              : action + 1;
    return true;
}

bool ItemStore::release(ItemId id, ActionId action) {
    const auto found = items_.find(id);
    if (found == items_.end() || action == 0) return false;
    ActionId& reservation = found->second.reservation;
    if (reservation != action) return false;
    reservation = 0;
    return true;
}

void ItemStore::releaseAction(ActionId action) {
    if (action == 0) return;
    for (auto& [id, record] : items_)
        if (record.reservation == action) record.reservation = 0;
}

bool ItemStore::isReserved(ItemId id) const {
    const ItemRecord* record = find(id);
    return record && record->reservation != 0;
}

ActionId ItemStore::reservation(ItemId id) const {
    const ItemRecord* record = find(id);
    return record ? record->reservation : 0;
}

ActionId ItemStore::allocateActionId() {
    while (next_action_id_ == 0) ++next_action_id_;
    const ActionId result = next_action_id_;
    if (next_action_id_ != std::numeric_limits<ActionId>::max())
        ++next_action_id_;
    return result;
}

void ItemStore::releaseHolder(ActorId holder) {
    if (holder == 0) return;
    std::vector<ItemId> held;
    if (const auto cargo = cargo_.find(holder); cargo != cargo_.end())
        held.push_back(cargo->second);
    for (const auto& [key, item] : equipment_)
        if (key.first == holder) held.push_back(item);

    // Release claims before moving so the same interruption cannot leave a
    // dangling reservation on a now-world item.
    for (ItemId item : held) {
        if (ItemRecord* record = find(item); record && record->holder == holder)
            record->reservation = 0;
        moveToWorld(item);
    }
    for (auto& [id, record] : items_)
        if (record.holder == holder) record.reservation = 0;
}

ItemStoreSnapshot ItemStore::snapshot() const {
    ItemStoreSnapshot snapshot;
    snapshot.next_item_id = next_item_id_;
    snapshot.next_inventory_id = next_inventory_id_;
    snapshot.next_action_id = next_action_id_;
    snapshot.items.reserve(items_.size());
    for (const auto& [id, record] : items_) snapshot.items.push_back(record);
    snapshot.inventories.reserve(inventories_.size());
    for (const auto& [id, inventory] : inventories_)
        snapshot.inventories.push_back(inventory);
    snapshot.cargo.reserve(cargo_.size());
    for (const auto& [holder, item] : cargo_)
        snapshot.cargo.push_back({holder, item});
    snapshot.equipment.reserve(equipment_.size());
    for (const auto& [key, item] : equipment_)
        snapshot.equipment.push_back({key.first, key.second, item});
    return snapshot;
}

void ItemStore::restore(const ItemStoreSnapshot& snapshot) {
    const std::string error = validateItemStoreSnapshot(snapshot);
    if (!error.empty()) throw SerializationError("ITEM: " + error);

    std::map<ItemId, ItemRecord> items;
    std::map<InventoryId, InventoryRecord> inventories;
    std::map<ActorId, ItemId> cargo;
    std::map<std::pair<ActorId, std::string>, ItemId> equipment;
    ItemId maxItem = 0;
    InventoryId maxInventory = 0;
    ActionId maxAction = 0;
    for (const ItemRecord& record : snapshot.items) {
        items.emplace(record.id, record);
        maxItem = std::max(maxItem, record.id);
        maxAction = std::max(maxAction, record.reservation);
    }
    for (const InventoryRecord& inventory : snapshot.inventories) {
        inventories.emplace(inventory.id, inventory);
        maxInventory = std::max(maxInventory, inventory.id);
    }
    for (const CargoRecord& record : snapshot.cargo)
        cargo.emplace(record.holder, record.item);
    for (EquipmentRecord record : snapshot.equipment) {
        std::string slot = std::move(record.slot);
        equipment.emplace(std::make_pair(record.holder, std::move(slot)),
                          record.item);
    }

    next_item_id_ = std::max(snapshot.next_item_id, maxItem + 1);
    next_inventory_id_ = std::max(snapshot.next_inventory_id, maxInventory + 1);
    next_action_id_ = std::max(snapshot.next_action_id, maxAction + 1);
    items_.swap(items);
    inventories_.swap(inventories);
    cargo_.swap(cargo);
    equipment_.swap(equipment);
}

void ItemStore::clear() {
    items_.clear();
    inventories_.clear();
    cargo_.clear();
    equipment_.clear();
    next_item_id_ = 1;
    next_inventory_id_ = 1;
    next_action_id_ = 1;
}

}  // namespace anym::items
