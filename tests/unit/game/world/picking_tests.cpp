#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "items/item_registry.hpp"
#include "render/model_cache.hpp"
#include "serialization/file_io.hpp"
#include "test.hpp"
#include "world/placeables/item_collider.hpp"
#include "world/placeables/picking.hpp"
#include "world_fixture.hpp"

using namespace anym;
using namespace anym::placeables;

namespace {

struct Scratch {
    explicit Scratch(std::string_view name) {
        root = std::filesystem::path(TEST_SCRATCH_DIR) /
               ("picking_" + std::string(name));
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

constexpr std::string_view BoxItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:box",
    name = "item.test.box.name",
    mass_kg = 1.0,
    carry_mode = "inventory",
    model = { path = "models/items/test_box.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { 0, 0, 0 }, max = { 1, 1, 1 } },
        collision = { { name = "body", min = { 0, 0, 0 }, max = { 1, 1, 1 } } }
    }
}
return item
)LUA";

constexpr std::string_view TableItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:table",
    name = "item.test.table.name",
    mass_kg = 8.0,
    carry_mode = "two_handed",
    model = { path = "models/items/test_table.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { 0, 0, 0 }, max = { 1, 1, 1 } },
        collision = {
            { name = "top", min = { 0, 0.8, 0 }, max = { 1, 1, 1 },
              support = "floor" }
        }
    }
}
return item
)LUA";

struct Fixture {
    explicit Fixture(std::string_view name) : scratch(name), store(&registry) {
        scratch.write("assets/data/items/box.lua", BoxItem);
        scratch.write("assets/data/items/table.lua", TableItem);
        scratch.manifest(
            {"assets/data/items/box.lua", "assets/data/items/table.lua"});
        registry.loadFromManifest(scratch.root / "assets/definitions.json",
                                  scratch.root);
        store.setRegistry(&registry);
        store.setWorldWrap(WorldWrap::fromRegions(2, 2));
    }

