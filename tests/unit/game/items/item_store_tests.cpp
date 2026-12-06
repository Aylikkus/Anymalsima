#include <cmath>
#include <filesystem>
#include <functional>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "items/item_registry.hpp"
#include "items/item_store.hpp"
#include "serialization/file_io.hpp"
#include "test.hpp"
#include "world/save/items_codec.hpp"
#include "world/save/save_catalog.hpp"

using namespace anym::items;

namespace {

struct Fixture {
    Fixture() {
        registry.loadFromManifest(ITEM_MANIFEST_PATH, ASSET_ROOT);
        store.setRegistry(&registry);
    }

    ItemRegistry registry;
    ItemStore store;
};

void requireOk(const ItemTransferResult& result, std::string_view context) {
    if (!result.ok())
        throw std::runtime_error(std::string(context) + ": " + result.error);
}

void requireClose(double actual, double expected, std::string_view context) {
    if (std::abs(actual - expected) > 1e-9)
        throw std::runtime_error(std::string(context) + ": expected " +
                                 std::to_string(expected) + ", got " +
                                 std::to_string(actual));
}

void writeHeader(BinaryWriter& out, uint64_t nextItem = 10,
                 uint64_t nextInventory = 10, uint64_t nextAction = 10) {
    out.write(nextItem);
    out.write(nextInventory);
    out.write(nextAction);
}

void writeItem(BinaryWriter& out, uint64_t id, std::string_view definition,
               uint32_t count, uint8_t kind = 0, uint64_t inventory = 0,
               uint64_t holder = 0, std::string_view slot = {},
               uint64_t reservation = 0, uint64_t owner = 0) {
    out.write(id);
    out.writeString(definition);
    out.write(count);
    out.write(uint8_t(0));  // no durability
    out.write(uint8_t(0));  // no quality
    out.write(uint8_t(0));  // no charges
    out.write(owner);
    out.write(holder);
    out.write(kind);
    out.write(inventory);
    out.write(holder);
    out.writeString(slot);
    out.write(reservation);
}

Bytes rawFile(uint16_t version,
              const std::function<void(BinaryWriter&)>& body) {
    BinaryWriter out;
    body(out);
    SectionContainer container;
    container.put("ITEM", version, out.take(), false);
    return container.encode();
}

void expectRejected(const Bytes& bytes, std::string_view context) {
    try {
        (void)items_codec::decode(bytes);
    } catch (const SerializationError&) {
        return;
    }
    throw std::runtime_error(std::string(context) + ": corruption accepted");
}

}  // namespace

TEST(item_store_stacks_and_unique_properties) {
    Fixture fixture;
    ItemStore& store = fixture.store;
    const OwnerId owner = 7;
    const InventoryId inventory = store.createInventory(owner, 100.0);
    CHECK(inventory != 0);

    const ItemId first = store.createItem("core:raw_berries", 10, {}, owner);
    CHECK(first != 0);
    const ItemId second = store.createItem("core:raw_berries", 5, {}, owner);
    CHECK(second != 0 && second != first);

    const ItemTransferResult firstMove =
        store.moveToInventory(first, inventory);
    requireOk(firstMove, "first berry move");
    CHECK(firstMove.item == first);
    const ItemTransferResult secondMove =
        store.moveToInventory(second, inventory);
    requireOk(secondMove, "second berry move");
    // Equivalent stacks merge into the first stable ID.
    CHECK(secondMove.item == first);
    CHECK(store.find(second) == nullptr);
    CHECK(store.find(first)->count == 15);
    CHECK(store.find(first)->owner == owner);
    requireClose(store.inventoryMass(inventory), 0.15, "berry mass");

    // The same definition with different unique state must not merge.
    ItemProperties worn;
    worn.durability = 0.5;
    const ItemId wornBook = store.createItem("core:book", 1, worn, owner);
    const ItemId freshBook = store.createItem("core:book", 1, {}, owner);
    requireOk(store.moveToInventory(wornBook, inventory), "worn book");
    requireOk(store.moveToInventory(freshBook, inventory), "fresh book");
    CHECK(store.find(wornBook)->count == 1);
    CHECK(store.find(freshBook)->count == 1);

    // Equivalent state and owner still stack.
    const ItemId secondWorn = store.createItem("core:book", 1, worn, owner);
    const ItemTransferResult wornMove =
        store.moveToInventory(secondWorn, inventory);
    requireOk(wornMove, "second worn book");
    CHECK(wornMove.item == wornBook);
    CHECK(store.find(secondWorn) == nullptr);
    CHECK(store.find(wornBook)->count == 2);

    // Different owners do not share a stack.
    const ItemId foreign =
        store.createItem("core:raw_berries", 2, {}, owner + 1);
    const ItemTransferResult foreignMove =
        store.moveToInventory(foreign, inventory);
    requireOk(foreignMove, "foreign berries");
    CHECK(foreignMove.item == foreign);
    CHECK(store.find(foreign)->owner == owner + 1);
    CHECK(store.inventoryEntries(inventory).size() == 4);
}

