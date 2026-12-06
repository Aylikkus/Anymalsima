#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "actions/action_target.hpp"
#include "flora_assets.hpp"
#include "items/carry.hpp"
#include "items/item_registry.hpp"
#include "items/item_store.hpp"
#include "render/model_cache.hpp"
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
        write(relative, text.data(), text.size());
    }

    void write(std::string_view relative, const void* data,
               std::size_t size) const {
        const std::filesystem::path path = root / relative;
        std::filesystem::create_directories(path.parent_path());
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(static_cast<const char*>(data), std::streamsize(size));
        CHECK(output.good());
    }

    void writeText(std::string_view relative, std::string_view text) const {
        write(relative, text);
    }

    void manifest(const std::vector<std::string>& scripts,
                  const std::vector<std::string>& definitions = {}) const {
        Json json = Json::object();
        json["item_definitions"] = definitions;
        json["item_scripts"] = scripts;
        FileIO::writeJson((root / "assets/definitions.json").string(), json);
    }

    void load(ItemRegistry& registry) const {
        registry.loadFromManifest(root / "assets/definitions.json", root);
    }

    std::filesystem::path root;
};

void require(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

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

bool hasSupport(const PlaceableDefinition& placeable, SupportKind kind) {
    return std::any_of(placeable.support.begin(), placeable.support.end(),
                       [&](const SupportRequirement& requirement) {
                           return requirement.kind == kind;
                       });
}

void writeMarkerOnlyModel(const Scratch& scratch) {
    constexpr float positions[] = {
        -1, -1, -1, 1, -1, -1, 1, 1, -1, -1, 1, -1,
        -1, -1, 1,  1, -1, 1,  1, 1, 1,  -1, 1, 1,
    };
    constexpr std::uint16_t indices[] = {
        1, 2, 6, 1, 6, 5, 0, 4, 7, 0, 7, 3, 7, 6, 2, 7, 2, 3,
        0, 1, 5, 0, 5, 4, 4, 5, 6, 4, 6, 7, 3, 2, 1, 3, 1, 0,
    };
    std::vector<std::uint8_t> binary;
    const auto append = [&](const void* data, std::size_t size) {
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        binary.insert(binary.end(), bytes, bytes + size);
    };
    append(positions, sizeof(positions));
    append(indices, sizeof(indices));
    scratch.write("assets/models/items/marker_only.bin", binary.data(),
                  binary.size());

    Json gltf;
    gltf["asset"] = {{"version", "2.0"}};
    gltf["scene"] = 0;
    gltf["scenes"] = Json::array({Json{{"nodes", Json::array({0, 1})}}});
    gltf["nodes"] =
        Json::array({Json{{"name", "Visual"},
                          {"mesh", 0},
                          {"scale", Json::array({0.5, 0.5, 0.5})}},
                     Json{{"name", "COLLIDER_BOUNDS"},
                          {"mesh", 0},
                          {"translation", Json::array({0.0, 0.35, 0.0})},
                          {"scale", Json::array({0.6, 0.7, 0.8})}}});
    gltf["meshes"] = Json::array({Json{
        {"primitives", Json::array({Json{{"attributes", Json{{"POSITION", 0}}},
                                         {"indices", 1},
                                         {"mode", 4}}})}}});
    gltf["accessors"] = Json::array({Json{{"bufferView", 0},
                                          {"componentType", 5126},
                                          {"count", 8},
                                          {"type", "VEC3"},
                                          {"min", Json::array({-1, -1, -1})},
                                          {"max", Json::array({1, 1, 1})}},
                                     Json{{"bufferView", 1},
                                          {"componentType", 5123},
                                          {"count", 36},
                                          {"type", "SCALAR"}}});
    gltf["bufferViews"] = Json::array({Json{{"buffer", 0},
                                            {"byteOffset", 0},
                                            {"byteLength", sizeof(positions)},
                                            {"target", 34962}},
                                       Json{{"buffer", 0},
                                            {"byteOffset", sizeof(positions)},
                                            {"byteLength", sizeof(indices)},
                                            {"target", 34963}}});
    gltf["buffers"] = Json::array(
        {Json{{"uri", "marker_only.bin"}, {"byteLength", binary.size()}}});
    scratch.writeText("assets/models/items/marker_only.gltf", gltf.dump());
}

constexpr std::string_view kMinimalLua = R"LUA(
local item = {
    api_version = 1,
    id = "core:minimal",
    name = "item.minimal.name",
    mass_kg = 1.0,
    carry_mode = "inventory",
    model = { path = "models/items/book.glb" },
    placeable = { placement = "free", collision = "model" }
}
return item
)LUA";

}  // namespace

