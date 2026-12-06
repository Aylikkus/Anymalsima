#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "items/carry.hpp"
#include "items/item_registry.hpp"
#include "serialization/file_io.hpp"
#include "test.hpp"
#include "world/placeables/construction.hpp"
#include "world/save/items_codec.hpp"

using namespace anym;
using namespace anym::placeables;

namespace {

using Cell = std::tuple<int64_t, int64_t, int64_t>;

struct FakeTerrain final : PlacementTerrain {
    std::vector<Cell> solids;

    uint64_t revision() const override { return 1; }

    std::optional<bool> solidAt(int64_t x, int64_t y,
                                int64_t z) const override {
        return std::find(solids.begin(), solids.end(), Cell{x, y, z}) !=
               solids.end();
    }
};

struct Scratch {
    explicit Scratch(std::string_view name) {
        root = std::filesystem::path(TEST_SCRATCH_DIR) /
               ("construction_" + std::string(name));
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

constexpr std::string_view TableItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:table",
    name = "item.test.table.name",
    mass_kg = 18.0,
    carry_mode = "two_handed",
    tags = { "furniture" },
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

constexpr std::string_view BookItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:book",
    name = "item.test.book.name",
    mass_kg = 0.5,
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

constexpr std::string_view RegularWideItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:wide",
    name = "item.test.wide.name",
    mass_kg = 30.0,
    carry_mode = "two_handed",
    model = { path = "models/items/test_wide.glb" },
    placeable = {
        placement = "snapped",
        bounds = { min = { 0, 0, 0 }, max = { 2.0, 1.0, 2.0 } },
        collision = { { name = "body", min = { 0, 0, 0 },
                        max = { 2.0, 1.0, 2.0 } } },
        support = { "floor" }
    }
}
return item
)LUA";

struct Fixture {
    explicit Fixture(std::string_view name) : scratch(name), store(&registry) {
        scratch.write("assets/data/items/table.lua", TableItem);
        scratch.write("assets/data/items/plank.lua", PlankItem);
        scratch.write("assets/data/items/book.lua", BookItem);
        scratch.write("assets/data/items/wide.lua", RegularWideItem);
        scratch.manifest(
            {"assets/data/items/table.lua", "assets/data/items/plank.lua",
             "assets/data/items/book.lua", "assets/data/items/wide.lua"});
        registry.loadFromManifest(scratch.root / "assets/definitions.json",
                                  scratch.root);
        items.setRegistry(&registry);
        store.setRegistry(&registry);
        store.setWorldWrap(WorldWrap::fromRegions(2, 2));
        terrain.solids.push_back(Cell{5, -1, 5});
    }

    BlueprintResult blueprint() {
        BlueprintRequest request;
        request.definition = "test:table";
        request.pose = Pose::anchored(5, 0, 5);
        request.owner = 1;
        return createBlueprint(store, terrain, request);
    }

    items::InventoryId inventoryWithPlanks(uint32_t count) {
        const items::InventoryId inventory = items.createInventory(1, 100.0);
        std::string error;
        const items::ItemId planks =
            items.createItem("test:plank", count, {}, 1, &error);
        if (planks == 0) throw std::runtime_error(error);
        const items::ItemTransferResult moved =
            items.moveToInventory(planks, inventory);
        if (!moved.ok()) throw std::runtime_error(moved.error);
        return inventory;
    }

    Scratch scratch;
    items::ItemRegistry registry;
    items::ItemStore items;
    PlacedItemStore store;
    FakeTerrain terrain;
};

items::CarryOverride noOverride() { return {}; }

items::ActorCarryProfile human() {
    items::ActorCarryProfile actor;
    actor.id = 1;
    actor.anatomy.species = "human";
    actor.anatomy.layout = "humanoid";
    actor.anatomy.reach_m = 1.4;
    actor.anatomy.grip_scale = 1.0;
    actor.anatomy.body_mass_kg = 70.0;
    actor.anatomy.strength_kg = 40.0;
    return actor;
}

items::ActorCarryProfile smallActor() {
    items::ActorCarryProfile actor;
    actor.id = 2;
    actor.anatomy.species = "mouse";
    actor.anatomy.layout = "quadruped";
    actor.anatomy.reach_m = 0.4;
    actor.anatomy.grip_scale = 0.6;
    actor.anatomy.body_mass_kg = 3.0;
    actor.anatomy.strength_kg = 2.0;
    return actor;
}

ConstructionWorker carpenter() {
    ConstructionWorker worker;
    worker.skills = {"carpentry"};
    worker.tools = {"hammer"};
    return worker;
}

items::CarryAttempt carryAttempt(items::ActorId actor, items::ItemId item) {
    items::CarryAttempt attempt;
    attempt.actor = actor;
    attempt.item = item;
    attempt.distance_m = 0.6;
    return attempt;
}

}  // namespace

