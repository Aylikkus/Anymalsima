#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "items/item_registry.hpp"
#include "physics/physics.hpp"
#include "render/model_cache.hpp"
#include "serialization/file_io.hpp"
#include "test.hpp"
#include "world/placeables/placed_item_collision.hpp"

using namespace anym;
using namespace anym::placeables;

namespace {

struct Scratch {
    explicit Scratch(std::string_view name) {
        root = std::filesystem::path(TEST_SCRATCH_DIR) /
               ("item_collision_" + std::string(name));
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

constexpr std::string_view SolidItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:solid",
    name = "item.test.solid.name",
    mass_kg = 20.0,
    carry_mode = "two_handed",
    model = { path = "models/items/test_solid.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { 0, 0, 0 }, max = { 1, 1, 1 } },
        collision = { { name = "body", min = { 0, 0, 0 }, max = { 1, 1, 1 } } }
    }
}
return item
)LUA";

constexpr std::string_view GateItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:gate",
    name = "item.test.gate.name",
    mass_kg = 10.0,
    carry_mode = "two_handed",
    model = { path = "models/items/test_gate.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { 0, 0, 0 }, max = { 2, 1, 0.2 } },
        collision = {
            { name = "left", min = { 0, 0, 0 }, max = { 0.2, 1, 0.2 } },
            { name = "right", min = { 1.8, 0, 0 }, max = { 2, 1, 0.2 } }
        }
    },
    construction = {
        footprint = { x = 2, z = 0.2 },
        stages = { { id = "build", work = 1.0 } }
    }
}
return item
)LUA";

struct Fixture {
    explicit Fixture(std::string_view name) : scratch(name), store(&registry) {
        scratch.write("assets/data/items/solid.lua", SolidItem);
        scratch.write("assets/data/items/gate.lua", GateItem);
        scratch.manifest(
            {"assets/data/items/solid.lua", "assets/data/items/gate.lua"});
        registry.loadFromManifest(scratch.root / "assets/definitions.json",
                                  scratch.root);
        store.setRegistry(&registry);
        store.setWorldWrap(WorldWrap::fromRegions(2, 2));
    }

    PlacedItemId place(std::string_view key, Pose pose,
                       ConstructionPhase phase = ConstructionPhase::Complete) {
        PlacedItemInit init;
        init.definition = std::string(key);
        init.item = next_item_++;
        init.pose = pose;
        init.phase = phase;
        std::string error;
        const PlacedItemId id = store.create(std::move(init), &error);
        if (id == 0) throw std::runtime_error(error);
        return id;
    }

    Scratch scratch;
    items::ItemRegistry registry;
    PlacedItemStore store;
    items::ItemId next_item_ = 1;
};

physics::CharacterSettings characterSettings() {
    physics::CharacterSettings settings;
    settings.halfWidth = 0.25;
    settings.height = 1.7;
    settings.maxSlopeAngleDegrees = 55.0;
    settings.characterPadding = 0.02;
    settings.collisionTolerance = 0.001;
    settings.predictiveDistance = 0.05;
    return settings;
}

void addFloor(physics::World& world) {
    physics::BodySettings floor;
    floor.type = physics::BodyType::Static;
    floor.shapes = {
        physics::SubShape{physics::Shape::box({20.0, 0.5, 20.0}), {}}};
    floor.pose.position = {0.0, -0.5, 0.0};
    CHECK(world.addBody(floor) != 0);
}

bool near(double actual, double expected, double tolerance = 0.05) {
    return std::abs(actual - expected) <= tolerance;
}

}  // namespace

