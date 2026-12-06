#include "world/save/items_codec.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <tuple>

#include "world/save/loose_drops_codec.hpp"
#include "world/save/placeables_codec.hpp"

namespace items_codec {
namespace {

constexpr uint16_t ItemSectionVersion = 1;
constexpr uint32_t MaxItems = 1u << 22;
constexpr uint32_t MaxInventories = 1u << 20;
constexpr uint32_t MaxSlots = 1u << 20;
constexpr uint32_t MaxEntries = 1u << 24;

void writeOptionalDouble(BinaryWriter& out,
                         const std::optional<double>& value) {
    out.write(uint8_t(value ? 1 : 0));
    if (value) out.write(*value);
}

std::optional<double> readOptionalDouble(BinaryReader& in, const char* what) {
    const auto present = in.read<uint8_t>();
    if (present > 1) throw SerializationError(std::string(what) + " flag");
    if (!present) return std::nullopt;
    const double value = in.read<double>();
    if (!std::isfinite(value))
        throw SerializationError(std::string(what) + " is not finite");
    return value;
}

void writeCount(BinaryWriter& out, std::size_t size, uint32_t limit,
                const char* what) {
    if (size > limit) throw SerializationError(std::string("too many ") + what);
    out.write(uint32_t(size));
}

uint32_t readCount(BinaryReader& in, uint32_t limit, std::size_t stride,
                   const char* what) {
    const auto count = in.read<uint32_t>();
    if (count > limit || count > in.remaining() / stride)
        throw SerializationError(std::string("invalid ") + what + " count");
    return count;
}

void writeLocation(BinaryWriter& out,
                   const anym::items::ItemLocation& location) {
    out.write(uint8_t(location.kind));
    out.write(location.inventory);
    out.write(location.holder);
    out.writeString(location.slot);
}

anym::items::ItemLocation readLocation(BinaryReader& in) {
    anym::items::ItemLocation location;
    const auto kind = in.read<uint8_t>();
    if (kind > uint8_t(anym::items::ItemLocationKind::Cargo))
        throw SerializationError("invalid ITEM location kind");
    location.kind = anym::items::ItemLocationKind(kind);
    location.inventory = in.read<uint64_t>();
    location.holder = in.read<uint64_t>();
    location.slot = in.readString(anym::items::ItemMaxSlotBytes);
    return location;
}

std::vector<anym::items::ItemRecord> sortedItems(
    std::vector<anym::items::ItemRecord> items) {
    std::sort(items.begin(), items.end(),
              [](const anym::items::ItemRecord& a,
                 const anym::items::ItemRecord& b) { return a.id < b.id; });
    return items;
}

std::vector<anym::items::InventoryRecord> sortedInventories(
    std::vector<anym::items::InventoryRecord> inventories) {
    std::sort(
        inventories.begin(), inventories.end(),
        [](const anym::items::InventoryRecord& a,
           const anym::items::InventoryRecord& b) { return a.id < b.id; });
    return inventories;
}

std::vector<anym::items::CargoRecord> sortedCargo(
    std::vector<anym::items::CargoRecord> cargo) {
    std::sort(
        cargo.begin(), cargo.end(),
        [](const anym::items::CargoRecord& a,
           const anym::items::CargoRecord& b) { return a.holder < b.holder; });
    return cargo;
}

std::vector<anym::items::EquipmentRecord> sortedEquipment(
    std::vector<anym::items::EquipmentRecord> equipment) {
    std::sort(equipment.begin(), equipment.end(),
              [](const anym::items::EquipmentRecord& a,
                 const anym::items::EquipmentRecord& b) {
                  return std::tie(a.holder, a.slot) <
                         std::tie(b.holder, b.slot);
              });
    return equipment;
}

}  // namespace

Bytes encode(const anym::items::ItemStoreSnapshot& snapshot,
             const SectionContainer& extra) {
    return encode(snapshot, anym::placeables::PlacedItemSnapshot{},
                  anym::placeables::LooseDropSnapshot{}, extra);
}

Bytes encode(const anym::items::ItemStoreSnapshot& snapshot,
             const anym::placeables::PlacedItemSnapshot& placed,
             const SectionContainer& extra) {
    return encode(snapshot, placed, anym::placeables::LooseDropSnapshot{},
                  extra);
}

Bytes encode(const anym::items::ItemStoreSnapshot& snapshot,
             const anym::placeables::PlacedItemSnapshot& placed,
             const anym::placeables::LooseDropSnapshot& drops,
             const SectionContainer& extra) {
    const auto items = sortedItems(snapshot.items);
    const auto inventories = sortedInventories(snapshot.inventories);
    const auto cargo = sortedCargo(snapshot.cargo);
    const auto equipment = sortedEquipment(snapshot.equipment);

    const std::string error = anym::items::validateItemStoreSnapshot(
        {snapshot.next_item_id, snapshot.next_inventory_id,
         snapshot.next_action_id, items, inventories, cargo, equipment});
    if (!error.empty()) throw SerializationError("ITEM: " + error);

    BinaryWriter out;
    out.write(snapshot.next_item_id);
    out.write(snapshot.next_inventory_id);
    out.write(snapshot.next_action_id);

    writeCount(out, items.size(), MaxItems, "ITEM items");
    for (const anym::items::ItemRecord& record : items) {
        out.write(record.id);
        out.writeString(record.definition);
        out.write(record.count);
        writeOptionalDouble(out, record.properties.durability);
        writeOptionalDouble(out, record.properties.quality);
        out.write(uint8_t(record.properties.charges ? 1 : 0));
        if (record.properties.charges)
            out.write(int32_t(*record.properties.charges));
        out.write(record.owner);
        out.write(record.holder);
        writeLocation(out, record.location);
        out.write(record.reservation);
    }

    writeCount(out, inventories.size(), MaxInventories, "ITEM inventories");
    for (const anym::items::InventoryRecord& inventory : inventories) {
        out.write(inventory.id);
        out.write(inventory.owner);
        out.write(inventory.capacity_kg);
        writeCount(out, inventory.entries.size(), MaxEntries,
                   "ITEM inventory entries");
        for (anym::items::ItemId item : inventory.entries) out.write(item);
    }

    writeCount(out, cargo.size(), MaxSlots, "ITEM cargo slots");
    for (const anym::items::CargoRecord& record : cargo) {
        out.write(record.holder);
        out.write(record.item);
    }

    writeCount(out, equipment.size(), MaxSlots, "ITEM equipment slots");
    for (const anym::items::EquipmentRecord& record : equipment) {
        out.write(record.holder);
        out.writeString(record.slot);
        out.write(record.item);
    }

    SectionContainer container = extra;
    container.put("ITEM", ItemSectionVersion, out.take());
    container.put(placeables_codec::Tag.data(), placeables_codec::Version,
                  placeables_codec::encode(placed));
    container.put(loose_drops_codec::Tag.data(), loose_drops_codec::Version,
                  loose_drops_codec::encode(drops));
    return container.encode();
}

File decode(ByteView bytes) {
    File file;
    file.extra = SectionContainer::decode(bytes);
    const auto* section = file.extra.find("ITEM");
    if (section && section->version != ItemSectionVersion)
        throw SerializationError("unsupported ITEM version");
    if (section) {
        BinaryReader in(section->data);
        auto& snapshot = file.store;
        snapshot.next_item_id = in.read<uint64_t>();
        snapshot.next_inventory_id = in.read<uint64_t>();
        snapshot.next_action_id = in.read<uint64_t>();

        const uint32_t itemCount = readCount(in, MaxItems, 8, "ITEM item");
        snapshot.items.reserve(itemCount);
        for (uint32_t i = 0; i < itemCount; ++i) {
            anym::items::ItemRecord record;
            record.id = in.read<uint64_t>();
            record.definition = in.readString(anym::items::ItemMaxKeyBytes);
            record.count = in.read<uint32_t>();
            record.properties.durability =
                readOptionalDouble(in, "ITEM durability");
            record.properties.quality = readOptionalDouble(in, "ITEM quality");
            const auto hasCharges = in.read<uint8_t>();
            if (hasCharges > 1) throw SerializationError("ITEM charges flag");
            if (hasCharges) record.properties.charges = in.read<int32_t>();
            record.owner = in.read<uint64_t>();
            record.holder = in.read<uint64_t>();
            record.location = readLocation(in);
            record.reservation = in.read<uint64_t>();
            snapshot.items.push_back(std::move(record));
        }

        const uint32_t inventoryCount =
            readCount(in, MaxInventories, 8, "ITEM inventory");
        snapshot.inventories.reserve(inventoryCount);
        for (uint32_t i = 0; i < inventoryCount; ++i) {
            anym::items::InventoryRecord inventory;
            inventory.id = in.read<uint64_t>();
            inventory.owner = in.read<uint64_t>();
            inventory.capacity_kg = in.read<double>();
            const uint32_t entries =
                readCount(in, MaxEntries, 8, "ITEM inventory entry");
            inventory.entries.reserve(entries);
            for (uint32_t j = 0; j < entries; ++j)
                inventory.entries.push_back(in.read<uint64_t>());
            snapshot.inventories.push_back(std::move(inventory));
        }

        const uint32_t cargoCount =
            readCount(in, MaxSlots, 16, "ITEM cargo slot");
        snapshot.cargo.reserve(cargoCount);
        for (uint32_t i = 0; i < cargoCount; ++i) {
            anym::items::CargoRecord record;
            record.holder = in.read<uint64_t>();
            record.item = in.read<uint64_t>();
            snapshot.cargo.push_back(record);
        }

        const uint32_t equipmentCount =
            readCount(in, MaxSlots, 8, "ITEM equipment slot");
        snapshot.equipment.reserve(equipmentCount);
        for (uint32_t i = 0; i < equipmentCount; ++i) {
            anym::items::EquipmentRecord record;
            record.holder = in.read<uint64_t>();
            record.slot = in.readString(anym::items::ItemMaxSlotBytes);
            record.item = in.read<uint64_t>();
            snapshot.equipment.push_back(std::move(record));
        }

        if (!in.atEnd()) throw SerializationError("trailing ITEM data");
        const std::string error =
            anym::items::validateItemStoreSnapshot(snapshot);
        if (!error.empty()) throw SerializationError("ITEM: " + error);

        // A hand-edited or older next-id counter must never collide with a live
        // record. Bumping is safe; dropping the file is not.
        anym::items::ItemId maxItem = 0;
        anym::items::InventoryId maxInventory = 0;
        anym::items::ActionId maxAction = 0;
        for (const auto& record : snapshot.items) {
            maxItem = std::max(maxItem, record.id);
            maxAction = std::max(maxAction, record.reservation);
        }
        for (const auto& inventory : snapshot.inventories)
            maxInventory = std::max(maxInventory, inventory.id);
        snapshot.next_item_id = std::max(snapshot.next_item_id, maxItem + 1);
        snapshot.next_inventory_id =
            std::max(snapshot.next_inventory_id, maxInventory + 1);
        snapshot.next_action_id =
            std::max(snapshot.next_action_id, maxAction + 1);

        file.extra.remove("ITEM");
    }

    const auto* placedSection = file.extra.find(placeables_codec::Tag);
    if (placedSection) {
        if (placedSection->version != placeables_codec::Version)
            throw SerializationError("unsupported PLAC version");
        file.placed = placeables_codec::decode(placedSection->data);
        file.extra.remove(placeables_codec::Tag);
    }

    const auto* dropsSection = file.extra.find(loose_drops_codec::Tag);
    if (dropsSection) {
        if (dropsSection->version != loose_drops_codec::Version)
            throw SerializationError("unsupported DROP version");
        file.drops = loose_drops_codec::decode(dropsSection->data);
        file.extra.remove(loose_drops_codec::Tag);
    }
    return file;
}

}  // namespace items_codec
