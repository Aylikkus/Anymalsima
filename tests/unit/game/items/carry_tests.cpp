#include <cmath>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "items/carry.hpp"
#include "items/item_registry.hpp"
#include "serialization/file_io.hpp"
#include "test.hpp"
#include "world/save/items_codec.hpp"

using namespace anym::items;

namespace {

struct Scratch {
    explicit Scratch(std::string_view name) {
        root = std::filesystem::path(TEST_SCRATCH_DIR) /
               ("carry_" + std::string(name));
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root / "assets/data/items");
    }

    ~Scratch() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }

    void write(std::string_view relative, std::string_view text) const {
        const std::filesystem::path path = root / relative;
        std::filesystem::create_directories(path.parent_path());
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(text.data(), std::streamsize(text.size()));
        CHECK(output.good());
    }

    void manifest(const std::vector<std::string>& scripts) const {
        Json json = Json::object();
        json["item_scripts"] = scripts;
        json["item_definitions"] = Json::array();
        FileIO::writeJson((root / "assets/definitions.json").string(), json);
    }

    std::filesystem::path root;
};

constexpr std::string_view StoolItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:stool",
    name = "item.test.stool.name",
    mass_kg = 4.0,
    carry_mode = "two_handed",
    tags = { "furniture", "wood" },
    model = { path = "models/items/test_stool.glb" },
    placeable = {
        placement = "snapped",
        bounds = { min = { 0, 0, 0 }, max = { 0.4, 0.4, 0.4 } },
        collision = { { name = "body", min = { 0, 0, 0 },
                        max = { 0.4, 0.4, 0.4 } } },
        support = { "floor" }
    }
}
return item
)LUA";

constexpr std::string_view TableItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:table",
    name = "item.test.table.name",
    mass_kg = 18.0,
    carry_mode = "two_handed",
    tags = { "furniture", "wood" },
    model = { path = "models/items/test_table.glb" },
    placeable = {
        placement = "snapped",
        bounds = { min = { 0, 0, 0 }, max = { 1.6, 1.0, 1.6 } },
        collision = { { name = "body", min = { 0, 0, 0 },
                        max = { 1.6, 1.0, 1.6 } } },
        support = { "floor" }
    },
    construction = {
        footprint = { x = 1.6, z = 1.6 },
        materials = { { tags = { "wood" }, count = 6 } },
        stages = {
            { id = "frame", work = 6.0, skill = "carpentry",
              tools = { "hammer" } },
            { id = "finish", work = 2.0, skill = "carpentry",
              tools = { "hammer" } }
        },
        salvage = { { tags = { "wood" }, count = 3 } }
    }
}
return item
)LUA";

constexpr std::string_view BookItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:book",
    name = "item.test.book.name",
    mass_kg = 0.5,
    stack_size = 4,
    carry_mode = "inventory",
    model = { path = "models/items/test_book.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { 0, 0, 0 }, max = { 0.2, 0.1, 0.3 } },
        collision = { { name = "body", min = { 0, 0, 0 },
                        max = { 0.2, 0.1, 0.3 } } },
        support = { "floor" }
    }
}
return item
)LUA";

constexpr std::string_view BerryItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:berries",
    name = "item.test.berries.name",
    mass_kg = 0.01,
    stack_size = 64,
    carry_mode = "inventory",
    tags = { "food" },
    model = { path = "models/items/test_berries.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { 0, 0, 0 }, max = { 0.1, 0.1, 0.1 } },
        collision = { { name = "body", min = { 0, 0, 0 },
                        max = { 0.1, 0.1, 0.1 } } },
        support = { "floor" }
    }
}
return item
)LUA";

constexpr std::string_view PlankItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:plank",
    name = "item.test.plank.name",
    mass_kg = 0.5,
    stack_size = 64,
    carry_mode = "inventory",
    tags = { "wood", "material" },
    model = { path = "models/items/test_plank.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { 0, 0, 0 }, max = { 0.5, 0.1, 0.2 } },
        collision = { { name = "body", min = { 0, 0, 0 },
                        max = { 0.5, 0.1, 0.2 } } },
        support = { "floor" }
    }
}
return item
)LUA";