TEST(construction_blueprint_reserves_without_direct_creation) {
    Fixture fixture("blueprint");
    const items::ItemDefinition* table = fixture.registry.find("test:table");
    CHECK(table != nullptr && table->valid);
    CHECK(requiresConstruction(*table));
    CHECK(!admitInitialPlacement(*table).allowed);
    CHECK(admitInitialPlacement(*table, true).allowed);

    const items::ItemDefinition* book = fixture.registry.find("test:book");
    CHECK(book != nullptr);
    CHECK(admitInitialPlacement(*book).allowed);

    // Model size never forces construction. A large item without construction
    // data is an ordinary item and may be created directly.
    const items::ItemDefinition* wide = fixture.registry.find("test:wide");
    CHECK(wide != nullptr && wide->valid);
    CHECK(!wide->construction.has_value());
    CHECK(!requiresConstruction(*wide));
    CHECK(admitInitialPlacement(*wide).allowed);

    PlaceInstanceRequest direct;
    direct.definition = "test:table";
    direct.item = 900;
    direct.pose = Pose::anchored(5, 0, 5);
    direct.owner = 1;
    direct.existing_instance = false;
    const PlaceInstanceResult rejected =
        placeInstance(fixture.store, fixture.terrain, direct);
    CHECK(!rejected.ok);
    CHECK(rejected.failure == ConstructionFailure::NotConstruction);
    CHECK(fixture.store.records().empty());

    // Model size never forces construction. A large item without construction
    // data is an ordinary item and may be created directly.
    for (int64_t x = 20; x <= 21; ++x)
        for (int64_t z = 20; z <= 21; ++z)
            fixture.terrain.solids.push_back(Cell{x, -1, z});
    PlaceInstanceRequest widePlacement;
    widePlacement.definition = "test:wide";
    widePlacement.item = 902;
    widePlacement.pose = Pose::anchored(20, 0, 20);
    widePlacement.owner = 1;
    widePlacement.existing_instance = false;
    const PlaceInstanceResult placedWide =
        placeInstance(fixture.store, fixture.terrain, widePlacement);
    CHECK(placedWide.ok);
    CHECK(fixture.store.find(placedWide.placement.id) != nullptr);

    // A non-construction item has no initial-construction gate, and a
    // completed instance may always be put down again.
    fixture.terrain.solids.push_back(Cell{100, -1, 100});
    PlaceInstanceRequest bookPlacement;
    bookPlacement.definition = "test:book";
    bookPlacement.item = 901;
    bookPlacement.pose = Pose::freeAt({100, 0, 100});
    bookPlacement.owner = 1;
    const PlaceInstanceResult placedBook =
        placeInstance(fixture.store, fixture.terrain, bookPlacement);
    CHECK(placedBook.ok);
    CHECK(fixture.store.find(placedBook.placement.id) != nullptr);

    const BlueprintResult blueprint = fixture.blueprint();
    CHECK(blueprint.ok);
    CHECK(blueprint.site != 0);
    const PlacedItemRecord* record = fixture.store.find(blueprint.site);
    CHECK(record != nullptr);
    CHECK(record->item == 0);
    CHECK(record->phase == ConstructionPhase::Blueprint);
    CHECK(!record->active());
    CHECK(fixture.store.fullCellSnapshot().cells.empty());
    const std::array<PlacedChunk, 1> chunk{{{0, 0, 0}}};
    CHECK(fixture.store.residencyFor(chunk).collision.empty());
    CHECK(fixture.store.queryColumn(0, 0).size() == 1);
}