TEST(item_store_weight_capacity_and_cargo_slot) {
    Fixture fixture;
    ItemStore& store = fixture.store;
    const InventoryId inventory = store.createInventory(1, 1.0);
    CHECK(inventory != 0);

    const ItemId first = store.createItem("core:raw_berries", 60);
    requireOk(store.moveToInventory(first, inventory), "60 berries");
    requireClose(store.inventoryMass(inventory), 0.6, "60 berry mass");

    const ItemId tooHeavy = store.createItem("core:raw_berries", 50);
    const ItemTransferResult rejected =
        store.moveToInventory(tooHeavy, inventory);
    CHECK(!rejected.ok());
    CHECK(rejected.error.find("capacity") != std::string::npos);
    // The rejection is atomic: nothing moved and nothing was duplicated.
    CHECK(store.find(first)->count == 60);
    CHECK(store.find(tooHeavy) != nullptr);
    CHECK(store.find(tooHeavy)->location.kind == ItemLocationKind::World);
    requireClose(store.inventoryMass(inventory), 0.6, "unchanged mass");

    const ItemId fills = store.createItem("core:raw_berries", 40);
    requireOk(store.moveToInventory(fills, inventory), "fill to capacity");
    requireClose(store.inventoryMass(inventory), 1.0, "full inventory");

    // One cargo slot per holder, and a second bulky instance is rejected
    // without disturbing the first.
    const ItemId table = store.createItem("core:table", 1);
    const ItemId secondTable = store.createItem("core:table", 1);
    requireOk(store.moveToCargo(table, 10), "first table cargo");
    CHECK(store.cargoItem(10) == table);
    const ItemTransferResult occupied = store.moveToCargo(secondTable, 10);
    CHECK(!occupied.ok());
    CHECK(occupied.error.find("occupied") != std::string::npos);
    CHECK(store.cargoItem(10) == table);
    CHECK(store.find(secondTable)->location.kind == ItemLocationKind::World);

    // Releasing the slot allows the second instance; another holder is
    // independent.
    requireOk(store.moveToWorld(table), "unload first table");
    requireOk(store.moveToCargo(secondTable, 10), "second table cargo");
    requireOk(store.moveToCargo(table, 11), "table in another cargo slot");
    CHECK(store.cargoItem(10) == secondTable);
    CHECK(store.cargoItem(11) == table);
}

