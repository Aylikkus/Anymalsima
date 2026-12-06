#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "actions/action_service.hpp"
#include "actions/world_action.hpp"
#include "items/item_registry.hpp"
#include "items/item_store.hpp"
#include "serialization/file_io.hpp"
#include "test.hpp"
#include "world/editing/world_editor.hpp"
#include "world/save/actions_codec.hpp"
#include "world_fixture.hpp"

using namespace anym;
using namespace anym::actions;
using namespace anym::items;
using namespace anym::placeables;

namespace {

constexpr std::string_view PickaxeItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:pickaxe",
    name = "item.test.pickaxe.name",
    mass_kg = 1.2,
    stack_size = 1,
    carry_mode = "inventory",
    tags = { "tool", "pickaxe" },
    model = { path = "models/items/test_pickaxe.glb" },
    equipment = { slots = { "hand_left", "hand_right" },
                  body_layouts = { "humanoid" } },
    placeable = {
        placement = "free",
        bounds = { min = { 0, 0, 0 }, max = { 0.2, 0.2, 0.2 } },
        collision = { { name = "body", min = { 0, 0, 0 },
                        max = { 0.2, 0.2, 0.2 } } },
        support = { "floor" }
    },
    capabilities = {
        { kind = "tool", action = "core:mine",
          target_tags = { "rock", "stone" }, tier = 2, work_rate = 1.2,
          stamina_cost = 0.2, skill = "mining" }
    }
}
return item
)LUA";

constexpr std::string_view AxeItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:axe",
    name = "item.test.axe.name",
    mass_kg = 1.4,
    stack_size = 1,
    carry_mode = "inventory",
    tags = { "tool", "axe" },
    model = { path = "models/items/test_axe.glb" },
    equipment = { slots = { "hand_left", "hand_right" },
                  body_layouts = { "humanoid" } },
    placeable = {
        placement = "free",
        bounds = { min = { 0, 0, 0 }, max = { 0.2, 0.2, 0.2 } },
        collision = { { name = "body", min = { 0, 0, 0 },
                        max = { 0.2, 0.2, 0.2 } } },
        support = { "floor" }
    },
    capabilities = {
        { kind = "tool", action = "core:chop",
          target_tags = { "wood", "tree_wood" }, tier = 2, work_rate = 1.0,
          stamina_cost = 0.2, skill = "woodcutting" }
    }
}
return item
)LUA";

constexpr std::string_view BerryItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:berry",
    name = "item.test.berry.name",
    mass_kg = 0.1,
    stack_size = 10,
    carry_mode = "inventory",
    model = { path = "models/items/test_berry.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { 0, 0, 0 }, max = { 0.1, 0.1, 0.1 } },
        collision = { { name = "body", min = { 0, 0, 0 },
                        max = { 0.1, 0.1, 0.1 } } },
        support = { "floor" }
    },
    food = { tags = { "food", "raw" }, nutrition = 4, hydration = 1 }
}
return item
)LUA";

constexpr std::string_view CookedItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:cooked",
    name = "item.test.cooked.name",
    mass_kg = 0.1,
    stack_size = 10,
    carry_mode = "inventory",
    model = { path = "models/items/test_cooked.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { 0, 0, 0 }, max = { 0.1, 0.1, 0.1 } },
        collision = { { name = "body", min = { 0, 0, 0 },
                        max = { 0.1, 0.1, 0.1 } } },
        support = { "floor" }
    },
    food = { tags = { "food", "cooked" }, nutrition = 7, hydration = 1 }
}
return item
)LUA";