TEST(construction_accepts_partial_delivery_and_staged_work) {
    Fixture fixture("work");
    const BlueprintResult blueprint = fixture.blueprint();
    CHECK(blueprint.ok);

    // Work cannot start while any declared material is missing.
    const WorkResult early =
        advanceConstruction(fixture.store, fixture.items,
                            WorkRequest{blueprint.site, 1.0, carpenter()});
    CHECK(!early.ok);
    CHECK(early.failure == ConstructionFailure::MaterialsMissing);

    const items::InventoryId inventory = fixture.inventoryWithPlanks(4);
    const DeliveryResult partial = deliverMaterials(
        fixture.store, fixture.items, blueprint.site, inventory);
    CHECK(partial.ok);
    CHECK(fixture.store.find(blueprint.site)->construction.delivered.size() ==
          1);
    CHECK(fixture.store.find(blueprint.site)->construction.delivered[0].count ==
          4);

    // Still missing two planks.
    const WorkResult stillShort =
        advanceConstruction(fixture.store, fixture.items,
                            WorkRequest{blueprint.site, 1.0, carpenter()});
    CHECK(!stillShort.ok);
    CHECK(stillShort.failure == ConstructionFailure::MaterialsMissing);

    const items::InventoryId rest = fixture.inventoryWithPlanks(2);
    CHECK(deliverMaterials(fixture.store, fixture.items, blueprint.site, rest)
              .ok);
    CHECK(fixture.store.find(blueprint.site)->construction.delivered[0].count ==
          6);

    ConstructionWorker noSkill;
    const WorkResult missingSkill =
        advanceConstruction(fixture.store, fixture.items,
                            WorkRequest{blueprint.site, 1.0, noSkill});
    CHECK(!missingSkill.ok);
    CHECK(missingSkill.failure == ConstructionFailure::SkillMissing);

    ConstructionWorker noTools;
    noTools.skills = {"carpentry"};
    const WorkResult missingTool =
        advanceConstruction(fixture.store, fixture.items,
                            WorkRequest{blueprint.site, 1.0, noTools});
    CHECK(!missingTool.ok);
    CHECK(missingTool.failure == ConstructionFailure::ToolMissing);

    const WorkResult frame =
        advanceConstruction(fixture.store, fixture.items,
                            WorkRequest{blueprint.site, 6.0, carpenter()});
    CHECK(frame.ok);
    CHECK(!frame.completed);
    CHECK(frame.completed_stages == 1);
    const PlacedItemRecord* building = fixture.store.find(blueprint.site);
    CHECK(building->phase == ConstructionPhase::Building);
    CHECK(!building->active());

    const WorkResult finish =
        advanceConstruction(fixture.store, fixture.items,
                            WorkRequest{blueprint.site, 2.0, carpenter()});
    CHECK(finish.ok);
    CHECK(finish.completed);
    CHECK(finish.item != 0);
    const PlacedItemRecord* complete = fixture.store.find(blueprint.site);
    CHECK(complete->phase == ConstructionPhase::Complete);
    CHECK(complete->active());
    CHECK(complete->item == finish.item);
    CHECK(fixture.items.find(finish.item) != nullptr);
    CHECK(fixture.items.find(finish.item)->location.kind ==
          items::ItemLocationKind::World);
    const std::array<PlacedChunk, 1> chunk{{{0, 0, 0}}};
    CHECK(!fixture.store.residencyFor(chunk).collision.empty());
}

TEST(construction_completed_table_fits_only_a_capable_cargo_actor) {
    Fixture fixture("carry");
    const BlueprintResult blueprint = fixture.blueprint();
    CHECK(blueprint.ok);
    CHECK(deliverMaterials(fixture.store, fixture.items, blueprint.site,
                           fixture.inventoryWithPlanks(6))
              .ok);
    CHECK(advanceConstruction(fixture.store, fixture.items,
                              WorkRequest{blueprint.site, 6.0, carpenter()})
              .ok);
    const WorkResult finish =
        advanceConstruction(fixture.store, fixture.items,
                            WorkRequest{blueprint.site, 2.0, carpenter()});
    CHECK(finish.ok);
    CHECK(finish.completed);

    items::ActorCarryProfile weak = smallActor();
    const items::CarryResult rejected =
        items::pickUp(fixture.items, weak, carryAttempt(weak.id, finish.item));
    CHECK(!rejected.ok);

    items::ActorCarryProfile strong = human();
    const items::CarryResult carried = items::pickUp(
        fixture.items, strong, carryAttempt(strong.id, finish.item));
    CHECK(carried.ok);
    CHECK(fixture.items.cargoItem(strong.id) == finish.item);
    CHECK(items::cargoOccupiesHands(fixture.items, strong.id, noOverride()));
}