TEST(item_collision_blocks_a_character_but_allows_authored_gaps) {
    {
        Fixture fixture("solid");
        fixture.place("test:solid", Pose::freeAt({0, 0, 0}));
        physics::World world;
        addFloor(world);
        PlacedItemCollision items;
        items.refresh(world, fixture.store, {0, 0, 0}, 2);
        EQUAL(items.bodyCount(), 1u, "one static item body");

        auto character =
            world.createCharacter(characterSettings(), {-3.0, 0.02, 0.5});
        CHECK(character != nullptr);
        world.refreshCharacter(*character);
        for (int step = 0; step < 240; ++step)
            world.updateCharacter(*character, {3.0, 0.0, 0.0}, 1.0 / 60.0, 20.0,
                                  25.0);
        CHECK(character->feet().x < -0.2);
        CHECK(near(character->feet().y, 0.0));
    }
    {
        Fixture fixture("gate");
        fixture.place("test:gate", Pose::freeAt({0, 0, 0}));
        physics::World world;
        addFloor(world);
        PlacedItemCollision items;
        items.refresh(world, fixture.store, {0, 0, 0}, 2);

        auto character =
            world.createCharacter(characterSettings(), {1.0, 0.02, -3.0});
        CHECK(character != nullptr);
        world.refreshCharacter(*character);
        for (int step = 0; step < 300; ++step)
            world.updateCharacter(*character, {0.0, 0.0, 3.0}, 1.0 / 60.0, 20.0,
                                  25.0);
        const double z = character->feet().z;
        EQUAL(z > 2.0, true,
              "gate passage starts across x=1: " + std::to_string(z));
        CHECK(near(character->feet().y, 0.0));
    }
}

TEST(item_collision_reuses_bodies_and_follows_record_revisions) {
    Fixture fixture("revision");
    const PlacedItemId solid =
        fixture.place("test:solid", Pose::freeAt({0, 0, 0}));
    physics::World world;
    PlacedItemCollision items;

    items.refresh(world, fixture.store, {0.5, 0.5, 0.5}, 2);
    EQUAL(items.bodyCount(), 1u, "first refresh creates one body");
    const uint64_t revision = items.revision();
    items.refresh(world, fixture.store, {0.5, 0.5, 0.5}, 2);
    EQUAL(items.bodyCount(), 1u, "repeat refresh does not duplicate");
    EQUAL(items.revision(), revision, "unchanged record keeps its body");

    const auto before = world.castRay({0.5, 5.0, 0.5}, {0, -1, 0}, 32.0);
    CHECK(before.has_value());
    CHECK(PlacedItemCollision::isItemBody(before->userData));
    const auto resolved = items.resolve(before->userData);
    CHECK(resolved.has_value());
    CHECK(resolved->id == solid);

    std::string error;
    CHECK(fixture.store.updatePose(solid, Pose::freeAt({4, 0, 0}), &error));
    items.refresh(world, fixture.store, {4.5, 0.5, 0.5}, 2);
    EQUAL(items.bodyCount(), 1u, "a moved record still has one body");
    CHECK(items.revision() != revision);
    CHECK(!world.castRay({0.5, 5.0, 0.5}, {0, -1, 0}, 32.0).has_value());
    const auto moved = world.castRay({4.5, 5.0, 0.5}, {0, -1, 0}, 32.0);
    CHECK(moved.has_value());
    const auto movedHit = items.resolve(moved->userData);
    CHECK(movedHit.has_value());
    CHECK(movedHit->id == solid);

    const PlacedItemId site = fixture.place(
        "test:solid", Pose::freeAt({10, 0, 0}), ConstructionPhase::Blueprint);
    items.refresh(world, fixture.store, {10.5, 0.5, 0.5}, 2);
    EQUAL(items.bodyCount(), 1u, "a blueprint has no body");
    CHECK(fixture.store.setConstructionPhase(site, ConstructionPhase::Complete,
                                             &error));
    items.refresh(world, fixture.store, {10.5, 0.5, 0.5}, 2);
    EQUAL(items.bodyCount(), 2u, "completion activates the body");

    CHECK(fixture.store.remove(solid));
    items.refresh(world, fixture.store, {4.5, 0.5, 0.5}, 2);
    EQUAL(items.bodyCount(), 1u, "removal drops the body");
    CHECK(fixture.store.remove(site));
    items.refresh(world, fixture.store, {10.5, 0.5, 0.5}, 2);
    EQUAL(items.bodyCount(), 0u, "no records leave no bodies");
}