constexpr std::string_view StationItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:station",
    name = "item.test.station.name",
    mass_kg = 5.0,
    stack_size = 1,
    carry_mode = "two_handed",
    model = { path = "models/items/test_station.glb" },
    placeable = {
        placement = "snapped",
        bounds = { min = { 0, 0, 0 }, max = { 1, 1, 1 } },
        collision = { { name = "body", min = { 0, 0, 0 },
                        max = { 1, 1, 1 } } },
        support = { "floor" },
        interaction_points = {
            { id = "use", position = { 0.5, 0.5, 0.5 }, radius = 1.0 }
        }
    },
    capabilities = {
        { kind = "station", action = "core:cook",
          recipes = { "test:cooked_berry" }, use_point = "use" }
    },
    recipes = {
        { id = "test:cooked_berry", action = "core:cook",
          inputs = { { item = "test:berry", count = 3, role = "input" } },
          outputs = { { item = "test:cooked", count = 1,
                        tags = { "food", "cooked" } } },
          work = 6.0, stamina_cost = 0.05, skill = "cooking" }
    }
}
return item
)LUA";

struct Scratch {
    explicit Scratch(std::string_view name) {
        root = std::filesystem::path(TEST_SCRATCH_DIR) /
               ("action_" + std::string(name));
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
    void load(ItemRegistry& registry) const {
        registry.loadFromManifest(root / "assets/definitions.json", root);
    }
    std::filesystem::path root;
};

ActionActor makeActor() {
    ActionActor actor;
    actor.profile.id = 42;
    actor.profile.anatomy.species = "human";
    actor.profile.anatomy.layout = "humanoid";
    actor.profile.anatomy.strength_kg = 40.0;
    actor.profile.anatomy.body_mass_kg = 70.0;
    actor.profile.condition.stamina = 100.0;
    actor.profile.condition.max_stamina = 100.0;
    actor.profile.condition.health = 1.0;
    actor.skills["mining"] = 20.0;
    actor.skills["woodcutting"] = 20.0;
    actor.skills["cooking"] = 20.0;
    return actor;
}

struct Fixture {
    explicit Fixture(std::string_view name) : scratch(name) {
        scratch.write("assets/data/items/pickaxe.lua", PickaxeItem);
        scratch.write("assets/data/items/axe.lua", AxeItem);
        scratch.write("assets/data/items/berry.lua", BerryItem);
        scratch.write("assets/data/items/cooked.lua", CookedItem);
        scratch.write("assets/data/items/station.lua", StationItem);
        scratch.manifest(
            {"assets/data/items/pickaxe.lua", "assets/data/items/axe.lua",
             "assets/data/items/berry.lua", "assets/data/items/cooked.lua",
             "assets/data/items/station.lua"});
        scratch.load(registry);
        CHECK(registry.find("test:pickaxe") != nullptr);
        CHECK(registry.find("test:axe") != nullptr);
        CHECK(registry.find("test:station") != nullptr);
        store.setRegistry(&registry);
        placed.setWorldWrap(world.world.wrap());

        auto& blocks =
            const_cast<DataStorage<Block>&>(world.assets.getStorage<Block>());
        blocks.items[1].name = "blocks.test_rock";
        blocks.items[1].material = "materials.test_rock";
        blocks.items[1].properties.hardness = 5;
        blocks.items[1].target_tags = {"rock", "stone"};
        blocks.items[2].name = "blocks.test_wood";
        blocks.items[2].material = "materials.test_wood";
        blocks.items[2].properties.hardness = 3;
        blocks.items[2].target_tags = {"wood"};
        world.load({0, 0, 0});
    }

    TilePos rock() const { return {5, 5, 5}; }
    TilePos wood() const { return {6, 5, 5}; }

    ItemId tool(std::string_view key) {
        const ItemId id = store.createItem(key, 1, {}, 42);
        CHECK(id != 0);
        const InventoryId inventory = store.createInventory(42, 100.0);
        CHECK(inventory != 0);
        CHECK(store.moveToInventory(id, inventory).ok());
        return id;
    }

    InventoryId inventoryWithBerries(uint32_t count) {
        const InventoryId inventory = store.createInventory(42, 100.0);
        CHECK(inventory != 0);
        const ItemId berries = store.createItem("test:berry", count, {}, 42);
        CHECK(berries != 0);
        CHECK(store.moveToInventory(berries, inventory).ok());
        return inventory;
    }

    struct SpawnedStation {
        ItemId item = 0;
        PlacedItemId placed = 0;
        uint64_t revision = 0;
    };