TEST(construction_deconstruction_returns_declared_salvage) {
    Fixture fixture("salvage");
    const BlueprintResult blueprint = fixture.blueprint();
    CHECK(blueprint.ok);
    CHECK(deliverMaterials(fixture.store, fixture.items, blueprint.site,
                           fixture.inventoryWithPlanks(6))
              .ok);
    CHECK(advanceConstruction(fixture.store, fixture.items,
                              WorkRequest{blueprint.site, 6.0, carpenter()})
              .ok);
    const WorkResult finish =
        advanceConstruction(fixture.store, fixture.items,
                            WorkRequest{blueprint.site, 2.0, carpenter()});
    CHECK(finish.ok);
    CHECK(finish.completed);
    const items::ItemId original = finish.item;

    DeconstructRequest request;
    request.site = blueprint.site;
    request.worker = carpenter();
    request.salvage_inventory = fixture.items.createInventory(1, 100.0);

    DeconstructResult result =
        deconstruct(fixture.store, fixture.items, request);
    CHECK(result.ok);
    CHECK(fixture.store.find(blueprint.site) == nullptr);
    CHECK(fixture.items.find(original) == nullptr);
    CHECK(result.salvage.size() == 1);
    const items::ItemRecord* plank = fixture.items.find(result.salvage[0]);
    CHECK(plank != nullptr);
    CHECK(plank->definition == "test:plank");
    CHECK(plank->count == 3);
    CHECK(plank->location.kind == items::ItemLocationKind::Inventory);

    // Wrong tools fail before destroying anything.
    const BlueprintResult second = fixture.blueprint();
    CHECK(second.ok);
    CHECK(deliverMaterials(fixture.store, fixture.items, second.site,
                           fixture.inventoryWithPlanks(6))
              .ok);
    CHECK(advanceConstruction(fixture.store, fixture.items,
                              WorkRequest{second.site, 6.0, carpenter()})
              .ok);
    CHECK(advanceConstruction(fixture.store, fixture.items,
                              WorkRequest{second.site, 2.0, carpenter()})
              .completed);
    DeconstructRequest bad;
    bad.site = second.site;
    bad.worker.skills = {"carpentry"};
    const DeconstructResult missingTool =
        deconstruct(fixture.store, fixture.items, bad);
    CHECK(!missingTool.ok);
    CHECK(missingTool.failure == ConstructionFailure::ToolMissing);
    CHECK(fixture.store.find(second.site) != nullptr);
}

TEST(construction_partial_site_and_cargo_survive_reload) {
    Fixture fixture("reload");
    const BlueprintResult blueprint = fixture.blueprint();
    CHECK(blueprint.ok);
    CHECK(deliverMaterials(fixture.store, fixture.items, blueprint.site,
                           fixture.inventoryWithPlanks(4))
              .ok);

    const items::ItemStoreSnapshot itemSnapshot = fixture.items.snapshot();
    const PlacedItemSnapshot placedSnapshot = fixture.store.snapshot();
    const items_codec::File file =
        items_codec::decode(items_codec::encode(itemSnapshot, placedSnapshot));

    items::ItemRegistry registry;
    registry.loadFromManifest(fixture.scratch.root / "assets/definitions.json",
                              fixture.scratch.root);
    items::ItemStore restoredItems;
    restoredItems.setRegistry(&registry);
    restoredItems.restore(file.store);
    PlacedItemStore restoredStore(&registry);
    restoredStore.setWorldWrap(WorldWrap::fromRegions(2, 2));
    restoredStore.restore(file.placed);

    const PlacedItemRecord* restored = restoredStore.find(blueprint.site);
    CHECK(restored != nullptr);
    CHECK(restored->phase == ConstructionPhase::Blueprint);
    CHECK(restored->item == 0);
    CHECK(restored->construction.delivered.size() == 1);
    CHECK(restored->construction.delivered[0].count == 4);

    // Finish the restored site, then reload again while its unique instance
    // sits in a cargo slot.
    const items::InventoryId restoredInventory =
        restoredItems.createInventory(1, 100.0);
    const items::ItemId morePlanks =
        restoredItems.createItem("test:plank", 2, {}, 1);
    CHECK(morePlanks != 0);
    CHECK(restoredItems.moveToInventory(morePlanks, restoredInventory).ok());
    CHECK(deliverMaterials(restoredStore, restoredItems, blueprint.site,
                           restoredInventory)
              .ok);
    CHECK(advanceConstruction(restoredStore, restoredItems,
                              WorkRequest{blueprint.site, 6.0, carpenter()})
              .ok);
    const WorkResult finish =
        advanceConstruction(restoredStore, restoredItems,
                            WorkRequest{blueprint.site, 2.0, carpenter()});
    CHECK(finish.ok);
    CHECK(finish.completed);

    items::ActorCarryProfile strong = human();
    CHECK(items::pickUp(restoredItems, strong,
                        carryAttempt(strong.id, finish.item))
              .ok);
    const items_codec::File cargoFile = items_codec::decode(items_codec::encode(
        restoredItems.snapshot(), restoredStore.snapshot()));
    CHECK(cargoFile.store.cargo.size() == 1);
    CHECK(cargoFile.store.cargo[0].holder == strong.id);
    CHECK(cargoFile.store.cargo[0].item == finish.item);
    CHECK(cargoFile.placed.records.size() == 1);
    CHECK(cargoFile.placed.records[0].item == finish.item);
}