TEST(item_store_equipment_claims_and_holder_loss) {
    Fixture fixture;
    ItemStore& store = fixture.store;
    const ActorId actor = 3;

    const ItemId pickaxe = store.createItem("core:iron_pickaxe");
    requireOk(store.moveToEquipment(pickaxe, actor, "hand_right"),
              "equip pickaxe");
    CHECK(store.equipmentItem(actor, "hand_right") == pickaxe);
    CHECK(store.find(pickaxe)->holder == actor);

    const ItemId other = store.createItem("core:iron_pickaxe");
    const ItemTransferResult occupied =
        store.moveToEquipment(other, actor, "hand_right");
    CHECK(!occupied.ok());
    CHECK(occupied.error.find("occupied") != std::string::npos);
    const ItemTransferResult anatomy =
        store.moveToEquipment(pickaxe, actor, "tail");
    CHECK(!anatomy.ok());
    CHECK(anatomy.error.find("compatible") != std::string::npos);

    // Two workers cannot claim one unique tool.
    CHECK(store.reserve(pickaxe, 100));
    CHECK(!store.reserve(pickaxe, 101));
    CHECK(store.reservation(pickaxe) == 100);
    CHECK(!store.release(pickaxe, 101));
    CHECK(store.release(pickaxe, 100));
    CHECK(!store.isReserved(pickaxe));
    CHECK(store.reserve(pickaxe, 101));

    const ItemId table = store.createItem("core:table");
    requireOk(store.moveToCargo(table, actor), "table cargo");
    CHECK(store.reserve(table, 200));

    // Death/unload returns carried and worn instances to the world once and
    // releases their claims.
    store.releaseHolder(actor);
    CHECK(store.cargoItem(actor) == 0);
    CHECK(store.equipmentItem(actor, "hand_right") == 0);
    CHECK(store.equipmentFor(actor).empty());
    CHECK(store.find(table)->location.kind == ItemLocationKind::World);
    CHECK(store.find(pickaxe)->location.kind == ItemLocationKind::World);
    CHECK(store.find(table)->holder == 0);
    CHECK(store.find(pickaxe)->holder == 0);
    CHECK(!store.isReserved(table));
    CHECK(!store.isReserved(pickaxe));
    store.releaseAction(101);
    CHECK(store.allocateActionId() > 200);
}

TEST(item_store_construction_data_does_not_change_carry) {
    Fixture fixture;
    ItemStore& store = fixture.store;
    const ItemDefinition* table = fixture.registry.find("core:table");
    CHECK(table != nullptr && table->construction.has_value());
    CHECK(table->carry_mode == CarryMode::TwoHanded);

    const ItemId built = store.createItem("core:table");
    // The completed instance is an ordinary item: its construction data does
    // not decide carry eligibility, the definition's carry mode and the
    // actor's step-12 capacity checks do.
    requireOk(store.moveToCargo(built, 21), "carry completed table");
    CHECK(store.cargoItem(21) == built);
    requireOk(store.moveToWorld(built), "put completed table down");
}

TEST(items_codec_roundtrip_preserves_ids_cargo_and_claims) {
    Fixture fixture;
    ItemStore& store = fixture.store;
    const InventoryId inventory = store.createInventory(4, 50.0);
    const ItemId berries = store.createItem("core:raw_berries", 20, {}, 4);
    requireOk(store.moveToInventory(berries, inventory), "berries");
    const ItemId table = store.createItem("core:table", 1, {}, 4);
    requireOk(store.moveToCargo(table, 9), "table cargo");
    const ItemId pickaxe = store.createItem("core:iron_pickaxe", 1, {}, 4);
    requireOk(store.moveToEquipment(pickaxe, 9, "hand_right"), "pickaxe");
    CHECK(store.reserve(table, 42));
    CHECK(store.reserve(pickaxe, 43));

    const ItemStoreSnapshot snapshot = store.snapshot();
    SectionContainer extra;
    const Bytes marker{std::byte{1}, std::byte{2}, std::byte{3}};
    extra.put("UNKN", 7, marker);
    const Bytes encoded = items_codec::encode(snapshot, extra);
    const items_codec::File file = items_codec::decode(encoded);

    CHECK(file.extra.find("UNKN") != nullptr);
    CHECK(file.extra.find("UNKN")->version == 7);
    CHECK(file.store == snapshot);

    ItemStore restored;
    restored.setRegistry(&fixture.registry);
    restored.restore(file.store);
    CHECK(restored.snapshot() == file.store);
    CHECK(restored.find(berries)->count == 20);
    CHECK(restored.inventoryMass(inventory) == store.inventoryMass(inventory));
    CHECK(restored.cargoItem(9) == table);
    CHECK(restored.equipmentItem(9, "hand_right") == pickaxe);
    CHECK(restored.reservation(table) == 42);
    CHECK(restored.reservation(pickaxe) == 43);
}

TEST(items_codec_preserves_unknown_content_keys) {
    ItemStoreSnapshot snapshot;
    ItemRecord record;
    record.id = 5;
    record.definition = "gone:removed_item";
    record.count = 1;
    record.owner = 8;
    snapshot.items.push_back(record);
    snapshot.next_item_id = 6;

    const items_codec::File file =
        items_codec::decode(items_codec::encode(snapshot));
    CHECK(file.store == snapshot);

    ItemStore store;
    store.restore(file.store);
    CHECK(store.find(5) != nullptr);
    CHECK(store.find(5)->definition == "gone:removed_item");
    CHECK(store.find(5)->owner == 8);
}