    SpawnedStation station() {
        SpawnedStation result;
        result.item = store.createItem("test:station", 1, {}, 42);
        CHECK(result.item != 0);
        PlacedItemInit init;
        init.definition = "test:station";
        init.item = result.item;
        init.pose = Pose::anchored(0, 0, 0);
        init.owner = 42;
        result.placed = placed.create(init);
        CHECK(result.placed != 0);
        const auto* record = placed.find(result.placed);
        CHECK(record != nullptr);
        result.revision = record->revision;
        return result;
    }

    Scratch scratch;
    test::WorldFixture world;
    ItemRegistry registry;
    ItemStore store;
    PlacedItemStore placed{&registry};
    WorldEditor editor{world.chunks, &world.sunlight,
                       world.assets.getStorage<Block>()};
    EditorActionEnvironment environment{world.chunks, editor,
                                        world.assets.getStorage<Block>()};
};

ActionReserveRequest breakRequest(ItemId tool, TilePos tile,
                                  std::string action) {
    ActionReserveRequest request;
    request.kind = ActionKind::Break;
    request.actor = 42;
    request.tool = tool;
    request.tile = tile;
    request.action = std::move(action);
    request.now = 0.0;
    return request;
}

}  // namespace

TEST(action_break_work_scales_with_power_and_hardness) {
    ActionTarget target;
    target.tags = {"rock"};
    target.hardness = 5;

    items::ActionDefinition mine;
    mine.id = "core:mine";
    mine.work_rate = 1.2;
    mine.tier = 2;
    mine.skill = "mining";

    ActionActor weak = makeActor();
    weak.profile.anatomy.strength_kg = 20.0;
    weak.profile.condition.health = 0.5;
    weak.profile.condition.injuries = {"arm"};
    weak.skills["mining"] = 0.0;

    ActionActor strong = makeActor();
    strong.profile.anatomy.strength_kg = 60.0;
    strong.skills["mining"] = 80.0;

    EQUAL(breakWork(target), 6.0, "block hardness sets total work");
    target.hardness = 10;
    EQUAL(breakWork(target), 11.0, "harder block needs more work");

    target.hardness = 5;
    const WorkPower weakPower = breakPower(weak, mine, target);
    const WorkPower strongPower = breakPower(strong, mine, target);
    CHECK(strongPower.total() > weakPower.total() * 2.0);
    CHECK(breakWorkRate(strong, mine, target) >
          breakWorkRate(weak, mine, target));

    items::Recipe recipe;
    recipe.work = 6.0;
    recipe.skill = "cooking";
    ActionActor cook = makeActor();
    cook.skills["cooking"] = 100.0;
    const double skilled = recipeWorkRate(cook, recipe);
    cook.skills["cooking"] = 0.0;
    const double unskilled = recipeWorkRate(cook, recipe);
    CHECK(skilled > unskilled);
    cook.profile.condition.stamina = 0.0;
    EQUAL(recipeWorkRate(cook, recipe), 0.0, "exhausted actor cannot work");
}