TEST(item_registry_core_content_loads) {
    ItemRegistry registry;
    registry.loadFromManifest(ITEM_MANIFEST_PATH, ASSET_ROOT);
    requireNoErrors(registry);

    for (const char* key :
         {"core:iron_pickaxe", "core:iron_axe", "core:campfire", "core:table",
          "core:wall_lamp", "core:ceiling_light", "core:book",
          "core:raw_berries", "core:cooked_berries", "core:workbench",
          "core:campfire_kit", "core:firewood_stack", "core:wood_log",
          "core:stone", "core:iron_ingot"})
        requireItem(registry, key);

    const ItemDefinition* pickaxe = requireItem(registry, "core:iron_pickaxe");
    CHECK(pickaxe->stack_size == 1);
    CHECK(pickaxe->icon.empty());
    CHECK(pickaxe->model.has_value());
    EQUAL(pickaxe->model->path, std::string("models/items/iron_pickaxe.glb"),
          "pickaxe model");
    CHECK(pickaxe->hand_transform.has_value());
    EQUAL(pickaxe->mass_kg, 1.2, "pickaxe mass");
    CHECK(pickaxe->carry_mode == CarryMode::Inventory);
    CHECK(!pickaxe->construction.has_value());
    CHECK(pickaxe->equipment.has_value());
    CHECK(pickaxe->placeable.has_value());
    CHECK(pickaxe->placeable->model_collision);
    CHECK(!pickaxe->placeable->bounds.has_value());

    const ItemDefinition* axe = requireItem(registry, "core:iron_axe");
    EQUAL(axe->model->path, std::string("models/items/iron_axe.glb"),
          "axe model");
    CHECK(!axe->construction.has_value());

    const ItemDefinition* table = requireItem(registry, "core:table");
    CHECK(table->placeable.has_value());
    CHECK(table->placeable->mode == PlacementMode::Snapped);
    CHECK(table->placeable->model_collision);
    CHECK(hasSupport(*table->placeable, SupportKind::Floor));
    CHECK(!table->placeable->bounds.has_value());
    EQUAL(table->mass_kg, 18.0, "table mass");
    CHECK(table->carry_mode == CarryMode::TwoHanded);
    CHECK(table->construction.has_value());
    CHECK(table->construction->footprint.has_value());
    CHECK(!table->construction->stages.empty());
    CHECK(!table->construction->salvage.empty());

    const ItemDefinition* lamp = requireItem(registry, "core:wall_lamp");
    CHECK(lamp->placeable.has_value());
    CHECK(lamp->placeable->mode == PlacementMode::Free);
    CHECK(lamp->placeable->support.size() == 1);
    CHECK(lamp->placeable->support[0].kind == SupportKind::Wall);
    CHECK(lamp->placeable->light.has_value());

    const ItemDefinition* ceiling = requireItem(registry, "core:ceiling_light");
    CHECK(ceiling->placeable.has_value());
    CHECK(hasSupport(*ceiling->placeable, SupportKind::Ceiling));
    CHECK(ceiling->placeable->light.has_value());
    EQUAL(ceiling->model->path, std::string("models/items/ceiling_light.glb"),
          "ceiling light has its own model");

    const ItemDefinition* workbench = requireItem(registry, "core:workbench");
    CHECK(workbench->placeable.has_value());
    CHECK(workbench->placeable->mode == PlacementMode::Snapped);
    CHECK(workbench->placeable->model_collision);
    CHECK(hasSupport(*workbench->placeable, SupportKind::Floor));
    CHECK(workbench->carry_mode == CarryMode::TwoHanded);
    CHECK(workbench->construction.has_value());
    CHECK(workbench->construction->footprint.has_value());
    CHECK(!workbench->construction->materials.empty());
    CHECK(!workbench->construction->stages.empty());
    CHECK(!workbench->construction->salvage.empty());
    CHECK(workbench->mass_kg > 100.0);

    const ItemDefinition* kit = requireItem(registry, "core:campfire_kit");
    CHECK(kit->composite.has_value());
    CHECK(kit->composite->group == "core:campfire_kit_group");
    CHECK(kit->composite->parts.size() == 2);
    CHECK(kit->composite->parts[0].anchor);
    CHECK(kit->composite->parts[0].item == "core:campfire_kit");
    CHECK(kit->composite->parts[1].item == "core:firewood_stack");
    CHECK(kit->composite->parts[1].offset.x == 1.0);
    CHECK(kit->composite->parts[1].required);
    CHECK(kit->composite->capabilities.size() == 1);
    CHECK(kit->composite->capabilities[0].kind == CapabilityKind::Station);
    CHECK(kit->composite->capabilities[0].required_parts ==
          std::vector<std::string>{"fuel"});
    requireItem(registry, "core:firewood_stack");

    for (const char* key : {"core:wood_log", "core:stone", "core:iron_ingot"}) {
        const ItemDefinition* material = requireItem(registry, key);
        CHECK(material->carry_mode == CarryMode::Inventory);
        CHECK(material->stack_size > 1);
        CHECK(material->mass_kg > 0);
        CHECK(material->model.has_value());
        CHECK(material->placeable.has_value());
        CHECK(hasTag(material->tags, "material"));
    }

    const ItemDefinition* book = requireItem(registry, "core:book");
    CHECK(book->placeable.has_value());
    CHECK(book->placeable->mode == PlacementMode::Free);
    CHECK(book->placeable->unsupported == UnsupportedBehavior::Drop);
    CHECK(book->placeable->support.size() == 1);
    CHECK(book->placeable->support[0].kind == SupportKind::Floor);
    CHECK(book->placeable->model_collision);

    const ItemDefinition* raw = requireItem(registry, "core:raw_berries");
    CHECK(!raw->icon.empty());
    EQUAL(raw->mass_kg, 0.01, "berry mass");
    CHECK(raw->carry_mode == CarryMode::Inventory);
    const ItemDefinition* cooked = requireItem(registry, "core:cooked_berries");
    EQUAL(cooked->icon, std::string("textures/items/cooked_berries.png"),
          "cooked berries explicit PNG path");

    for (const ItemDefinition& item : registry.items()) {
        CHECK(item.placeable.has_value());
        CHECK(item.model.has_value());
        CHECK(item.mass_kg > 0);
    }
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

    const auto unresolved =
        anym::actions::livingWoodActionTarget(spruce, nullptr, 11);
    CHECK(unresolved.tree_wood);
    CHECK(unresolved.tree == nullptr);
    EQUAL(unresolved.key, spruce.name, "unresolved wood keeps the block key");
    CHECK(unresolved.species.empty());
    CHECK(unresolved.hasTag("tree_wood"));
    EQUAL(unresolved.revision, uint64_t(11), "unresolved wood revision");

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
    scratch.write("assets/data/items/good.lua", kMinimalLua);
    scratch.write("assets/data/items/missing_model.lua", R"LUA(
local item = {
    api_version = 1, id = "core:missing_model", name = "item.bad.name",
    mass_kg = 1.0, carry_mode = "inventory",
    placeable = { placement = "free", collision = "model" }
}
return item
)LUA");
    scratch.write("assets/data/items/missing_placeable.lua", R"LUA(
local item = {
    api_version = 1, id = "core:missing_placeable", name = "item.bad.name",
    mass_kg = 1.0, carry_mode = "inventory",
    model = { path = "models/items/book.glb" }
}
return item
)LUA");
    scratch.write("assets/data/items/missing_mass.lua", R"LUA(
local item = {
    api_version = 1, id = "core:missing_mass", name = "item.bad.name",
    carry_mode = "inventory",
    model = { path = "models/items/book.glb" },
    placeable = { placement = "free", collision = "model" }
}
return item
)LUA");
    scratch.write("assets/data/items/zero_mass.lua", R"LUA(
local item = {
    api_version = 1, id = "core:zero_mass", name = "item.bad.name",
    mass_kg = 0, carry_mode = "inventory",
    model = { path = "models/items/book.glb" },
    placeable = { placement = "free", collision = "model" }
}
return item
)LUA");
    scratch.write("assets/data/items/missing_carry.lua", R"LUA(
local item = {
    api_version = 1, id = "core:missing_carry", name = "item.bad.name",
    mass_kg = 1.0,
    model = { path = "models/items/book.glb" },
    placeable = { placement = "free", collision = "model" }
}
return item
)LUA");
    scratch.write("assets/data/items/empty_collision.lua", R"LUA(
local item = {
    api_version = 1, id = "core:empty_collision", name = "item.bad.name",
    mass_kg = 1.0, carry_mode = "inventory",
    model = { path = "models/items/book.glb" },
    placeable = { placement = "free", collision = {} }
}
return item
)LUA");
    scratch.write("assets/data/items/bad_placement.lua", R"LUA(
local item = {
    api_version = 1, id = "core:bad_placement", name = "item.bad.name",
    mass_kg = 1.0, carry_mode = "inventory",
    model = { path = "models/items/book.glb" },
    placeable = { placement = "magnetic", collision = "model" }
}
return item
)LUA");
    scratch.write("assets/data/items/oversized.lua", R"LUA(
local item = {
    api_version = 1, id = "core:oversized", name = "item.bad.name",
    mass_kg = 1.0, carry_mode = "inventory",
    model = { path = "models/items/book.glb" },
    placeable = {
        placement = "snapped", collision = "model",
        bounds = { min = { 0, 0, 0 }, max = { 17, 1, 1 } }
    }
}
return item
)LUA");
    scratch.write("assets/data/items/regular_oversized.lua", R"LUA(
local item = {
    api_version = 1, id = "core:regular_oversized", name = "item.good.name",
    mass_kg = 10.0, carry_mode = "two_handed",
    model = { path = "models/items/book.glb" },
    placeable = {
        placement = "snapped", collision = "model",
        bounds = { min = { 0, 0, 0 }, max = { 2, 1, 1 } }
    }
}
return item
)LUA");
    scratch.write("assets/data/items/buildable.lua", R"LUA(
local item = {
    api_version = 1, id = "core:buildable", name = "item.good.name",
    mass_kg = 10.0, carry_mode = "two_handed",
    model = { path = "models/items/book.glb" },
    placeable = {
        placement = "snapped", collision = "model",
        bounds = { min = { 0, 0, 0 }, max = { 2, 1, 2 } }
    },
    construction = {
        footprint = { x = 2, z = 2 },
        materials = { { tags = { "wood" }, count = 2 } },
        stages = { { work = 1.0 } },
        salvage = { { tags = { "wood" }, count = 1 } }
    }
}
return item
)LUA");
    scratch.write("assets/data/items/bad_support.lua", R"LUA(
local item = {
    api_version = 1, id = "core:bad_support", name = "item.bad.name",
    mass_kg = 1.0, carry_mode = "inventory",
    model = { path = "models/items/book.glb" },
    placeable = {
        placement = "free", collision = "model",
        support = { "wall_mount" }
    }
}
return item
)LUA");
    scratch.write("assets/data/items/bad_equipment.lua", R"LUA(
local item = {
    api_version = 1, id = "core:bad_equipment", name = "item.bad.name",
    mass_kg = 1.0, carry_mode = "inventory",
    model = { path = "models/items/book.glb" },
    placeable = { placement = "free", collision = "model" },
    equipment = {
        slots = { "tail" },
        body_layouts = { "humanoid" }
    }
}
return item
)LUA");
    scratch.write("assets/data/items/bad_icon.lua", R"LUA(
local item = {
    api_version = 1, id = "core:bad_icon", name = "item.bad.name",
    icon = "../escape.png", mass_kg = 1.0, carry_mode = "inventory",
    model = { path = "models/items/book.glb" },
    placeable = { placement = "free", collision = "model" }
}
return item
)LUA");
    scratch.write("assets/data/items/duplicate_points.lua", R"LUA(
local item = {
    api_version = 1, id = "core:duplicate_points", name = "item.bad.name",
    mass_kg = 1.0, carry_mode = "inventory",
    model = { path = "models/items/book.glb" },
    placeable = {
        placement = "snapped", collision = "model",
        interaction_points = {
            { id = "use", position = { 0, 0.5, 0 } },
            { id = "use", position = { 0, 0.6, 0 } }
        }
    }
}
return item
)LUA");
    scratch.write("assets/data/items/bad_recipe.lua", R"LUA(
local item = {
    api_version = 1, id = "core:bad_recipe", name = "item.bad.name",
    mass_kg = 1.0, carry_mode = "inventory",
    model = { path = "models/items/book.glb" },
    placeable = { placement = "free", collision = "model" },
    capabilities = {
        { kind = "station", action = "core:cook",
          recipes = { "core:bad_recipe.cook" }, use_point = "use" }
    },
    recipes = {
        { id = "core:bad_recipe.cook", action = "core:cook",
          inputs = { { item = "core:minimal", count = 1 } },
          outputs = { { item = "core:missing", count = 1 } } }
    }
}
return item
)LUA");
    scratch.manifest(
        {"assets/data/items/good.lua", "assets/data/items/missing_model.lua",
         "assets/data/items/missing_placeable.lua",
         "assets/data/items/missing_mass.lua",
         "assets/data/items/zero_mass.lua",
         "assets/data/items/missing_carry.lua",
         "assets/data/items/empty_collision.lua",
         "assets/data/items/bad_placement.lua",
         "assets/data/items/oversized.lua",
         "assets/data/items/regular_oversized.lua",
         "assets/data/items/buildable.lua", "assets/data/items/bad_support.lua",
         "assets/data/items/bad_equipment.lua",
         "assets/data/items/bad_icon.lua",
         "assets/data/items/duplicate_points.lua",
         "assets/data/items/bad_recipe.lua"});

    ItemRegistry registry;
    scratch.load(registry);
    EQUAL(registry.items().size(), std::size_t(16), "every entry is retained");
    requireItem(registry, "core:minimal");
    requireItem(registry, "core:buildable");
    const ItemDefinition* regular =
        requireItem(registry, "core:regular_oversized");
    CHECK(!regular->construction.has_value());
    CHECK(errorCount(registry) >= 12);
    CHECK(mentions(registry, "model"));
    CHECK(mentions(registry, "placeable"));
    CHECK(mentions(registry, "mass_kg"));
    CHECK(mentions(registry, "positive"));
    CHECK(mentions(registry, "carry_mode"));
    CHECK(mentions(registry, "collision"));
    CHECK(mentions(registry, "placement"));
    CHECK(mentions(registry, "16x16x16"));
    CHECK(mentions(registry, "wall_mount"));
    CHECK(mentions(registry, "anatomy layout"));
    CHECK(mentions(registry, "icon"));
    CHECK(mentions(registry, "duplicate id"));
    CHECK(mentions(registry, "unknown output item"));

    for (const char* key :
         {"core:missing_model", "core:missing_placeable", "core:missing_mass",
          "core:zero_mass", "core:missing_carry", "core:empty_collision",
          "core:bad_placement", "core:oversized", "core:bad_support",
          "core:bad_equipment", "core:bad_icon", "core:duplicate_points",
          "core:bad_recipe"}) {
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

TEST(item_registry_json_matches_lua_definition) {
    Scratch scratch("json_equivalence");
    scratch.write("assets/data/items/twin.item.json", R"JSON(
{
    "api_version": 1,
    "id": "core:json_twin",
    "name": "item.json_twin.name",
    "mass_kg": 2.5,
    "carry_mode": "two_handed",
    "tags": ["furniture", "heavy"],
    "model": { "path": "models/items/book.glb" },
    "equipment": { "slots": ["hand_left", "hand_right"],
                   "body_layouts": ["humanoid"] },
    "placeable": {
        "placement": "snapped",
        "bounds": { "min": [0, 0, 0], "max": [2, 1, 1] },
        "collision": "model",
        "support": ["floor"],
        "unsupported": "break"
    },
    "construction": {
        "footprint": { "x": 2, "z": 1 },
        "materials": [{ "tags": ["wood"], "count": 4 }],
        "stages": [{ "work": 2.0, "skill": "carpentry" }],
        "salvage": [{ "tags": ["wood"], "count": 2 }]
    }
}
)JSON");
    scratch.write("assets/data/items/twin.lua", R"LUA(
local item = {
    api_version = 1,
    id = "core:lua_twin",
    name = "item.lua_twin.name",
    mass_kg = 2.5,
    carry_mode = "two_handed",
    tags = { "furniture", "heavy" },
    model = { path = "models/items/book.glb" },
    equipment = { slots = { "hand_left", "hand_right" },
                  body_layouts = { "humanoid" } },
    placeable = {
        placement = "snapped",
        bounds = { min = {0, 0, 0}, max = {2, 1, 1} },
        collision = "model",
        support = { "floor" },
        unsupported = "break"
    },
    construction = {
        footprint = { x = 2, z = 1 },
        materials = { { tags = { "wood" }, count = 4 } },
        stages = { { work = 2.0, skill = "carpentry" } },
        salvage = { { tags = { "wood" }, count = 2 } }
    }
}
return item
)LUA");
    scratch.manifest({"assets/data/items/twin.lua"},
                     {"assets/data/items/twin.item.json"});

    ItemRegistry registry;
    scratch.load(registry);
    requireNoErrors(registry);
    const ItemDefinition* json = requireItem(registry, "core:json_twin");
    const ItemDefinition* lua = requireItem(registry, "core:lua_twin");
    EQUAL(json->mass_kg, lua->mass_kg, "json/lua mass");
    CHECK(json->carry_mode == lua->carry_mode);
    EQUAL(json->stack_size, lua->stack_size, "json/lua stack");
    EQUAL(json->model->path, lua->model->path, "json/lua model");
    CHECK(json->equipment.has_value() && lua->equipment.has_value());
    CHECK(json->equipment->slots == lua->equipment->slots);
    CHECK(json->placeable.has_value() && lua->placeable.has_value());
    CHECK(json->placeable->bounds.has_value());
    CHECK(lua->placeable->bounds.has_value());
    EQUAL(json->placeable->bounds->extentX(), lua->placeable->bounds->extentX(),
          "json/lua bounds");
    CHECK(json->construction.has_value() && lua->construction.has_value());
    EQUAL(json->construction->stages.size(), lua->construction->stages.size(),
          "json/lua construction stages");

    // Static JSON never starts Luau and exposes no callbacks.
    const anym::scripting::ScriptEntry* jsonEntry =
        registry.scripts().find("core:json_twin");
    CHECK(jsonEntry != nullptr);
    CHECK(jsonEntry->definition.callbacks.empty());
    CHECK(jsonEntry->definition.behaviorPath.empty());
}

TEST(item_registry_json_linked_behavior_only) {
    Scratch scratch("json_behavior");
    scratch.write("assets/data/items/behavior.lua", R"LUA(
return {
    api_version = 1,
    ui = { title = "item.behaved.name" },
    on_interact = function(context) return { title = context } end
}
)LUA");
    scratch.write("assets/data/items/behaved.item.json", R"JSON(
{
    "api_version": 1,
    "id": "core:behaved",
    "name": "item.behaved.name",
    "mass_kg": 1.0,
    "carry_mode": "inventory",
    "model": { "path": "models/items/book.glb" },
    "placeable": { "placement": "free", "collision": "model" },
    "script": "behavior.lua"
}
)JSON");
    scratch.manifest({}, {"assets/data/items/behaved.item.json"});

    ItemRegistry registry;
    scratch.load(registry);
    requireNoErrors(registry);
    requireItem(registry, "core:behaved");
    const anym::scripting::ScriptEntry* entry =
        registry.scripts().find("core:behaved");
    CHECK(entry != nullptr);
    CHECK(entry->definition.callbacks.contains("on_interact"));
    CHECK(entry->definition.behaviorPath == "assets/data/items/behavior.lua");
    CHECK(entry->definition.value.find("ui") != nullptr);

    // A behavior script may not own declarative fields.
    Scratch redefines("json_redefine");
    redefines.write("assets/data/items/behavior.lua", R"LUA(
return { api_version = 1, id = "core:other" }
)LUA");
    redefines.write("assets/data/items/item.item.json", R"JSON(
{
    "api_version": 1,
    "id": "core:redefine",
    "name": "item.redefine.name",
    "mass_kg": 1.0,
    "carry_mode": "inventory",
    "model": { "path": "models/items/book.glb" },
    "placeable": { "placement": "free", "collision": "model" },
    "script": "behavior.lua"
}
)JSON");
    redefines.manifest({}, {"assets/data/items/item.item.json"});
    ItemRegistry bad;
    redefines.load(bad);
    CHECK(bad.find("core:redefine") == nullptr);
    CHECK(mentions(bad, "may not declare 'id'"));

    // Duplicate fields between JSON and behavior are rejected, not merged.
    Scratch duplicate("json_duplicate");
    duplicate.write("assets/data/items/behavior.lua", R"LUA(
return { api_version = 1, ui = { title = "from script" } }
)LUA");
    duplicate.write("assets/data/items/item.item.json", R"JSON(
{
    "api_version": 1,
    "id": "core:duplicate_field",
    "name": "item.duplicate.name",
    "mass_kg": 1.0,
    "carry_mode": "inventory",
    "model": { "path": "models/items/book.glb" },
    "placeable": { "placement": "free", "collision": "model" },
    "ui": { "title": "from json" },
    "script": "behavior.lua"
}
)JSON");
    duplicate.manifest({}, {"assets/data/items/item.item.json"});
    ItemRegistry duplicated;
    duplicate.load(duplicated);
    CHECK(duplicated.find("core:duplicate_field") == nullptr);
    CHECK(mentions(duplicated, "declared by both"));

    // Escaping behavior links fail before any file is opened.
    Scratch escape("json_escape");
    escape.write("outside.lua", R"LUA(return { api_version = 1 })LUA");
    escape.write("assets/data/items/item.item.json", R"JSON(
{
    "api_version": 1,
    "id": "core:escape",
    "name": "item.escape.name",
    "mass_kg": 1.0,
    "carry_mode": "inventory",
    "model": { "path": "models/items/book.glb" },
    "placeable": { "placement": "free", "collision": "model" },
    "script": "../../outside.lua"
}
)JSON");
    escape.manifest({}, {"assets/data/items/item.item.json"});
    ItemRegistry escaped;
    escape.load(escaped);
    CHECK(escaped.find("core:escape") == nullptr);
    CHECK(mentions(escaped, "segments"));

    // A linked behavior script cannot also run as a complete definition.
    Scratch listed("json_listed");
    listed.write("assets/data/items/behavior.lua", R"LUA(
return { api_version = 1, on_interact = function() end }
)LUA");
    listed.write("assets/data/items/item.item.json", R"JSON(
{
    "api_version": 1,
    "id": "core:listed",
    "name": "item.listed.name",
    "mass_kg": 1.0,
    "carry_mode": "inventory",
    "model": { "path": "models/items/book.glb" },
    "placeable": { "placement": "free", "collision": "model" },
    "script": "behavior.lua"
}
)JSON");
    listed.manifest({"assets/data/items/behavior.lua"},
                    {"assets/data/items/item.item.json"});
    ItemRegistry listedRegistry;
    listed.load(listedRegistry);
    requireItem(listedRegistry, "core:listed");
    CHECK(errorCount(listedRegistry) >= 1);
    CHECK(mentions(listedRegistry, "must not also be listed"));
}

TEST(item_registry_json_arrays_and_saved_keys) {
    Scratch scratch("json_array");
    scratch.write("assets/data/items/many.item.json", R"JSON(
[
  {
    "api_version": 1, "id": "core:first", "name": "item.first.name",
    "mass_kg": 1.0, "carry_mode": "inventory",
    "model": { "path": "models/items/book.glb" },
    "placeable": { "placement": "free", "collision": "model" }
  },
  {
    "api_version": 1, "id": "core:second", "name": "item.second.name",
    "mass_kg": 1.0, "carry_mode": "inventory",
    "model": { "path": "models/items/book.glb" },
    "placeable": { "placement": "free", "collision": "model" }
  }
]
)JSON");
    scratch.manifest({}, {"assets/data/items/many.item.json"});
    ItemRegistry registry;
    const std::vector<std::string> saved = {"core:first", "core:second",
                                            "core:gone"};
    registry.setSavedKeys(saved);
    scratch.load(registry);
    requireNoErrors(registry);
    requireItem(registry, "core:first");
    requireItem(registry, "core:second");
    const ItemDefinition* gone = registry.find("core:gone");
    CHECK(gone != nullptr);
    CHECK(!gone->valid);
    CHECK(gone->placeable == std::nullopt);
}

TEST(item_registry_bounds_optional_and_construction_opt_in) {
    Scratch scratch("bounds");
    scratch.write("assets/data/items/deferred.lua", R"LUA(
local item = {
    api_version = 1, id = "core:deferred", name = "item.deferred.name",
    mass_kg = 1.0, carry_mode = "inventory",
    model = { path = "models/items/book.glb" },
    placeable = { placement = "free", collision = "model" }
}
return item
)LUA");
    scratch.write("assets/data/items/buildable.item.json", R"JSON(
{
    "api_version": 1,
    "id": "core:buildable_json",
    "name": "item.buildable.name",
    "mass_kg": 40.0,
    "carry_mode": "two_handed",
    "model": { "path": "models/items/table.glb" },
    "placeable": {
        "placement": "snapped",
        "bounds": { "min": [-0.75, 0, -0.75], "max": [0.75, 0.9, 0.75] },
        "collision": "model",
        "support": ["floor"]
    },
    "construction": {
        "footprint": { "x": 1.5, "z": 1.5 },
        "materials": [{ "tags": ["wood"], "count": 4 }],
        "stages": [{ "work": 4.0 }],
        "salvage": [{ "tags": ["wood"], "count": 2 }]
    }
}
)JSON");
    scratch.write("assets/data/items/regular.item.json", R"JSON(
{
    "api_version": 1,
    "id": "core:regular_json",
    "name": "item.regular.name",
    "mass_kg": 40.0,
    "carry_mode": "two_handed",
    "model": { "path": "models/items/table.glb" },
    "placeable": {
        "placement": "snapped",
        "bounds": { "min": [-0.75, 0, -0.75], "max": [0.75, 0.9, 0.75] },
        "collision": "model",
        "support": ["floor"]
    }
}
)JSON");
    scratch.manifest({"assets/data/items/deferred.lua"},
                     {"assets/data/items/buildable.item.json",
                      "assets/data/items/regular.item.json"});

    ItemRegistry registry;
    scratch.load(registry);
    requireNoErrors(registry);
    const ItemDefinition* deferred = requireItem(registry, "core:deferred");
    CHECK(!deferred->placeable->bounds.has_value());
    CHECK(deferred->icon.empty());
    const ItemDefinition* buildable =
        requireItem(registry, "core:buildable_json");
    CHECK(buildable->placeable->bounds.has_value());
    EQUAL(buildable->placeable->bounds->extentX(), 1.5, "explicit bounds");
    CHECK(buildable->carry_mode == CarryMode::TwoHanded);
    CHECK(buildable->construction.has_value());
    const ItemDefinition* regular = requireItem(registry, "core:regular_json");
    CHECK(regular->placeable->bounds.has_value());
    CHECK(!regular->construction.has_value());
}

TEST(item_registry_manual_collision_support_roles) {
    Scratch scratch("manual_collision");
    scratch.write("assets/data/items/manual.lua", R"LUA(
local item = {
    api_version = 1,
    id = "core:manual_support",
    name = "item.manual_support.name",
    mass_kg = 1.0,
    carry_mode = "inventory",
    model = { path = "models/items/book.glb" },
    placeable = {
        placement = "snapped",
        bounds = { min = { 0, 0, 0 }, max = { 1, 1, 1 } },
        collision = {
            { name = "top", min = { 0, 0.8, 0 }, max = { 1, 1, 1 },
              support = "floor" },
            { name = "side", min = { 0, 0, 0 }, max = { 0.2, 1, 1 },
              support = "wall" }
        },
        support = { "floor" }
    }
}
return item
)LUA");
    scratch.manifest({"assets/data/items/manual.lua"});

    ItemRegistry registry;
    scratch.load(registry);
    requireNoErrors(registry);
    const ItemDefinition* item = requireItem(registry, "core:manual_support");
    CHECK(item->placeable.has_value());
    CHECK(!item->placeable->model_collision);
    EQUAL(item->placeable->collision.size(), std::size_t(2),
          "manual collision parts");
    CHECK(item->placeable->collision[0].support == SupportRole::Floor);
    CHECK(item->placeable->collision[1].support == SupportRole::Wall);
    CHECK(item->placeable->bounds.has_value());
    CHECK(hasSupport(*item->placeable, SupportKind::Floor));
}

TEST(item_registry_carry_and_equipment_profiles) {
    ItemRegistry registry;
    registry.loadFromManifest(ITEM_MANIFEST_PATH, ASSET_ROOT);
    requireNoErrors(registry);

    const ItemDefinition* berries = requireItem(registry, "core:raw_berries");
    CHECK(berries->carry_mode == CarryMode::Inventory);
    CHECK(berries->mass_kg > 0);
    CHECK(berries->stack_size > 1);

    const ItemDefinition* table = requireItem(registry, "core:table");
    CHECK(table->carry_mode == CarryMode::TwoHanded);
    CHECK(table->mass_kg > berries->mass_kg);
    CHECK(table->construction.has_value());
    CHECK(table->construction->footprint.has_value());

    const ItemDefinition* pickaxe = requireItem(registry, "core:iron_pickaxe");
    CHECK(pickaxe->equipment.has_value());
    CHECK(pickaxe->equipment->slots.size() == 2);
    CHECK(std::find(pickaxe->equipment->slots.begin(),
                    pickaxe->equipment->slots.end(),
                    "hand_right") != pickaxe->equipment->slots.end());
    CHECK(std::find(pickaxe->equipment->body_layouts.begin(),
                    pickaxe->equipment->body_layouts.end(),
                    "humanoid") != pickaxe->equipment->body_layouts.end());
}

TEST(item_registry_preserves_saved_placeholders) {
    Scratch scratch("placeholders");
    scratch.write("assets/data/items/good.lua", R"LUA(
local item = {
    api_version = 1,
    id = "core:good",
    name = "item.good.name",
    mass_kg = 1.0,
    carry_mode = "inventory",
    model = { path = "models/items/book.glb" },
    placeable = { placement = "free", collision = "model" },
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

TEST(item_registry_resolves_shipped_models) {
    ItemRegistry registry;
    registry.loadFromManifest(ITEM_MANIFEST_PATH, ASSET_ROOT);
    anym::render::ModelCache cache;
    registry.resolveModels(cache, ASSET_ROOT);
    requireNoErrors(registry);

    for (const ItemDefinition& item : registry.items()) {
        CHECK(item.valid);
        CHECK(item.placeable.has_value());
        CHECK(item.placeable->bounds.has_value());
        const anym::render::ModelAsset* model = registry.model(item.key);
        CHECK(model != nullptr);
        if (model == nullptr) continue;
        CHECK(model->bounds_marker.has_value() ||
              (item.placeable->bounds.has_value() &&
               !item.placeable->model_collision));
        if (item.placeable->model_collision) {
            CHECK(!item.placeable->collision.empty());
            for (const CollisionPart& part : item.placeable->collision)
                CHECK(!part.hull.empty() ||
                      part.shape == CollisionShapeKind::Box);
        } else {
            CHECK(!item.placeable->collision.empty());
        }
        // Every shipped construction blueprint can be satisfied by shipped
        // item definitions, so the sample content is actually buildable.
        if (!item.construction) continue;
        for (const RecipePart& part : item.construction->materials) {
            if (part.item.empty())
                CHECK(registry.findFirstWithTags(part.tags) != nullptr);
            else
                CHECK(registry.find(part.item) != nullptr);
        }
    }

    const ItemDefinition* table = requireItem(registry, "core:table");
    require(table->placeable->bounds.has_value(), "table bounds");
    const auto& tableCollision = table->placeable->collision;
    CHECK(!tableCollision.empty());
    bool foundFloor = false;
    for (const CollisionPart& part : tableCollision) {
        if (part.support != SupportRole::Floor) continue;
        for (const SupportSurface& surface : part.support_surfaces) {
            if (surface.role != SupportRole::Floor) continue;
            foundFloor = true;
            CHECK(surface.normal.y > 0.95);
        }
    }
    CHECK(foundFloor);
}

TEST(item_registry_shipped_workbench_requires_construction_and_strength) {
    ItemRegistry registry;
    registry.loadFromManifest(ITEM_MANIFEST_PATH, ASSET_ROOT);
    anym::render::ModelCache cache;
    registry.resolveModels(cache, ASSET_ROOT);
    requireNoErrors(registry);

    const ItemDefinition* workbench = requireItem(registry, "core:workbench");
    CHECK(workbench->placeable.has_value());
    CHECK(workbench->placeable->bounds.has_value());
    CHECK(item_json::exceedsOneTile(*workbench->placeable->bounds));
    CHECK(workbench->construction.has_value());
    CHECK(workbench->carry_mode == CarryMode::TwoHanded);
    EQUAL(workbench->model->path, std::string("models/items/workbench.glb"),
          "workbench model");

    ItemStore store(&registry);
    const ItemId item = store.createItem("core:workbench");
    CHECK(item != 0);

    ActorCarryProfile normal;
    normal.id = 1;
    normal.anatomy.species = "human";
    normal.anatomy.layout = "humanoid";

    CarryAttempt attempt;
    attempt.actor = normal.id;
    attempt.item = item;
    attempt.distance_m = 0.5;

    const CarryResult rejected = pickUp(store, normal, attempt);
    CHECK(!rejected.ok);
    CHECK(rejected.failure == CarryFailure::TooHeavy);
    CHECK(rejected.max_mass_kg < workbench->mass_kg);

    ActorCarryProfile strong = normal;
    strong.id = 2;
    strong.ability.max_mass_kg = 300.0;
    strong.ability.max_extent = 4.0;
    attempt.actor = strong.id;
    const CarryResult lifted = pickUp(store, strong, attempt);
    CHECK(lifted.ok);
    CHECK(store.cargoItem(strong.id) == item);
}

TEST(item_registry_model_resolution_rejects_invalid_geometry) {
    Scratch scratch("model_geometry");
    std::filesystem::create_directories(scratch.root / "assets/models/items");
    std::filesystem::copy_file(
        std::filesystem::path(ASSET_ROOT) /
            "assets/models/items/raw_berries.glb",
        scratch.root / "assets/models/items/raw_berries.glb",
        std::filesystem::copy_options::overwrite_existing);
    std::filesystem::copy_file(
        std::filesystem::path(ASSET_ROOT) / "assets/models/items/book.glb",
        scratch.root / "assets/models/items/book.glb",
        std::filesystem::copy_options::overwrite_existing);
    writeMarkerOnlyModel(scratch);
    scratch.write("assets/data/items/conflict.lua", R"LUA(
local item = {
    api_version = 1,
    id = "core:conflict",
    name = "item.conflict.name",
    mass_kg = 1.0,
    carry_mode = "inventory",
    model = { path = "models/items/raw_berries.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { -0.5, -0.5, -0.5 }, max = { 0.5, 0.5, 0.5 } },
        collision = "model"
    }
}
return item
)LUA");
    scratch.write("assets/data/items/outside.lua", R"LUA(
local item = {
    api_version = 1,
    id = "core:outside",
    name = "item.outside.name",
    mass_kg = 1.0,
    carry_mode = "inventory",
    model = { path = "models/items/book.glb" },
    placeable = {
        placement = "free",
        collision = {
            { name = "too_big", min = { -4, -4, -4 }, max = { 4, 4, 4 } }
        }
    }
}
return item
)LUA");
    scratch.write("assets/data/items/marker_only.lua", R"LUA(
local item = {
    api_version = 1,
    id = "core:marker_only",
    name = "item.marker_only.name",
    mass_kg = 1.0,
    carry_mode = "inventory",
    model = { path = "models/items/marker_only.gltf" },
    placeable = { placement = "free" }
}
return item
)LUA");
    scratch.manifest({"assets/data/items/conflict.lua",
                      "assets/data/items/outside.lua",
                      "assets/data/items/marker_only.lua"});

    ItemRegistry registry;
    scratch.load(registry);
    anym::render::ModelCache cache;
    registry.resolveModels(cache, scratch.root);

    const ItemDefinition* conflict = registry.find("core:conflict");
    CHECK(conflict != nullptr);
    CHECK(!conflict->valid);
    CHECK(mentions(registry, "conflict"));
    const ItemDefinition* outside = registry.find("core:outside");
    CHECK(outside != nullptr);
    CHECK(!outside->valid);
    CHECK(mentions(registry, "outside the resolved bounds"));
    const ItemDefinition* markerOnly = registry.find("core:marker_only");
    CHECK(markerOnly != nullptr);
    CHECK(!markerOnly->valid);
    CHECK(mentions(registry, "no physical"));
}

TEST(item_registry_shipped_manifest_has_item_content) {
    const Json manifest = FileIO::readJson(ITEM_MANIFEST_PATH);
    CHECK(manifest.contains("item_scripts"));
    CHECK(manifest["item_scripts"].is_array());
    const auto scripts =
        manifest["item_scripts"].get<std::vector<std::string>>();
    CHECK(!scripts.empty());
    CHECK(std::is_sorted(scripts.begin(), scripts.end()));

    CHECK(manifest.contains("item_definitions"));
    CHECK(manifest["item_definitions"].is_array());
    const auto definitions =
        manifest["item_definitions"].get<std::vector<std::string>>();
    CHECK(!definitions.empty());
    CHECK(std::is_sorted(definitions.begin(), definitions.end()));
    for (const std::string& path : definitions) {
        CHECK(path.starts_with("assets/data/items/"));
        CHECK(path.ends_with(".item.json"));
    }
    for (const std::string& path : scripts)
        CHECK(std::find(definitions.begin(), definitions.end(), path) ==
              definitions.end());
}

TEST(item_model_light_probes_validate_local_positions) {
    Json definition = {{"model", {{"path", "models/test.glb"}}}};
    CHECK(item_json::model(definition).light_probes.empty());
    definition["model"]["light_probes"] = {{0, 0.5, 0}, {-1, 1, 1}};
    const auto model = item_json::model(definition);
    CHECK(model.light_probes.size() == 2);
    CHECK(model.light_probes[1] == Vec3d(-1, 1, 1));

    const auto rejects = [&](Json probes) {
        definition["model"]["light_probes"] = std::move(probes);
        try {
            item_json::model(definition);
        } catch (const std::exception&) {
            return true;
        }
        return false;
    };
    CHECK(rejects(Json::array()));
    CHECK(rejects({{1, 0}}));
    CHECK(rejects({{33, 0, 0}}));
    Json excessive = Json::array();
    for (int i = 0; i < 9; ++i) excessive.push_back({0, 0, 0});
    CHECK(rejects(excessive));
}
