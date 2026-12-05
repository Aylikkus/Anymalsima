#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "actions/action_target.hpp"
#include "flora_assets.hpp"
#include "items/item_registry.hpp"
#include "serialization/file_io.hpp"
#include "test.hpp"

using namespace anym::items;

namespace {

struct Scratch {
    explicit Scratch(std::string_view name) {
        root = std::filesystem::path(TEST_SCRATCH_DIR) /
               ("item_registry_" + std::string(name));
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

    void manifest(const std::vector<std::string>& paths) const {
        Json json = Json::object();
        json["item_scripts"] = paths;
        FileIO::writeJson((root / "assets/definitions.json").string(), json);
    }

    void load(ItemRegistry& registry) const {
        registry.loadFromManifest(root / "assets/definitions.json", root);
    }

    std::filesystem::path root;
};

std::size_t errorCount(const ItemRegistry& registry) {
    std::size_t count = 0;
    for (const RegistryDiagnostic& diagnostic : registry.diagnostics())
        if (diagnostic.severity == RegistryDiagnosticSeverity::Error) ++count;
    return count;
}

bool mentions(const ItemRegistry& registry, std::string_view text) {
    for (const RegistryDiagnostic& diagnostic : registry.diagnostics())
        if (diagnostic.message.find(text) != std::string::npos) return true;
    return false;
}

bool hasTag(const std::vector<std::string>& tags, std::string_view tag) {
    return std::find(tags.begin(), tags.end(), tag) != tags.end();
}

void loadTargetAssets(test::FloraAssets& assets) {
    assets.loadContent<Block>("blocks/rocks.json");
    assets.loadContent<Block>("blocks/trees.json");
    assets.loadContent<Block>("blocks/timber.json");
    assets.loadContent<Tree>("trees/trees.json");
}

const ItemDefinition* requireItem(const ItemRegistry& registry,
                                  std::string_view key) {
    const ItemDefinition* item = registry.find(key);
    CHECK(item != nullptr);
    CHECK(item->valid);
    return item;
}

void requireNoErrors(const ItemRegistry& registry) {
    for (const RegistryDiagnostic& diagnostic : registry.diagnostics())
        if (diagnostic.severity == RegistryDiagnosticSeverity::Error)
            throw std::runtime_error(diagnostic.path + " " + diagnostic.item +
                                     ": " + diagnostic.message);
}

}  // namespace

TEST(item_registry_core_content_loads) {
    ItemRegistry registry;
    registry.loadFromManifest(ITEM_MANIFEST_PATH, ASSET_ROOT);
    requireNoErrors(registry);

    for (const char* key :
         {"core:iron_pickaxe", "core:iron_axe", "core:campfire", "core:table",
          "core:wall_bracket", "core:wall_lamp", "core:book",
          "core:raw_berries", "core:cooked_berries"})
        requireItem(registry, key);

    const ItemDefinition* pickaxe = requireItem(registry, "core:iron_pickaxe");
    CHECK(pickaxe->stack_size == 1);
    EQUAL(pickaxe->icon, std::string("items.iron_pickaxe"), "pickaxe icon");
    CHECK(pickaxe->model.has_value());
    EQUAL(pickaxe->model->path, std::string("models/items/iron_pickaxe.glb"),
          "pickaxe model");
    CHECK(pickaxe->hand_transform.has_value());

    const ItemDefinition* axe = requireItem(registry, "core:iron_axe");
    EQUAL(axe->model->path, std::string("models/items/iron_axe.glb"),
          "axe model");

    const ItemDefinition* table = requireItem(registry, "core:table");
    CHECK(table->placeable.has_value());
    CHECK(table->placeable->mode == PlacementMode::Snapped);
    CHECK(table->placeable->providers.size() == 1);
    CHECK(table->placeable->providers[0].kind == ProviderKind::TableTop);
    EQUAL(table->placeable->providers[0].surface, std::string("table_top"),
          "table provider surface");

    const ItemDefinition* bracket = requireItem(registry, "core:wall_bracket");
    CHECK(bracket->placeable.has_value());
    CHECK(!bracket->placeable->support.empty());
    CHECK(bracket->placeable->support[0].kind == SupportKind::WallMount);
    CHECK(bracket->placeable->providers.size() == 1);
    CHECK(bracket->placeable->providers[0].kind == ProviderKind::Bracket);

    const ItemDefinition* lamp = requireItem(registry, "core:wall_lamp");
    CHECK(lamp->placeable.has_value());
    CHECK(lamp->placeable->mode == PlacementMode::Free);
    CHECK(lamp->placeable->support.size() == 1);
    CHECK(lamp->placeable->support[0].kind == SupportKind::ItemSurface);
    EQUAL(lamp->placeable->support[0].surface, std::string("wall_mount"),
          "lamp support surface");
    CHECK(lamp->placeable->light.has_value());

    const ItemDefinition* book = requireItem(registry, "core:book");
    CHECK(book->placeable.has_value());
    CHECK(book->placeable->mode == PlacementMode::Free);
    CHECK(book->placeable->unsupported == UnsupportedBehavior::Drop);
    CHECK(book->placeable->support.size() == 1);
    CHECK(book->placeable->support[0].kind == SupportKind::ItemSurface);
    EQUAL(book->placeable->support[0].surface, std::string("table_top"),
          "book support surface");
}

TEST(item_registry_matches_rock_and_wood_targets) {
    ItemRegistry registry;
    registry.loadFromManifest(ITEM_MANIFEST_PATH, ASSET_ROOT);
    requireNoErrors(registry);

    test::FloraAssets assets;
    loadTargetAssets(assets);

    const Block& rock = assets.getStorage<Block>().get("blocks.limestone");
    const anym::actions::ActionTarget rockTarget =
        anym::actions::blockActionTarget(rock, 7);
    CHECK(rockTarget.hasTag("rock"));
    CHECK(rockTarget.hasTag("stone"));
    EQUAL(int(rockTarget.hardness), int(rock.properties.hardness),
          "rock target keeps native hardness");
    EQUAL(rockTarget.revision, uint64_t(7), "rock target revision");

    const Block& timber = assets.getStorage<Block>().get("blocks.oak_timber");
    const anym::actions::ActionTarget timberTarget =
        anym::actions::blockActionTarget(timber);
    CHECK(timberTarget.hasTag("wood"));

    const Block& spruce = assets.getStorage<Block>().get("blocks.spruce_wood");
    const Tree& spruceTree = assets.getStorage<Tree>().get("trees.spruce");
    const anym::actions::ActionTarget woodTarget =
        anym::actions::treeWoodActionTarget(spruce, spruceTree, 9);
    CHECK(woodTarget.tree_wood);
    CHECK(woodTarget.tree != nullptr);
    EQUAL(woodTarget.species, std::string("trees.spruce"), "tree species");
    EQUAL(woodTarget.block_key, std::string("blocks.spruce_wood"),
          "tree wood block");
    CHECK(woodTarget.hasTag("wood"));
    CHECK(woodTarget.hasTag("tree_wood"));
    CHECK(woodTarget.hasTag("living_wood"));
    EQUAL(int(woodTarget.hardness), int(spruce.properties.hardness),
          "wood target keeps native hardness");
    test::expectThrows(
        [&] { anym::actions::treeWoodActionTarget(rock, spruceTree); },
        "tree adapter rejects non-living blocks");

    const ItemDefinition* pickaxe = requireItem(registry, "core:iron_pickaxe");
    const ItemDefinition* axe = requireItem(registry, "core:iron_axe");

    const auto rockMatches = registry.findCapabilities(rockTarget);
    EQUAL(rockMatches.size(), std::size_t(1), "one rock tool");
    CHECK(registry.findCapabilities(rockTarget, {}).empty());
    EQUAL(rockMatches[0].item->key, std::string("core:iron_pickaxe"),
          "pickaxe accepts rock");
    CHECK(rockMatches[0].capability != nullptr);
    CHECK(rockMatches[0].action != nullptr);
    EQUAL(rockMatches[0].action->id, std::string("core:mine"), "rock action");
    EQUAL(rockMatches[0].action->tier, 2, "pickaxe tier");
    EQUAL(rockMatches[0].action->work_rate, 1.2, "pickaxe work rate");

    const auto pickaxeOnWood =
        registry.findCapabilities(woodTarget, std::array{pickaxe});
    EQUAL(pickaxeOnWood.size(), std::size_t(0), "pickaxe rejects wood");
    const auto axeOnRock =
        registry.findCapabilities(rockTarget, std::array{axe});
    EQUAL(axeOnRock.size(), std::size_t(0), "axe rejects rock");

    const auto woodMatches =
        registry.findCapabilities(woodTarget, std::array{axe});
    EQUAL(woodMatches.size(), std::size_t(1), "axe accepts living wood");
    EQUAL(woodMatches[0].action->id, std::string("core:chop"), "wood action");
    EQUAL(woodMatches[0].action->tier, 2, "axe tier");

    const auto timberMatches =
        registry.findCapabilities(timberTarget, std::array{axe});
    EQUAL(timberMatches.size(), std::size_t(1), "axe accepts timber");
}

TEST(item_registry_recipes_food_and_station_use) {
    ItemRegistry registry;
    registry.loadFromManifest(ITEM_MANIFEST_PATH, ASSET_ROOT);
    requireNoErrors(registry);

    const ItemDefinition* campfire = requireItem(registry, "core:campfire");
    CHECK(campfire->placeable.has_value());
    CHECK(campfire->placeable->mode == PlacementMode::Snapped);
    CHECK(campfire->placeable->support.size() == 1);
    CHECK(campfire->placeable->support[0].kind == SupportKind::Floor);
    CHECK(campfire->placeable->thermal.has_value());
    CHECK(campfire->placeable->light.has_value());
    EQUAL(campfire->placeable->interaction_points.size(), std::size_t(1),
          "campfire use point count");
    EQUAL(campfire->placeable->interaction_points[0].id, std::string("use"),
          "campfire use point");

    const auto recipes = registry.recipesForStation(*campfire);
    EQUAL(recipes.size(), std::size_t(1), "one campfire recipe");
    const Recipe& recipe = *recipes[0];
    EQUAL(recipe.id, std::string("core:campfire.cooked_berries"), "recipe id");
    EQUAL(recipe.action, std::string("core:cook"), "recipe action");
    EQUAL(recipe.inputs.size(), std::size_t(1), "recipe inputs");
    EQUAL(recipe.inputs[0].item, std::string("core:raw_berries"),
          "recipe input");
    EQUAL(recipe.inputs[0].count, 3, "recipe input count");
    EQUAL(recipe.outputs.size(), std::size_t(1), "recipe outputs");
    EQUAL(recipe.outputs[0].item, std::string("core:cooked_berries"),
          "recipe output");
    EQUAL(recipe.outputs[0].count, 1, "recipe output count");
    EQUAL(recipe.work, 4.0, "recipe work");
    CHECK(hasTag(recipe.outputs[0].tags, "cooked"));

    const FoodDefinition* cooked = registry.food("core:cooked_berries");
    CHECK(cooked != nullptr);
    CHECK(hasTag(cooked->tags, "food"));
    CHECK(hasTag(cooked->tags, "cooked"));
    CHECK(cooked->nutrition > registry.food("core:raw_berries")->nutrition);
    CHECK(registry.food("core:iron_pickaxe") == nullptr);

    const InteractionPoint* use =
        registry.stationUsePoint(*campfire, "core:cook");
    CHECK(use != nullptr);
    EQUAL(use->id, std::string("use"), "station use point id");
    CHECK(use->radius > 0);

    const auto actions = registry.findActions("core:cook");
    CHECK(!actions.empty());
    CHECK(std::any_of(actions.begin(), actions.end(), [&](const auto* action) {
        return action->item == "core:campfire" &&
               action->source == CapabilityKind::Station;
    }));
    CHECK(registry.findRecipe(recipe.id) == &recipe);
    CHECK(registry.findRecipe("core:missing.recipe") == nullptr);
}

TEST(item_registry_rejects_invalid_definitions) {
    Scratch scratch("invalid");
    scratch.write("assets/data/items/good.lua", R"LUA(
local item = {
    api_version = 1,
    id = "core:good",
    name = "item.good.name",
    icon = "items.good",
    stack_size = 1
}
return item
)LUA");
    scratch.write("assets/data/items/bad_placement.lua", R"LUA(
local item = {
    api_version = 1, id = "core:bad_placement", name = "item.bad.name",
    placeable = {
        placement = "magnetic",
        bounds = { min = {0, 0, 0}, max = {1, 1, 1} }
    }
}
return item
)LUA");
    scratch.write("assets/data/items/oversized.lua", R"LUA(
local item = {
    api_version = 1, id = "core:oversized", name = "item.bad.name",
    placeable = {
        placement = "snapped",
        bounds = { min = {0, 0, 0}, max = {17, 1, 1} }
    }
}
return item
)LUA");
    scratch.write("assets/data/items/outside_collision.lua", R"LUA(
local item = {
    api_version = 1, id = "core:outside_collision", name = "item.bad.name",
    placeable = {
        placement = "snapped",
        bounds = { min = {0, 0, 0}, max = {1, 1, 1} },
        collision = { { name = "body", min = {-2, 0, 0}, max = {0.5, 1, 1} } }
    }
}
return item
)LUA");
    scratch.write("assets/data/items/bad_cell.lua", R"LUA(
local item = {
    api_version = 1, id = "core:bad_cell", name = "item.bad.name",
    placeable = {
        placement = "snapped",
        bounds = { min = {0, 0, 0}, max = {1, 1, 1} },
        full_cells = { {17, 0, 0} }
    }
}
return item
)LUA");
    scratch.write("assets/data/items/bad_model.lua", R"LUA(
local item = {
    api_version = 1, id = "core:bad_model", name = "item.bad.name",
    model = { path = "../escape.glb" }
}
return item
)LUA");
    scratch.write("assets/data/items/bad_rotation.lua", R"LUA(
local item = {
    api_version = 1, id = "core:bad_rotation", name = "item.bad.name",
    hand_transform = { position = {0, 0, 0}, rotation = {0, 0, 0, 0.5} }
}
return item
)LUA");
    scratch.write("assets/data/items/bad_recipe.lua", R"LUA(
local item = {
    api_version = 1, id = "core:bad_recipe", name = "item.bad.name",
    capabilities = {
        { kind = "station", action = "core:cook",
          recipes = { "core:bad_recipe.cook" }, use_point = "use" }
    },
    recipes = {
        { id = "core:bad_recipe.cook", action = "core:cook",
          inputs = { { item = "core:good", count = 1 } },
          outputs = { { item = "core:missing", count = 1 } } }
    }
}
return item
)LUA");
    scratch.write("assets/data/items/duplicate_points.lua", R"LUA(
local item = {
    api_version = 1, id = "core:duplicate_points", name = "item.bad.name",
    placeable = {
        placement = "snapped",
        bounds = { min = {0, 0, 0}, max = {1, 1, 1} },
        interaction_points = {
            { id = "use", position = {0, 0.5, 0} },
            { id = "use", position = {0, 0.6, 0} }
        }
    }
}
return item
)LUA");
    scratch.manifest(
        {"assets/data/items/good.lua", "assets/data/items/bad_placement.lua",
         "assets/data/items/oversized.lua",
         "assets/data/items/outside_collision.lua",
         "assets/data/items/bad_cell.lua", "assets/data/items/bad_model.lua",
         "assets/data/items/bad_rotation.lua",
         "assets/data/items/bad_recipe.lua",
         "assets/data/items/duplicate_points.lua"});

    ItemRegistry registry;
    scratch.load(registry);
    EQUAL(registry.items().size(), std::size_t(9), "every entry is retained");
    requireItem(registry, "core:good");
    CHECK(errorCount(registry) >= 8);
    CHECK(mentions(registry, "placement"));
    CHECK(mentions(registry, "16x16x16"));
    CHECK(mentions(registry, "outside bounds"));
    CHECK(mentions(registry, "full_cells"));
    CHECK(mentions(registry, "segments"));
    CHECK(mentions(registry, "normalized quaternion"));
    CHECK(mentions(registry, "unknown output item"));
    CHECK(mentions(registry, "duplicate id"));

    for (const char* key :
         {"core:bad_placement", "core:oversized", "core:outside_collision",
          "core:bad_cell", "core:bad_model", "core:bad_rotation",
          "core:bad_recipe", "core:duplicate_points"}) {
        const ItemDefinition* item = registry.find(key);
        CHECK(item != nullptr);
        CHECK(!item->valid);
        CHECK(!item->diagnostic.empty());
    }
    Block rock;
    rock.name = "blocks.limestone";
    rock.target_tags = {"rock"};
    CHECK(registry.findCapabilities(anym::actions::blockActionTarget(rock))
              .empty());
}

TEST(item_registry_preserves_saved_placeholders) {
    Scratch scratch("placeholders");
    scratch.write("assets/data/items/good.lua", R"LUA(
local item = {
    api_version = 1,
    id = "core:good",
    name = "item.good.name",
    capabilities = { { kind = "tool", action = "core:mine",
                       target_tags = { "rock" } } }
}
return item
)LUA");
    scratch.manifest({"assets/data/items/good.lua"});

    ItemRegistry registry;
    scratch.load(registry);
    const std::vector<std::string> saved = {"core:gone", "core:good"};
    registry.setSavedKeys(saved);

    const ItemDefinition* gone = registry.find("core:gone");
    CHECK(gone != nullptr);
    CHECK(!gone->valid);
    CHECK(gone->capabilities.empty());
    const ItemDefinition* good = requireItem(registry, "core:good");
    CHECK(!good->capabilities.empty());

    ItemRegistry keysFirst;
    keysFirst.setSavedKeys(saved);
    scratch.load(keysFirst);
    CHECK(keysFirst.find("core:gone") != nullptr);
    CHECK(!keysFirst.find("core:gone")->valid);
    requireItem(keysFirst, "core:good");

    Block rock;
    rock.name = "blocks.limestone";
    rock.target_tags = {"rock"};
    CHECK(registry.findCapabilities(anym::actions::blockActionTarget(rock))
              .size() == 1);
}

TEST(item_registry_shipped_manifest_has_item_scripts) {
    const Json manifest = FileIO::readJson(ITEM_MANIFEST_PATH);
    CHECK(manifest.contains("item_scripts"));
    CHECK(manifest["item_scripts"].is_array());
    const auto paths = manifest["item_scripts"].get<std::vector<std::string>>();
    CHECK(!paths.empty());
    CHECK(std::is_sorted(paths.begin(), paths.end()));
}