TEST(action_break_progress_rejects_wrong_tool_and_commits_once) {
    Fixture fixture("break");
    const auto pickaxe = fixture.tool("test:pickaxe");
    const auto axe = fixture.tool("test:axe");
    ActionService service(fixture.registry, fixture.store, &fixture.placed,
                          &fixture.environment);
    const ActionActor actor = makeActor();

    CHECK(fixture.editor.placeBlock(fixture.rock(), 2) == EditStatus::Applied);
    auto request = breakRequest(pickaxe, fixture.rock(), "core:mine");
    const auto reserved = service.reserve(request, actor);
    CHECK(reserved.ok);
    CHECK(service.find(reserved.action) != nullptr);
    EQUAL(int(service.find(reserved.action)->status),
          int(ActionStatus::Reserved), "reserved before start");
    EQUAL(fixture.store.reservation(pickaxe), reserved.action,
          "tool claim is held");

    const auto summary = service.summary(reserved.action);
    CHECK(summary.has_value());
    EQUAL(summary->total_work, 6.0, "rock work");
    EQUAL(summary->completed_work, 0.0, "no progress before work");
    CHECK(summary->effects.removes_block);

    const auto started = service.start(reserved.action, actor, 0.0);
    CHECK(started.ok);
    const auto step = service.advance(reserved.action, actor, 0.5, 0.5);
    CHECK(step.ok);
    CHECK(step.completed_work > 0.0);
    CHECK(step.remaining_work > 0.0);
    CHECK(!step.ready);
    CHECK(
        fixture.world.tile(fixture.rock().x, fixture.rock().y, fixture.rock().z)
            .block_id == 2);

    const auto early = service.commit(reserved.action);
    CHECK(!early.ok);
    EQUAL(int(early.failure), int(ActionFailure::NotReady),
          "block is not removed before progress completes");

    const auto rest = service.advance(reserved.action, actor, 2.0, 100.0);
    CHECK(rest.ok);
    CHECK(rest.ready);
    const auto committed = service.commit(reserved.action);
    CHECK(committed.ok);
    EQUAL(
        fixture.world.tile(fixture.rock().x, fixture.rock().y, fixture.rock().z)
            .block_id,
        0, "block removed through the world editor");
    EQUAL(fixture.store.reservation(pickaxe), ActionId(0),
          "tool claim released");
    CHECK(committed.effects.removes_block);

    const auto again = service.commit(reserved.action);
    CHECK(!again.ok);
    EQUAL(int(again.failure), int(ActionFailure::WrongStatus),
          "a completed action cannot commit twice");

    CHECK(fixture.editor.placeBlock(fixture.rock(), 2) == EditStatus::Applied);
    request.tool = axe;
    request.action = "core:chop";
    const auto axeOnRock = service.reserve(request, actor);
    CHECK(!axeOnRock.ok);
    EQUAL(int(axeOnRock.failure), int(ActionFailure::WrongTool),
          "axe cannot mine rock");

    CHECK(fixture.editor.placeBlock(fixture.wood(), 3) == EditStatus::Applied);
    request.tile = fixture.wood();
    request.tool = pickaxe;
    request.action = "core:mine";
    const auto pickOnWood = service.reserve(request, actor);
    CHECK(!pickOnWood.ok);
    EQUAL(int(pickOnWood.failure), int(ActionFailure::WrongTool),
          "pickaxe cannot chop wood");

    request.tool = axe;
    request.action = "core:chop";
    const auto chopped = service.reserve(request, actor);
    CHECK(chopped.ok);
    EQUAL(service.find(chopped.action)->total_work, 4.0, "wood work");
    CHECK(service.start(chopped.action, actor, 0.0).ok);
    CHECK(service.advance(chopped.action, actor, 10.0, 100.0).ready);
    CHECK(service.commit(chopped.action).ok);
    EQUAL(
        fixture.world.tile(fixture.wood().x, fixture.wood().y, fixture.wood().z)
            .block_id,
        0, "wood removed");
}

TEST(action_cook_consumes_inputs_and_produces_food_once) {
    Fixture fixture("cook");
    const auto station = fixture.station();
    const auto inventory = fixture.inventoryWithBerries(5);
    const auto berryStack = fixture.store.inventoryEntries(inventory).front();
    ActionService service(fixture.registry, fixture.store, &fixture.placed,
                          &fixture.environment);
    const ActionActor actor = makeActor();

    ActionReserveRequest request;
    request.kind = ActionKind::Recipe;
    request.actor = 42;
    request.station = station.placed;
    request.station_revision = station.revision;
    request.recipe = "test:cooked_berry";
    request.inventory = inventory;
    request.owner = 42;
    const auto reserved = service.reserve(request, actor);
    CHECK(reserved.ok);
    const ActionRecord* record = service.find(reserved.action);
    CHECK(record != nullptr);
    EQUAL(record->consumptions.size(), std::size_t(1), "one input stack");
    EQUAL(record->consumptions[0].count, 3u, "three berries claimed");
    EQUAL(fixture.store.reservation(berryStack), reserved.action,
          "input claim held");

    CHECK(service.start(reserved.action, actor, 0.0).ok);
    CHECK(!service.commit(reserved.action).ok);
    CHECK(service.advance(reserved.action, actor, 1.0, 100.0).ready);
    const auto committed = service.commit(reserved.action);
    CHECK(committed.ok);
    EQUAL(fixture.store.find(berryStack)->count, 2u, "three berries consumed");
    EQUAL(committed.produced.size(), std::size_t(1), "one output stack");
    const auto* output = fixture.store.find(committed.produced.front());
    CHECK(output != nullptr);
    EQUAL(output->definition, std::string("test:cooked"), "cooked food");
    EQUAL(output->count, 1u, "one cooked food produced");
    EQUAL(fixture.store.reservation(berryStack), ActionId(0),
          "input claim released");

    const auto second = service.commit(reserved.action);
    CHECK(!second.ok);
    EQUAL(int(second.failure), int(ActionFailure::WrongStatus),
          "cooking cannot repeat the result");
    EQUAL(fixture.store.find(berryStack)->count, 2u,
          "no extra berries were consumed");
}