TEST(items_codec_rejects_malformed_snapshots) {
    // Missing section is an empty save, not an error.
    {
        const items_codec::File file =
            items_codec::decode(SectionContainer{}.encode());
        CHECK(file.store.items.empty());
        CHECK(file.store.inventories.empty());
    }
    // Unsupported version.
    expectRejected(rawFile(2, [](BinaryWriter& out) { writeHeader(out); }),
                   "version 2");

    // Duplicate item ids.
    expectRejected(rawFile(1,
                           [](BinaryWriter& out) {
                               writeHeader(out);
                               out.write(uint32_t(2));
                               writeItem(out, 1, "core:book", 1);
                               writeItem(out, 1, "core:book", 1);
                               out.write(uint32_t(0));
                               out.write(uint32_t(0));
                               out.write(uint32_t(0));
                           }),
                   "duplicate ids");

    // Invalid location kind.
    expectRejected(rawFile(1,
                           [](BinaryWriter& out) {
                               writeHeader(out);
                               out.write(uint32_t(1));
                               writeItem(out, 1, "core:book", 1, 9);
                               out.write(uint32_t(0));
                               out.write(uint32_t(0));
                               out.write(uint32_t(0));
                           }),
                   "bad location");

    // Inventory entry names a world item.
    expectRejected(rawFile(1,
                           [](BinaryWriter& out) {
                               writeHeader(out);
                               out.write(uint32_t(1));
                               writeItem(out, 1, "core:book", 1);
                               out.write(uint32_t(1));
                               out.write(uint64_t(1));  // inventory id
                               out.write(uint64_t(0));  // owner
                               out.write(double(10.0));
                               out.write(uint32_t(1));
                               out.write(uint64_t(1));  // dangling membership
                               out.write(uint32_t(0));
                               out.write(uint32_t(0));
                           }),
                   "inventory mismatch");

    // Non-finite capacity.
    expectRejected(
        rawFile(1,
                [](BinaryWriter& out) {
                    writeHeader(out);
                    out.write(uint32_t(0));
                    out.write(uint32_t(1));
                    out.write(uint64_t(1));
                    out.write(uint64_t(0));
                    out.write(std::numeric_limits<double>::quiet_NaN());
                    out.write(uint32_t(0));
                    out.write(uint32_t(0));
                    out.write(uint32_t(0));
                }),
        "non-finite capacity");

    // Zero next-id counters.
    expectRejected(rawFile(1,
                           [](BinaryWriter& out) {
                               writeHeader(out, 0, 1, 1);
                               out.write(uint32_t(0));
                               out.write(uint32_t(0));
                               out.write(uint32_t(0));
                               out.write(uint32_t(0));
                           }),
                   "zero next id");

    // Trailing payload.
    expectRejected(rawFile(1,
                           [](BinaryWriter& out) {
                               writeHeader(out);
                               out.write(uint32_t(0));
                               out.write(uint32_t(0));
                               out.write(uint32_t(0));
                               out.write(uint32_t(0));
                               out.write(uint8_t(0));
                           }),
                   "trailing data");
}

TEST(items_save_catalog_missing_file_is_empty) {
    const std::filesystem::path root =
        std::filesystem::path(TEST_SCRATCH_DIR) / "items_save_catalog";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    SaveSlot slot;
    slot.directory = root;

    CHECK(save_catalog::readItems(slot).store.items.empty());

    Fixture fixture;
    const InventoryId inventory = fixture.store.createInventory(1, 10.0);
    const ItemId item = fixture.store.createItem("core:raw_berries", 3, {}, 1);
    requireOk(fixture.store.moveToInventory(item, inventory), "save item");
    save_catalog::writeItems(slot, fixture.store.snapshot());
    const items_codec::File loaded = save_catalog::readItems(slot);
    CHECK(loaded.store == fixture.store.snapshot());
    std::filesystem::remove_all(root);
}
