#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "actions/interaction.hpp"
#include "items/item_registry.hpp"
#include "items/item_store.hpp"
#include "serialization/file_io.hpp"
#include "test.hpp"
#include "world/placeables/placed_item_store.hpp"

using namespace anym;
using namespace anym::actions;
using namespace anym::items;
using namespace anym::placeables;

namespace {

struct Scratch {
    explicit Scratch(std::string_view name) {
        root = std::filesystem::path(TEST_SCRATCH_DIR) /
               ("interaction_" + std::string(name));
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
    }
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
    }
}
return item
)LUA";

constexpr std::string_view StationScript = R"LUA(
local item = {
    api_version = 1,
    id = "test:station",
    name = "item.test.station.name",
    mass_kg = 5.0,
    carry_mode = "two_handed",
    model = { path = "models/items/test_station.glb" },
    placeable = {
        placement = "snapped",
        bounds = { min = { 0, 0, 0 }, max = { 1, 1, 1 } },
        collision = { { name = "body", min = { 0, 0, 0 },
                        max = { 1, 1, 1 } } },
        support = { "floor" },
        interaction_points = {
            { id = "use", position = { 0.5, 0.5, 0.5 }, radius = 0.5 }
        }
    },
    ui = {
        title = "static.title",
        controls = {
            { type = "label", id = "hint", text = "static.hint" },
            { type = "button", id = "bad", label = "ui.bad",
              action = "test:undeclared" },
            { type = "progress", id = "heat", label = "ui.heat",
              value = 0.5 },
            { type = "item_slot", id = "fuel", item = "test:berry",
              count = 2 }
        }
    },
    capabilities = {
        { kind = "station", action = "core:serve",
          recipes = { "test:recipe" }, use_point = "use" }
    },
    recipes = {
        {
            id = "test:recipe",
            action = "core:cook",
            inputs = { { item = "test:berry", count = 1 } },
            outputs = { { item = "test:cooked", count = 1 } },
            work = 1.0
        }
    },
    on_interact = function(context)
        assert(context.actor > 0)
        return {
            title = "script.title",
            controls = {
                { type = "label", id = "armed", text = "script.body" },
                { type = "button", id = "serve", label = "ui.serve",
                  action = "core:serve" },
                { type = "button", id = "forge", label = "ui.forge" },
                { type = "button", id = "undeclared", label = "ui.bad" }
            }
        }
    end,
    on_ui = function(context)
        local id = context.event_data.id
        if id == "serve" then
            return { request = { kind = "action", action = "core:serve" } }
        elseif id == "forge" then
            return { request = { kind = "action", action = "core:cook",
                                 actor = 999, placed = 999 } }
        elseif id == "undeclared" then
            return { request = { kind = "action", action = "test:other" } }
        end
        return nil
    end
}
return item
)LUA";

constexpr std::string_view NativeScript = R"LUA(
local item = {
    api_version = 1,
    id = "test:native",
    name = "item.test.native.name",
    mass_kg = 5.0,
    carry_mode = "two_handed",
    model = { path = "models/items/test_native.glb" },
    placeable = {
        placement = "snapped",
        bounds = { min = { 0, 0, 0 }, max = { 1, 1, 1 } },
        collision = { { name = "body", min = { 0, 0, 0 },
                        max = { 1, 1, 1 } } },
        support = { "floor" },
        interaction_points = {
            { id = "use", position = { 0.5, 0.5, 0.5 }, radius = 0.5 }
        }
    },
    capabilities = {
        { kind = "station", action = "core:serve",
          recipes = { "test:native_recipe" }, use_point = "use" },
        { kind = "storage" }
    },
    recipes = {
        {
            id = "test:native_recipe",
            action = "core:cook",
            inputs = { { item = "test:berry", count = 1 } },
            outputs = { { item = "test:cooked", count = 1 } },
            work = 1.0
        }
    }
}
return item
)LUA";

struct Fixture {
    explicit Fixture(std::string_view name) : scratch(name) {
        scratch.write("assets/data/items/berry.lua", BerryItem);
        scratch.write("assets/data/items/cooked.lua", CookedItem);
        scratch.write("assets/data/items/station.lua", StationScript);
        scratch.write("assets/data/items/native.lua", NativeScript);
        scratch.manifest(
            {"assets/data/items/berry.lua", "assets/data/items/cooked.lua",
             "assets/data/items/station.lua", "assets/data/items/native.lua"});
        scratch.load(registry);
        CHECK(registry.find("test:station") != nullptr);
        CHECK(registry.find("test:native") != nullptr);
        store.setRegistry(&registry);
        placed = PlacedItemStore(&registry);
    }

    struct Spawned {
        ItemId item = 0;
        PlacedItemId placed = 0;
        uint64_t revision = 0;
    };