TEST(action_save_resume_and_batching_match) {
    auto run = [](std::string_view name, bool saveResume) {
        Fixture fixture(name);
        const auto pickaxe = fixture.tool("test:pickaxe");
        ActionActor actor = makeActor();
        ActionService first(fixture.registry, fixture.store, &fixture.placed,
                            &fixture.environment);
        CHECK(fixture.editor.placeBlock(fixture.rock(), 2) ==
              EditStatus::Applied);
        const auto reserved = first.reserve(
            breakRequest(pickaxe, fixture.rock(), "core:mine"), actor);
        CHECK(reserved.ok);
        CHECK(first.start(reserved.action, actor, 0.0).ok);

        ActionService* service = &first;
        ActionService restored(fixture.registry, fixture.store, &fixture.placed,
                               &fixture.environment);
        if (saveResume) {
            CHECK(first.advance(reserved.action, actor, 0.5, 0.5).ok);
            CHECK(first.interrupt(reserved.action).ok);
            const auto bytes = actions_codec::encode(first.snapshot());
            const auto file = actions_codec::decode(bytes);
            CHECK(file.actions.actions.size() == 1);
            CHECK(restored.restore(file.actions).empty());
            CHECK(restored.resume(reserved.action, actor, 0.5).ok);
            service = &restored;
        }

        double now = saveResume ? 0.5 : 0.0;
        for (int i = 0; i < 15; ++i) {
            now += 0.1;
            CHECK(service->advance(reserved.action, actor, now, 0.1).ok);
        }
        now = 10.0;
        CHECK(service->advance(reserved.action, actor, now, 100.0).ready);
        const auto summary = service->summary(reserved.action);
        CHECK(summary.has_value());
        CHECK(summary->ready);
        const auto committed = service->commit(reserved.action);
        CHECK(committed.ok);
        CHECK(fixture.world
                  .tile(fixture.rock().x, fixture.rock().y, fixture.rock().z)
                  .block_id == 0);
        EQUAL(fixture.store.reservation(pickaxe), ActionId(0),
              "all claims released");
        return *summary;
    };

    const auto plain = run("batch_plain", false);
    const auto saved = run("batch_saved", true);
    CHECK(std::abs(plain.completed_work - saved.completed_work) < 1e-9);
    EQUAL(plain.next_deadline, saved.next_deadline,
          "next deadline survives batching and handover");
    EQUAL(int(plain.status), int(saved.status), "same final status");
}