    PlacedItemId place(std::string_view key, Pose pose) {
        PlacedItemInit init;
        init.definition = std::string(key);
        init.item = next_item_++;
        init.pose = pose;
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

bool near(double actual, double expected, double tolerance = 1e-6) {
    return std::abs(actual - expected) <= tolerance;
}

}  // namespace

TEST(picking_returns_nearest_tile_or_placed_item) {
    Fixture fixture("nearest");
    test::WorldFixture world;
    world.load({0, 0, 0});
    world.tile(2, 0, 2).block_id = 1;

    const PlacedItemId box = fixture.place("test:box", Pose::freeAt({2, 1, 2}));
    CHECK(box != 0);

    const auto hit = castWorldRay(world.chunks, &fixture.store, {2.5, 5, 2.5},
                                  {0, -1, 0}, 32);
    CHECK(hit.has_value());
    CHECK(hit->kind == WorldRayHit::Kind::PlacedItem);
    CHECK(hit->item.has_value());
    CHECK(hit->item->id == box);
    CHECK(near(hit->distance, 3.0, 1e-6));
    CHECK(hit->surface.kind == PlacementSurface::Kind::PlacedCollider);
    CHECK(hit->surface.supporter == box);

    CHECK(fixture.store.remove(box));
    const auto terrain = castWorldRay(world.chunks, &fixture.store,
                                      {2.5, 5, 2.5}, {0, -1, 0}, 32);
    CHECK(terrain.has_value());
    CHECK(terrain->kind == WorldRayHit::Kind::Tile);
    CHECK(terrain->tile.has_value());
    EQUAL(terrain->tile->tx, 2, "tile x");
    EQUAL(terrain->tile->ty, 0, "tile y");
    EQUAL(terrain->tile->tz, 2, "tile z");
    CHECK(near(terrain->distance, 4.0, 1e-5));
    CHECK(terrain->item.has_value() == false);

    // A null store keeps the exact tile-only path.
    const auto terrainOnly =
        castWorldRay(world.chunks, nullptr, {2.5, 5, 2.5}, {0, -1, 0}, 32);
    CHECK(terrainOnly.has_value());
    CHECK(terrainOnly->kind == WorldRayHit::Kind::Tile);
}

TEST(picking_reports_local_surface_and_support_role) {
    Fixture fixture("surface");
    const PlacedItemId table =
        fixture.place("test:table", Pose::freeAt({0, 0, 0}));
    const auto record = fixture.store.find(table);
    CHECK(record != nullptr);

    const auto hit =
        castPlacedItemRay(fixture.store, {0.4, 5, 0.6}, {0, -1, 0}, 32);
    CHECK(hit.has_value());
    CHECK(hit->id == table);
    CHECK(hit->revision == record->revision);
    CHECK(hit->part == "top");
    CHECK(hit->role == items::SupportRole::Floor);
    CHECK(near(hit->point.y, 1.0));
    CHECK(near(hit->local_point.x, 0.4));
    CHECK(near(hit->local_point.y, 1.0));
    CHECK(near(hit->local_point.z, 0.6));
    CHECK(hit->normal.y > 0.99);
    CHECK(hit->local_normal.y > 0.99);
}

TEST(picking_resolves_x_z_and_region_seams) {
    Fixture fixture("seams");

    const PlacedItemId acrossX =
        fixture.place("test:box", Pose::freeAt({255.6, 0, 0.3}));
    const auto xHit =
        castPlacedItemRay(fixture.store, {0.5, 5, 0.5}, {0, -1, 0}, 32);
    CHECK(xHit.has_value());
    CHECK(xHit->id == acrossX);
    CHECK(near(xHit->distance, 4.0, 1e-6));
    CHECK(near(xHit->point.x, 0.5, 1e-6));

    const PlacedItemId acrossZ =
        fixture.place("test:box", Pose::freeAt({0.3, 0, 255.6}));
    const auto zHit =
        castPlacedItemRay(fixture.store, {0.5, 5, 0.5}, {0, -1, 0}, 32);
    CHECK(zHit.has_value());
    CHECK(zHit->id == acrossZ || zHit->id == acrossX);

    // Keep the seam checks independent of overlapping candidates.
    CHECK(fixture.store.remove(acrossX));
    CHECK(fixture.store.remove(acrossZ));
    const PlacedItemId region =
        fixture.place("test:box", Pose::freeAt({128.2, 0, 0.3}));
    const auto regionHit =
        castPlacedItemRay(fixture.store, {128.5, 5, 0.5}, {0, -1, 0}, 32);
    CHECK(regionHit.has_value());
    CHECK(regionHit->id == region);
}

TEST(picking_uses_convex_hull_colliders) {
    items::CollisionPart cylinder;
    cylinder.name = "top";
    cylinder.shape = items::CollisionShapeKind::Hull;
    cylinder.bounds = {{-0.5, 0.0, -0.5}, {0.5, 0.2, 0.5}};
    constexpr int Segments = 32;
    for (int ring = 0; ring < 2; ++ring) {
        const double y = ring == 0 ? 0.0 : 0.2;
        for (int i = 0; i < Segments; ++i) {
            const double angle = 2.0 * 3.14159265358979323846 * i / Segments;
            cylinder.hull.push_back(
                {0.5 * std::cos(angle), y, 0.5 * std::sin(angle)});
        }
    }
    cylinder.support = items::SupportRole::Floor;
    cylinder.support_surfaces = items::item_json::boxSupportSurfaces(
        cylinder.bounds, items::SupportRole::Floor);

    const auto center =
        raycastCollisionPart(cylinder, {0.0, 5.0, 0.0}, {0, -1, 0}, 32.0);
    CHECK(center.has_value());
    CHECK(near(center->point.y, 0.2, 1e-6));
    CHECK(center->normal.y > 0.99);

    const auto outside =
        raycastCollisionPart(cylinder, {0.75, 5.0, 0.0}, {0, -1, 0}, 32.0);
    CHECK(!outside.has_value());
}

TEST(picking_uses_a_rotated_free_pose) {
    Fixture fixture("rotation");
    constexpr double Pi = 3.14159265358979323846;
    const Rotation rotation{0.0, std::sin(Pi * 0.125), 0.0,
                            std::cos(Pi * 0.125)};
    const PlacedItemId box =
        fixture.place("test:box", Pose::freeAt({0, 0, 0}, rotation));
    CHECK(box != 0);

    const auto center =
        castPlacedItemRay(fixture.store, {0.5, 5, 0.5}, {0, -1, 0}, 32);
    CHECK(center.has_value());
    CHECK(center->id == box);
    CHECK(center->normal.y > 0.99);

    // The square is turned 45 degrees about the item origin: this point lies
    // in the unrotated footprint but outside the authored box.
    const auto outside =
        castPlacedItemRay(fixture.store, {0.2, 5, 0.5}, {0, -1, 0}, 32);
    CHECK(!outside.has_value());

    const auto inside =
        castPlacedItemRay(fixture.store, {0.5, 5, 0.2}, {0, -1, 0}, 32);
    CHECK(inside.has_value());
    CHECK(inside->id == box);
}

TEST(picking_shipped_table_hull_supports_a_floor_hit) {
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

    const auto top = castPlacedItemRay(store, {0.2, 5, 0.2}, {0, -1, 0}, 32);
    CHECK(top.has_value());
    CHECK(top->id == table);
    CHECK(top->part == "TOP");
    CHECK(top->role == items::SupportRole::Floor);
    CHECK(top->normal.y > 0.99);
    CHECK(top->distance < 5.0);

    // Beyond the authored floor collider's rim the table does not block.
    const auto rim = castPlacedItemRay(store, {0.5, 5, 0.2}, {0, -1, 0}, 32);
    CHECK(!rim.has_value());
}