constexpr std::string_view ShirtItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:shirt",
    name = "item.test.shirt.name",
    mass_kg = 0.4,
    carry_mode = "inventory",
    tags = { "clothing" },
    model = { path = "models/items/test_shirt.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { 0, 0, 0 }, max = { 0.5, 0.5, 0.2 } },
        collision = { { name = "body", min = { 0, 0, 0 },
                        max = { 0.5, 0.5, 0.2 } } },
        support = { "floor" }
    },
    equipment = {
        slots = { "torso", "shoulder_left", "shoulder_right" },
        conflicts = { "upper_body" },
        body_layouts = { "humanoid" }
    }
}
return item
)LUA";

constexpr std::string_view CoatItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:coat",
    name = "item.test.coat.name",
    mass_kg = 1.0,
    carry_mode = "inventory",
    tags = { "clothing" },
    model = { path = "models/items/test_coat.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { 0, 0, 0 }, max = { 0.6, 0.8, 0.3 } },
        collision = { { name = "body", min = { 0, 0, 0 },
                        max = { 0.6, 0.8, 0.3 } } },
        support = { "floor" }
    },
    equipment = {
        slots = { "torso" },
        conflicts = { "upper_body" },
        body_layouts = { "humanoid" }
    }
}
return item
)LUA";

constexpr std::string_view WolfHarnessItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:wolf_harness",
    name = "item.test.wolf_harness.name",
    mass_kg = 2.0,
    carry_mode = "inventory",
    tags = { "animal_gear" },
    model = { path = "models/items/test_harness.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { 0, 0, 0 }, max = { 0.6, 0.3, 0.4 } },
        collision = { { name = "body", min = { 0, 0, 0 },
                        max = { 0.6, 0.3, 0.4 } } },
        support = { "floor" }
    },
    equipment = {
        slots = { "back", "waist" },
        species = { "wolf" },
        body_layouts = { "quadruped" }
    }
}
return item
)LUA";

constexpr std::string_view PickaxeItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:pickaxe",
    name = "item.test.pickaxe.name",
    mass_kg = 1.2,
    carry_mode = "inventory",
    tags = { "tool" },
    model = { path = "models/items/test_pickaxe.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { 0, 0, 0 }, max = { 0.8, 0.1, 0.1 } },
        collision = { { name = "body", min = { 0, 0, 0 },
                        max = { 0.8, 0.1, 0.1 } } },
        support = { "floor" }
    },
    equipment = {
        slots = { "hand_left", "hand_right" },
        body_layouts = { "humanoid" }
    },
    capabilities = {
        {
            kind = "tool",
            action = "test:mine",
            target_tags = { "rock" },
            tier = 1
        }
    }
}
return item
)LUA";

struct Fixture {
    explicit Fixture(std::string_view name) : scratch(name), store(&registry) {
        scratch.write("assets/data/items/stool.lua", StoolItem);
        scratch.write("assets/data/items/table.lua", TableItem);
        scratch.write("assets/data/items/book.lua", BookItem);
        scratch.write("assets/data/items/berries.lua", BerryItem);
        scratch.write("assets/data/items/plank.lua", PlankItem);
        scratch.write("assets/data/items/shirt.lua", ShirtItem);
        scratch.write("assets/data/items/coat.lua", CoatItem);
        scratch.write("assets/data/items/harness.lua", WolfHarnessItem);
        scratch.write("assets/data/items/pickaxe.lua", PickaxeItem);
        scratch.manifest(
            {"assets/data/items/stool.lua", "assets/data/items/table.lua",
             "assets/data/items/book.lua", "assets/data/items/berries.lua",
             "assets/data/items/plank.lua", "assets/data/items/shirt.lua",
             "assets/data/items/coat.lua", "assets/data/items/harness.lua",
             "assets/data/items/pickaxe.lua"});
        registry.loadFromManifest(scratch.root / "assets/definitions.json",
                                  scratch.root);
        store.setRegistry(&registry);
    }