TEST(action_cook_batching_and_handover_match) {
    auto run = [](std::string_view name, bool handover) {
        Fixture fixture(name);
        const auto station = fixture.station();
        const auto inventory = fixture.inventoryWithBerries(5);
        ActionService first(fixture.registry, fixture.store, &fixture.placed,
                            &fixture.environment);
        const ActionActor actor = makeActor();
        ActionReserveRequest request;
        request.kind = ActionKind::Recipe;
        request.actor = 42;
        request.station = station.placed;
        request.station_revision = station.revision;
        request.recipe = "test:cooked_berry";
        request.inventory = inventory;
        request.owner = 42;
        const auto reserved = first.reserve(request, actor);
        CHECK(reserved.ok);
        CHECK(first.start(reserved.action, actor, 0.0).ok);

        ActionService* service = &first;
        ActionService restored(fixture.registry, fixture.store, &fixture.placed,
                               &fixture.environment);
        if (handover) {
            CHECK(first.advance(reserved.action, actor, 0.5, 0.5).ok);
            CHECK(first.interrupt(reserved.action).ok);
            const auto bytes = actions_codec::encode(first.snapshot());
            const auto file = actions_codec::decode(bytes);
            CHECK(restored.restore(file.actions).empty());
            CHECK(restored.resume(reserved.action, actor, 0.5).ok);
            service = &restored;
        }

        double now = handover ? 0.5 : 0.0;
        for (int i = 0; i < 12; ++i) {
            now += 0.15;
            CHECK(service->advance(reserved.action, actor, now, 0.15).ok);
        }
        now = 10.0;
        CHECK(service->advance(reserved.action, actor, now, 100.0).ready);
        const auto summary = service->summary(reserved.action);
        CHECK(summary.has_value());
        CHECK(service->commit(reserved.action).ok);

        uint32_t berries = 0;
        uint32_t cooked = 0;
        for (items::ItemId id : fixture.store.inventoryEntries(inventory)) {
            const auto* item = fixture.store.find(id);
            if (!item) continue;
            if (item->definition == "test:berry") berries += item->count;
            if (item->definition == "test:cooked") cooked += item->count;
        }
        EQUAL(berries, 2u, "same remaining berries after handover");
        EQUAL(cooked, 1u, "same cooked food after handover");
        return *summary;
    };

    const auto plain = run("cook_batch_plain", false);
    const auto handed = run("cook_batch_handover", true);
    CHECK(std::abs(plain.completed_work - handed.completed_work) < 1e-9);
    EQUAL(plain.next_deadline, handed.next_deadline,
          "cooking deadline survives batching");
    EQUAL(plain.remaining_work, handed.remaining_work,
          "both paths finish the same work");
}

TEST(action_codec_roundtrip_and_corruption) {
    Fixture fixture("codec");
    const auto station = fixture.station();
    const auto inventory = fixture.inventoryWithBerries(5);
    ActionService service(fixture.registry, fixture.store, &fixture.placed,
                          &fixture.environment);
    const ActionActor actor = makeActor();
    ActionReserveRequest request;
    request.kind = ActionKind::Recipe;
    request.actor = 42;
    request.station = station.placed;
    request.station_revision = station.revision;
    request.recipe = "test:cooked_berry";
    request.inventory = inventory;
    request.owner = 42;
    const auto berryStack = fixture.store.inventoryEntries(inventory).front();
    const auto reserved = service.reserve(request, actor);
    CHECK(reserved.ok);
    CHECK(service.start(reserved.action, actor, 0.0).ok);
    CHECK(service.advance(reserved.action, actor, 1.0, 1.0).ok);
    EQUAL(fixture.store.reservation(berryStack), reserved.action,
          "input claim held before save");

    const auto snapshot = service.snapshot();
    const auto bytes = actions_codec::encode(snapshot);
    const auto file = actions_codec::decode(bytes);
    EQUAL(file.actions.actions.size(), std::size_t(1), "one action saved");
    EQUAL(file.actions.actions[0].id, reserved.action, "action id saved");
    CHECK(file.actions.actions[0].completed_work > 0.0);
    EQUAL(file.actions.actions[0].recipe, std::string("test:cooked_berry"),
          "recipe key saved");

    Bytes corrupt = bytes;
    corrupt.pop_back();
    bool threw = false;
    try {
        (void)actions_codec::decode(corrupt);
    } catch (const SerializationError&) {
        threw = true;
    }
    CHECK(threw);

    // A missing actions file must not leave an item permanently claimed by an
    // action that no longer exists.
    ActionService empty(fixture.registry, fixture.store, &fixture.placed,
                        &fixture.environment);
    CHECK(empty.restore({}).empty());
    EQUAL(fixture.store.reservation(berryStack), ActionId(0),
          "orphan input claim released");
}