TEST(item_collision_uses_each_wrapped_image_exactly_once) {
    Fixture fixture("wrap");
    const PlacedItemId solid =
        fixture.place("test:solid", Pose::freeAt({0.3, 0, 0.3}));
    physics::World world;
    PlacedItemCollision items;
    const std::vector<physics::Vec3> centers = {
        {0.5, 0.5, 0.5},
        {255.5, 0.5, 0.5},
        {0.5, 0.5, 0.5},
    };
    items.refresh(world, fixture.store, centers, 2);
    EQUAL(items.bodyCount(), 2u, "two nearest wrapped images");
    items.refresh(world, fixture.store, centers, 2);
    EQUAL(items.bodyCount(), 2u, "repeated references stay deduplicated");

    const auto nearOrigin = world.castRay({0.5, 5.0, 0.5}, {0, -1, 0}, 32.0);
    CHECK(nearOrigin.has_value());
    const auto originHit = items.resolve(nearOrigin->userData);
    CHECK(originHit.has_value());
    CHECK(originHit->id == solid);

    const auto nearSeam = world.castRay({256.5, 5.0, 0.5}, {0, -1, 0}, 32.0);
    CHECK(nearSeam.has_value());
    const auto seamHit = items.resolve(nearSeam->userData);
    CHECK(seamHit.has_value());
    CHECK(seamHit->id == solid);

    items.refresh(world, fixture.store, {0.5, 0.5, 0.5}, 2);
    EQUAL(items.bodyCount(), 1u, "dropping a reference removes its image");
    CHECK(!world.castRay({256.5, 5.0, 0.5}, {0, -1, 0}, 32.0).has_value());
}

TEST(item_collision_restores_without_duplicate_bodies) {
    Fixture fixture("restore");
    fixture.place("test:solid", Pose::freeAt({0, 0, 0}));
    physics::World world;
    PlacedItemCollision items;
    items.refresh(world, fixture.store, {0.5, 0.5, 0.5}, 2);
    EQUAL(items.bodyCount(), 1u, "original body");

    PlacedItemStore restored(&fixture.registry);
    restored.setWorldWrap(fixture.store.worldWrap());
    restored.restore(fixture.store.snapshot());

    physics::World reloadedWorld;
    PlacedItemCollision reloaded;
    reloaded.refresh(reloadedWorld, restored, {0.5, 0.5, 0.5}, 2);
    reloaded.refresh(reloadedWorld, restored, {0.5, 0.5, 0.5}, 2);
    EQUAL(reloaded.bodyCount(), 1u, "restored store has one body");
    CHECK(reloadedWorld.castRay({0.5, 5.0, 0.5}, {0, -1, 0}, 32.0).has_value());
}

TEST(item_collision_accepts_a_shipped_hull_collider) {
    items::ItemRegistry registry;
    registry.loadFromManifest(ITEM_MANIFEST_PATH, ASSET_ROOT);
    render::ModelCache cache;
    registry.resolveModels(cache, ASSET_ROOT);
    const items::ItemDefinition* definition = registry.find("core:table");
    CHECK(definition != nullptr && definition->valid);

    PlacedItemStore store(&registry);
    store.setWorldWrap(WorldWrap::fromRegions(2, 2));
    PlacedItemInit init;
    init.definition = "core:table";
    init.item = 1;
    init.pose = Pose::anchored(0, 0, 0);
    const PlacedItemId table = store.create(std::move(init), nullptr);
    CHECK(table != 0);

    physics::World world;
    PlacedItemCollision items;
    items.refresh(world, store, {0.5, 0.5, 0.5}, 2);
    EQUAL(items.bodyCount(), 1u, "model hull becomes one static body");
    const auto hit = world.castRay({0.2, 5.0, 0.2}, {0, -1, 0}, 32.0);
    CHECK(hit.has_value());
    const auto resolved = items.resolve(hit->userData);
    CHECK(resolved.has_value());
    CHECK(resolved->id == table);
}