    Scratch scratch;
    ItemRegistry registry;
    ItemStore store;
};

ActorCarryProfile human(ActorId id = 1) {
    ActorCarryProfile actor;
    actor.id = id;
    actor.anatomy.species = "human";
    actor.anatomy.layout = "humanoid";
    actor.anatomy.reach_m = 1.4;
    actor.anatomy.grip_scale = 1.0;
    actor.anatomy.body_mass_kg = 70.0;
    actor.anatomy.strength_kg = 40.0;
    return actor;
}

ActorCarryProfile weakSmallActor(ActorId id = 2) {
    ActorCarryProfile actor;
    actor.id = id;
    actor.anatomy.species = "mouse";
    actor.anatomy.layout = "quadruped";
    actor.anatomy.reach_m = 0.4;
    actor.anatomy.grip_scale = 0.6;
    actor.anatomy.body_mass_kg = 3.0;
    actor.anatomy.strength_kg = 2.0;
    return actor;
}

ActorCarryProfile wolf(ActorId id = 3) {
    ActorCarryProfile actor;
    actor.id = id;
    actor.anatomy.species = "wolf";
    actor.anatomy.layout = "quadruped";
    actor.anatomy.reach_m = 0.9;
    actor.anatomy.grip_scale = 0.8;
    actor.anatomy.body_mass_kg = 45.0;
    actor.anatomy.strength_kg = 25.0;
    return actor;
}

CarryAttempt attemptFor(ActorId actor, ItemId item, InventoryId inventory = 0,
                        double distance = 0.5) {
    CarryAttempt attempt;
    attempt.actor = actor;
    attempt.item = item;
    attempt.inventory = inventory;
    attempt.distance_m = distance;
    return attempt;
}

bool mentions(const std::string& text, std::string_view needle) {
    return text.find(needle) != std::string::npos;
}

}  // namespace

TEST(carry_weight_inventory_uses_mass_not_slots) {
    Fixture fixture("weight");
    ItemStore& store = fixture.store;
    const InventoryId inventory = store.createInventory(1, 1.5);
    CHECK(inventory != 0);

    const ItemId berries = store.createItem("test:berries", 64);
    CHECK(store.moveToInventory(berries, inventory).ok());
    if (std::abs(store.inventoryMass(inventory) - 0.64) > 1e-9)
        throw std::runtime_error("berries must weigh 0.64 kg");

    // Many light declarations fit and slot count never limits.
    const ItemId moreBerries = store.createItem("test:berries", 7);
    CHECK(store.moveToInventory(moreBerries, inventory).ok());
    const ItemId book = store.createItem("test:book", 1);
    CHECK(store.moveToInventory(book, inventory).ok());
    CHECK(store.inventoryEntries(inventory).size() == 3);
    CHECK(std::abs(store.inventoryMass(inventory) - 1.21) < 1e-9);

    // One more heavy declaration exceeds the remaining mass.
    const ItemId secondBook = store.createItem("test:book", 1);
    const ItemTransferResult rejected =
        store.moveToInventory(secondBook, inventory);
    CHECK(!rejected.ok());
    CHECK(rejected.error.find("capacity") != std::string::npos);
    CHECK(store.find(secondBook)->location.kind == ItemLocationKind::World);

    // Worn equipment contributes to the actor's physical load even though it
    // is not part of the weight inventory.
    const ItemId pickaxe = store.createItem("test:pickaxe");
    ActorCarryProfile actor = human();
    CHECK(equip(store, actor, pickaxe).ok);
    CHECK(store.equipmentMass(actor.id) > 0.0);
    CHECK(store.inventoryMass(inventory) + store.equipmentMass(actor.id) >
          store.inventoryMass(inventory));
}