    Spawned spawn(std::string_view key) {
        Spawned result;
        result.item = store.createItem(key);
        CHECK(result.item != 0);
        PlacedItemInit init;
        init.definition = std::string(key);
        init.item = result.item;
        init.pose = Pose::anchored(0, 0, 0);
        result.placed = placed.create(init);
        CHECK(result.placed != 0);
        const auto* record = placed.find(result.placed);
        CHECK(record != nullptr);
        result.revision = record->revision;
        return result;
    }

    Scratch scratch;
    ItemRegistry registry;
    ItemStore store;
    PlacedItemStore placed;
};

struct TestEnvironment final : InteractionEnvironment {
    bool visible = true;
    bool permitted = true;
    mutable int visibility_checks = 0;

    bool lineOfSight(const Vec3d&, const Vec3d&) const override {
        ++visibility_checks;
        return visible;
    }
    bool canUse(const InteractionActor&,
                const PlacedItemRecord&) const override {
        return permitted;
    }
};

InteractionActor actorAt(double x, double y = 1.5, double z = 2.0) {
    InteractionActor actor;
    actor.id = 7;
    actor.eye = {x, y, z};
    actor.reach_m = 3.0;
    return actor;
}

InteractionOpenRequest openFor(const Fixture::Spawned& spawned,
                               InteractionActor actor) {
    InteractionOpenRequest request;
    request.actor = actor;
    request.placed = spawned.placed;
    request.revision = spawned.revision;
    return request;
}

}  // namespace

TEST(interaction_session_opens_validated_panel_and_events) {
    Fixture fixture("open");
    const auto spawned = fixture.spawn("test:station");
    TestEnvironment environment;
    InteractionSession session(fixture.registry, fixture.store, fixture.placed,
                               environment);

    const InteractionActor actor = actorAt(0.5);
    const auto opened = session.open(openFor(spawned, actor));
    CHECK(opened.ok);
    CHECK(session.active());
    EQUAL(session.state().actor, ActorId(7), "session actor");
    EQUAL(session.state().placed, spawned.placed, "session placed id");
    EQUAL(session.state().point, std::string("use"), "station use point");
    CHECK(session.state().claim != 0);
    EQUAL(session.state().ui.title, std::string("script.title"),
          "script callback replaces the static panel");
    CHECK(session.state().ui.controls.size() >= 3);
    CHECK(environment.visibility_checks > 0);

    InteractionEvent stale;
    stale.control = "serve";
    stale.ui_revision = session.state().ui_revision + 1;
    const auto rejected = session.handle(actor, stale);
    CHECK(!rejected.accepted);
    EQUAL(int(rejected.failure), int(InteractionFailure::UiRevisionMismatch),
          "stale panel revision");
    CHECK(session.active());

    InteractionEvent serve;
    serve.control = "serve";
    serve.ui_revision = session.state().ui_revision;
    const auto accepted = session.handle(actor, serve);
    CHECK(accepted.accepted);
    CHECK(accepted.request.has_value());
    EQUAL(int(accepted.request->kind), int(InteractionRequestKind::Action),
          "declared action request");
    EQUAL(accepted.request->action, std::string("core:serve"), "action key");
    EQUAL(accepted.request->definition, std::string("test:station"),
          "request stays bound to the session item");
    EQUAL(accepted.request->placed, spawned.placed,
          "request names the session target");
    EQUAL(accepted.request->revision, spawned.revision,
          "request captures the observed revision");
    EQUAL(accepted.request->claim, session.state().claim,
          "request carries the session claim");

    InteractionActor forged = actor;
    forged.id = 8;
    const auto forgedResult = session.handle(forged, serve);
    CHECK(!forgedResult.accepted);
    EQUAL(int(forgedResult.failure), int(InteractionFailure::ForgedActor),
          "another actor cannot reuse the panel");
    CHECK(!session.active());

    const auto reopened = session.open(openFor(spawned, actor));
    CHECK(reopened.ok);
    CHECK(session.active());
}

TEST(interaction_session_revalidates_range_revision_and_removal) {
    Fixture fixture("revalidate");
    const auto spawned = fixture.spawn("test:station");
    TestEnvironment environment;
    InteractionSession session(fixture.registry, fixture.store, fixture.placed,
                               environment);
    const InteractionActor actor = actorAt(0.5);

    CHECK(session.open(openFor(spawned, actor)).ok);
    const auto movedAway = session.update(actorAt(40.0, 1.5, 40.0));
    CHECK(!movedAway.ok);
    EQUAL(int(movedAway.failure), int(InteractionFailure::OutOfRange),
          "range check");
    CHECK(!session.active());
    EQUAL(int(session.state().failure), int(InteractionFailure::OutOfRange),
          "failure retained after close");

    CHECK(session.open(openFor(spawned, actor)).ok);
    CHECK(fixture.placed.updatePose(spawned.placed, Pose::anchored(0, 0, 1)));
    const auto changed = session.update(actor);
    CHECK(!changed.ok);
    EQUAL(int(changed.failure), int(InteractionFailure::RevisionMismatch),
          "revision check");

    const auto fresh = fixture.spawn("test:station");
    CHECK(session.open(openFor(fresh, actor)).ok);
    CHECK(fixture.placed.remove(fresh.placed));
    const auto removed = session.update(actor);
    CHECK(!removed.ok);
    EQUAL(int(removed.failure), int(InteractionFailure::UnknownTarget),
          "removed station closes the session");

    const auto sighted = fixture.spawn("test:station");
    environment.visible = false;
    const auto blocked = session.open(openFor(sighted, actor));
    CHECK(!blocked.ok);
    EQUAL(int(blocked.failure), int(InteractionFailure::NoLineOfSight),
          "obstructed interaction is refused");

    environment.visible = true;
    environment.permitted = false;
    const auto forbidden = session.open(openFor(sighted, actor));
    CHECK(!forbidden.ok);
    EQUAL(int(forbidden.failure), int(InteractionFailure::PermissionDenied),
          "permission check");
}

TEST(interaction_session_rejects_forged_and_script_requests) {
    Fixture fixture("forged");
    const auto spawned = fixture.spawn("test:station");
    TestEnvironment environment;
    InteractionSession session(fixture.registry, fixture.store, fixture.placed,
                               environment);
    const InteractionActor actor = actorAt(0.5);

    CHECK(session.open(openFor(spawned, actor)).ok);
    InteractionEvent forge;
    forge.control = "forge";
    forge.ui_revision = session.state().ui_revision;
    const auto forged = session.handle(actor, forge);
    CHECK(!forged.accepted);
    EQUAL(int(forged.failure), int(InteractionFailure::ForgedRequest),
          "script cannot retarget another actor or item");
    CHECK(!session.active());

    CHECK(session.open(openFor(spawned, actor)).ok);
    InteractionEvent undeclared;
    undeclared.control = "undeclared";
    undeclared.ui_revision = session.state().ui_revision;
    const auto refused = session.handle(actor, undeclared);
    CHECK(!refused.accepted);
    EQUAL(int(refused.failure), int(InteractionFailure::UndeclaredAction),
          "script cannot request an action it does not declare");

    CHECK(session.open(openFor(spawned, actor)).ok);
    InteractionEvent staticBad;
    staticBad.control = "bad";
    staticBad.ui_revision = session.state().ui_revision;
    // The script callback replaced the static panel, so the old control is
    // genuinely absent rather than silently accepted.
    const auto missing = session.handle(actor, staticBad);
    CHECK(!missing.accepted);
    EQUAL(int(missing.failure), int(InteractionFailure::UnknownControl),
          "old static controls do not survive a panel replacement");
}

TEST(interaction_session_native_station_and_storage_panels) {
    Fixture fixture("native");
    const auto spawned = fixture.spawn("test:native");
    const InventoryId storage = fixture.store.createInventory(1, 100.0);
    const ItemId berries = fixture.store.createItem("test:berry", 4);
    CHECK(berries != 0);
    CHECK(fixture.store.moveToInventory(berries, storage).ok());

    TestEnvironment environment;
    InteractionSession session(fixture.registry, fixture.store, fixture.placed,
                               environment);
    InteractionOpenRequest request = openFor(spawned, actorAt(0.5));
    request.storage_inventory = storage;
    const auto opened = session.open(request);
    CHECK(opened.ok);
    CHECK(session.state().ui.native);
    EQUAL(session.state().ui.title, std::string("item.test.native.name"),
          "native panel title");

    bool recipe_button = false;
    bool storage_slot = false;
    for (const auto& control : session.state().ui.controls) {
        if (control.kind == InteractionControlKind::Button &&
            control.recipe == "test:native_recipe")
            recipe_button = true;
        if (control.kind == InteractionControlKind::ItemSlot &&
            control.instance == berries && control.count == 4)
            storage_slot = true;
    }
    CHECK(recipe_button);
    CHECK(storage_slot);

    InteractionEvent take;
    take.control = "storage:" + std::to_string(berries);
    take.ui_revision = session.state().ui_revision;
    const auto result = session.handle(actorAt(0.5), take);
    CHECK(result.accepted);
    CHECK(result.request.has_value());
    EQUAL(int(result.request->kind), int(InteractionRequestKind::StorageItem),
          "storage item request");
    EQUAL(result.request->item, berries, "storage item id");
    EQUAL(result.request->inventory, storage, "storage inventory id");

    InteractionEvent craft;
    craft.control = "recipe:test:native_recipe";
    craft.ui_revision = session.state().ui_revision;
    const auto cooked = session.handle(actorAt(0.5), craft);
    CHECK(cooked.accepted);
    CHECK(cooked.request.has_value());
    EQUAL(int(cooked.request->kind), int(InteractionRequestKind::Recipe),
          "native recipe request");
    EQUAL(cooked.request->recipe, std::string("test:native_recipe"),
          "recipe id");
    EQUAL(cooked.request->action, std::string("core:cook"), "recipe action");
}