TEST(carry_weak_actor_reports_mass_grip_and_reach) {
    Fixture fixture("weak");
    ItemStore& store = fixture.store;
    const ItemId stool = store.createItem("test:stool");

    ActorCarryProfile weak = weakSmallActor();
    const CarryResult mass =
        pickUp(store, weak, attemptFor(weak.id, stool, 0, 0.2));
    CHECK(!mass.ok);
    CHECK(mass.failure == CarryFailure::TooHeavy);
    CHECK(mentions(mass.reason, "mass"));

    ActorCarryProfile smallGrip = human(10);
    smallGrip.anatomy.grip_scale = 0.2;
    smallGrip.anatomy.reach_m = 2.0;
    const ItemId table = store.createItem("test:table");
    const CarryResult grip =
        pickUp(store, smallGrip, attemptFor(smallGrip.id, table));
    CHECK(!grip.ok);
    CHECK(grip.failure == CarryFailure::TooLarge);
    CHECK(mentions(grip.reason, "grip"));

    ActorCarryProfile far = human(11);
    const CarryResult reach =
        pickUp(store, far, attemptFor(far.id, stool, 0, 5.0));
    CHECK(!reach.ok);
    CHECK(reach.failure == CarryFailure::OutOfReach);
    CHECK(mentions(reach.reason, "reach"));

    ActorCarryProfile injured = human(12);
    injured.condition.injuries = {"arm", "back", "leg", "head", "hand"};
    const CarryResult hurt =
        pickUp(store, injured, attemptFor(injured.id, table));
    CHECK(!hurt.ok);
    CHECK(hurt.failure == CarryFailure::TooHeavy);

    ActorCarryProfile tired = human(13);
    tired.condition.stamina = 0.1;
    const CarryResult stamina =
        pickUp(store, tired, attemptFor(tired.id, stool));
    CHECK(!stamina.ok);
    CHECK(stamina.failure == CarryFailure::InsufficientStamina);
}

TEST(carry_normal_actor_uses_cargo_and_blocks_tools) {
    Fixture fixture("cargo");
    ItemStore& store = fixture.store;
    ActorCarryProfile actor = human();
    const ItemId stool = store.createItem("test:stool");
    const ItemId pickaxe = store.createItem("test:pickaxe");
    const ItemId sparePickaxe = store.createItem("test:pickaxe");
    CHECK(equip(store, actor, pickaxe).ok);
    CHECK(handItems(store, actor.id, actor.ability).size() == 1);

    const double before = actor.condition.stamina;
    const CarryResult carried =
        pickUp(store, actor, attemptFor(actor.id, stool, 0, 0.5));
    CHECK(carried.ok);
    CHECK(store.cargoItem(actor.id) == stool);
    CHECK(store.find(stool)->location.kind == ItemLocationKind::Cargo);
    CHECK(actor.condition.stamina < before);

    CHECK(cargoOccupiesHands(store, actor.id, actor.ability));
    CHECK(handItems(store, actor.id, actor.ability).empty());
    CHECK(!equip(store, actor, sparePickaxe).ok);
    const LoadEffects effects = loadEffects(store, actor, actor.id, 0);
    CHECK(effects.load_kg >= 4.0);
    CHECK(effects.speed_multiplier < 1.0);
    CHECK(effects.stamina_drain_per_second > 0.0);
    CHECK(effects.cannot_use_tools);

    const CarryResult released = drop(store, actor, stool);
    CHECK(released.ok);
    CHECK(store.cargoItem(actor.id) == 0);
    CHECK(store.find(stool)->location.kind == ItemLocationKind::World);
    CHECK(handItems(store, actor.id, actor.ability).size() == 1);
    CHECK(!cargoOccupiesHands(store, actor.id, actor.ability));
}

TEST(carry_telekinesis_override_ignores_hands) {
    Fixture fixture("telekinesis");
    ItemStore& store = fixture.store;
    ActorCarryProfile actor = weakSmallActor();
    actor.ability.method = CarryOverride::Method::Telekinesis;
    actor.ability.max_mass_kg = 500.0;
    actor.ability.max_extent = 10.0;
    actor.ability.reach_m = 12.0;
    actor.ability.uses_hands = false;
    actor.ability.movement_multiplier = 0.9;
    actor.ability.requires_concentration = true;

    const ItemId table = store.createItem("test:table");
    actor.condition.concentrating = false;
    const CarryResult distracted =
        pickUp(store, actor, attemptFor(actor.id, table, 0, 11.0));
    CHECK(!distracted.ok);
    CHECK(distracted.failure == CarryFailure::NoConcentration);
    actor.condition.concentrating = true;

    const CarryResult carried =
        pickUp(store, actor, attemptFor(actor.id, table, 0, 11.0));
    CHECK(carried.ok);
    CHECK(store.cargoItem(actor.id) == table);
    CHECK(!cargoOccupiesHands(store, actor.id, actor.ability));
    const LoadEffects effects = loadEffects(store, actor, actor.id, 0);
    CHECK(!effects.both_hands_blocked);
    CHECK(effects.speed_multiplier > 0.25);
    CHECK(effects.speed_multiplier <= 0.9 + 1e-9);
}

TEST(carry_equipment_respects_anatomy_and_conflicts) {
    Fixture fixture("equipment");
    ItemStore& store = fixture.store;
    ActorCarryProfile person = human();
    ActorCarryProfile canine = wolf();

    const ItemId shirt = store.createItem("test:shirt");
    const CarryResult worn = equip(store, person, shirt);
    CHECK(worn.ok);
    CHECK(store.equipmentItem(person.id, "torso") == shirt);

    const ItemId coat = store.createItem("test:coat");
    const CarryResult conflict = equip(store, person, coat);
    CHECK(!conflict.ok);
    CHECK(conflict.failure == CarryFailure::EquipmentIncompatible);
    CHECK(mentions(conflict.reason, "conflict"));

    const ItemId harness = store.createItem("test:wolf_harness");
    const CarryResult wrongSpecies = equip(store, person, harness);
    CHECK(!wrongSpecies.ok);
    CHECK(wrongSpecies.failure == CarryFailure::EquipmentIncompatible);

    const CarryResult canineWear = equip(store, canine, harness);
    CHECK(canineWear.ok);
    CHECK(store.equipmentItem(canine.id, "back") == harness);

    const ItemId canineShirt = store.createItem("test:shirt");
    const CarryResult wrongLayout = equip(store, canine, canineShirt);
    CHECK(!wrongLayout.ok);
    CHECK(wrongLayout.failure == CarryFailure::EquipmentIncompatible);
}

TEST(carry_interrupt_and_reload_preserve_one_location) {
    Fixture fixture("reload");
    ItemStore& store = fixture.store;
    ActorCarryProfile actor = human();
    const ItemId table = store.createItem("test:table");
    CHECK(pickUp(store, actor, attemptFor(actor.id, table, 0, 0.5)).ok);

    const ItemStoreSnapshot snapshot = store.snapshot();
    const items_codec::File file =
        items_codec::decode(items_codec::encode(snapshot));
    ItemStore restored;
    restored.setRegistry(&fixture.registry);
    restored.restore(file.store);
    CHECK(restored.cargoItem(actor.id) == table);
    CHECK(restored.find(table)->count == 1);
    CHECK(restored.snapshot() == snapshot);

    store.releaseHolder(actor.id);
    CHECK(store.cargoItem(actor.id) == 0);
    CHECK(store.find(table)->location.kind == ItemLocationKind::World);
    CHECK(store.find(table) != nullptr);
    // Releasing twice cannot duplicate or lose the single instance.
    store.releaseHolder(actor.id);
    CHECK(store.find(table) != nullptr);
    CHECK(store.find(table)->location.kind == ItemLocationKind::World);
}
