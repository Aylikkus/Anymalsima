#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "items/item_registry.hpp"
#include "physics/physics.hpp"
#include "serialization/file_io.hpp"
#include "test.hpp"
#include "world/placeables/loose_drop_physics.hpp"
#include "world/placeables/loose_drops.hpp"
#include "world/placeables/picking.hpp"
#include "world/placeables/support_loss.hpp"
#include "world/save/items_codec.hpp"
#include "world/save/loose_drops_codec.hpp"
#include "world/save/save_catalog.hpp"
#include "world_fixture.hpp"

using namespace anym;
using namespace anym::placeables;

namespace {

using Cell = std::tuple<int64_t, int64_t, int64_t>;

struct FakeTerrain final : PlacementTerrain {
    std::set<Cell> solids;
    std::set<Cell> unknown;
    uint64_t stamp = 1;

    uint64_t revision() const override { return stamp; }

    std::optional<bool> solidAt(int64_t x, int64_t y,
                                int64_t z) const override {
        const Cell cell{x, y, z};
        if (unknown.contains(cell)) return std::nullopt;
        return solids.contains(cell);
    }
};

struct Scratch {
    explicit Scratch(std::string_view name) {
        root = std::filesystem::path(TEST_SCRATCH_DIR) /
               ("support_loss_" + std::string(name));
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
    mass_kg = 8.0,
    carry_mode = "two_handed",
    model = { path = "models/items/test_table.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { 0, 0, 0 }, max = { 0.8, 0.8, 0.8 } },
        collision = {
            { name = "body", min = { 0, 0, 0 }, max = { 0.8, 0.8, 0.8 } },
            { name = "top", min = { 0, 0.7, 0 }, max = { 0.8, 0.8, 0.8 },
              support = "floor" }
        },
        support = { "floor" },
        unsupported = "drop"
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
        collision = {
            { name = "body", min = { 0, 0, 0 }, max = { 0.2, 0.1, 0.3 } }
        },
        support = { "floor" },
        unsupported = "drop"
    }
}
return item
)LUA";

constexpr std::string_view BreakableItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:breakable",
    name = "item.test.breakable.name",
    mass_kg = 0.5,
    carry_mode = "inventory",
    model = { path = "models/items/test_breakable.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { 0, 0, 0 }, max = { 0.2, 0.1, 0.3 } },
        collision = {
            { name = "body", min = { 0, 0, 0 }, max = { 0.2, 0.1, 0.3 } }
        },
        support = { "floor" },
        unsupported = "break"
    }
}
return item
)LUA";

constexpr std::string_view WallLampItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:wall_lamp",
    name = "item.test.wall_lamp.name",
    mass_kg = 1.0,
    carry_mode = "inventory",
    model = { path = "models/items/test_wall_lamp.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { 0, 0, 0 }, max = { 0.1, 0.2, 0.2 } },
        collision = {
            { name = "body", min = { 0, 0, 0 }, max = { 0.1, 0.2, 0.2 } }
        },
        support = { "wall" },
        unsupported = "drop"
    }
}
return item
)LUA";

constexpr std::string_view CeilingLampItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:ceiling_lamp",
    name = "item.test.ceiling_lamp.name",
    mass_kg = 1.5,
    carry_mode = "inventory",
    model = { path = "models/items/test_ceiling_lamp.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { 0, 0, 0 }, max = { 0.2, 0.1, 0.2 } },
        collision = {
            { name = "body", min = { 0, 0, 0 }, max = { 0.2, 0.1, 0.2 } }
        },
        support = { "ceiling" },
        unsupported = "drop"
    }
}
return item
)LUA";

constexpr std::string_view MagicItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:magic",
    name = "item.test.magic.name",
    mass_kg = 2.0,
    carry_mode = "inventory",
    model = { path = "models/items/test_magic.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { 0, 0, 0 }, max = { 0.2, 0.2, 0.2 } },
        collision = {
            { name = "body", min = { 0, 0, 0 }, max = { 0.2, 0.2, 0.2 } }
        },
        unsupported = "break"
    }
}
return item
)LUA";

struct Placement {
    PlacedItemId id = 0;
    items::ItemId item = 0;
};

struct Fixture {
    explicit Fixture(std::string_view name) : scratch(name), placed(&registry) {
        scratch.write("assets/data/items/table.lua", TableItem);
        scratch.write("assets/data/items/book.lua", BookItem);
        scratch.write("assets/data/items/breakable.lua", BreakableItem);
        scratch.write("assets/data/items/wall_lamp.lua", WallLampItem);
        scratch.write("assets/data/items/ceiling_lamp.lua", CeilingLampItem);
        scratch.write("assets/data/items/magic.lua", MagicItem);
        scratch.manifest({
            "assets/data/items/table.lua",
            "assets/data/items/book.lua",
            "assets/data/items/breakable.lua",
            "assets/data/items/wall_lamp.lua",
            "assets/data/items/ceiling_lamp.lua",
            "assets/data/items/magic.lua",
        });
        registry.loadFromManifest(scratch.root / "assets/definitions.json",
                                  scratch.root);
        items.setRegistry(&registry);
        placed.setRegistry(&registry);
        placed.setWorldWrap(WorldWrap::fromRegions(2, 2));
        drops.setRegistry(&registry);
        drops.setWorldWrap(placed.worldWrap());
    }

    Placement place(std::string_view key, const Pose& pose,
                    ConstructionPhase phase = ConstructionPhase::Complete) {
        const items::ItemDefinition* definition = registry.find(key);
        if (!definition || !definition->valid)
            throw std::runtime_error("missing test definition");
        std::string error;
        const items::ItemId item =
            items.createItem(std::string(key), 1, {}, 1, &error);
        if (item == 0) throw std::runtime_error(error);

        PlacementRequest request;
        request.definition = std::string(key);
        request.item = item;
        request.pose = pose;
        request.owner = 1;
        request.phase = phase;
        const PlacementResult result =
            commitPlacement(placed, terrain, request);
        if (!result.valid) throw std::runtime_error(result.reason);
        return {result.id, item};
    }

    Placement placeSurface(std::string_view key,
                           const PlacementSurface& surface, double yaw = 0.0) {
        const items::ItemDefinition* definition = registry.find(key);
        if (!definition) throw std::runtime_error("missing test definition");
        std::string error;
        const std::optional<Pose> pose =
            alignToSurface(*definition, surface, yaw, &error);
        if (!pose) throw std::runtime_error(error);
        return place(key, *pose);
    }

    Scratch scratch;
    items::ItemRegistry registry;
    items::ItemStore items;
    PlacedItemStore placed;
    LooseDropStore drops;
    FakeTerrain terrain;
};

bool near(double a, double b, double epsilon = 1e-6) {
    return std::abs(a - b) <= epsilon;
}

std::size_t countItemReferences(const PlacedItemStore& placed,
                                const LooseDropStore& drops,
                                items::ItemId item) {
    std::size_t count = 0;
    for (const auto& [id, record] : placed.recordMap())
        if (record.item == item) ++count;
    for (const auto& [id, drop] : drops.recordMap())
        if (drop.item == item) ++count;
    return count;
}

}  // namespace

TEST(support_loss_removing_table_drops_book_once) {
    Fixture fixture("table_book");
    fixture.terrain.solids.insert(Cell{5, -1, 5});
    fixture.terrain.solids.insert(Cell{20, -1, 20});
    const Placement table =
        fixture.place("test:table", Pose::freeAt({5, 0, 5}));
    const Placement book =
        fixture.place("test:book", Pose::freeAt({5.2, 0.8, 5.2}));

    const PlacedItemRecord* bookRecord = fixture.placed.find(book.id);
    CHECK(bookRecord != nullptr);
    CHECK(bookRecord->support == table.id);

    SupportLoss loss(fixture.placed, fixture.items, fixture.drops);
    const SupportLossResult result =
        loss.removePlaced(table.id, fixture.terrain);
    CHECK(result.ok);
    CHECK(fixture.placed.find(table.id) == nullptr);
    CHECK(fixture.placed.find(book.id) == nullptr);
    EQUAL(result.drops.size(), std::size_t(1), "one book drop");
    EQUAL(result.affected.size(), std::size_t(1), "one dependent retired");

    const LooseDrop* drop = fixture.drops.find(result.drops.front());
    CHECK(drop != nullptr);
    CHECK(drop->item == book.item);
    CHECK(drop->source == book.id);
    CHECK(drop->operation == result.operation);
    CHECK(drop->phase == LooseDropPhase::Falling);
    CHECK(fixture.items.find(book.item) != nullptr);
    EQUAL(countItemReferences(fixture.placed, fixture.drops, book.item),
          std::size_t(1), "book has one world form");

    // Retrying the same operation must not duplicate the book.
    SupportLossOptions retry;
    retry.operation = result.operation;
    const SupportLossResult again =
        loss.removePlaced(table.id, fixture.terrain, retry);
    CHECK(again.ok);
    CHECK(again.drops.empty());
    EQUAL(fixture.drops.recordMap().size(), std::size_t(1), "one drop");

    CHECK(SupportLoss::settleDrop(fixture.drops, fixture.placed,
                                  fixture.terrain, drop->id));
    const LooseDrop* settled = fixture.drops.find(drop->id);
    CHECK(settled != nullptr);
    CHECK(settled->phase == LooseDropPhase::Settled);
    CHECK(near(settled->pose.position.y, 0.0));

    // Explicit support loss applies the root's own configured behavior.
    const Placement standalone =
        fixture.place("test:table", Pose::freeAt({20, 0, 20}));
    const SupportLossResult direct =
        loss.loseSupport(standalone.id, fixture.terrain);
    CHECK(direct.ok);
    EQUAL(direct.drops.size(), std::size_t(1), "root table drops");
    const LooseDrop* rootDrop = fixture.drops.find(direct.drops.front());
    CHECK(rootDrop != nullptr);
    CHECK(rootDrop->item == standalone.item);
    CHECK(rootDrop->source == standalone.id);
}

TEST(support_loss_can_pick_and_remove_each_fallen_book) {
    Fixture fixture("remove_fallen_books");
    fixture.terrain.solids.insert(Cell{5, 0, 5});
    test::WorldFixture world;
    world.load({0, 0, 0});
    world.tile(5, 0, 5).block_id = 1;

    const auto table = fixture.place("test:table", Pose::freeAt({5, 1, 5}));
    std::array<Placement, 3> books;
    for (size_t i = 0; i < books.size(); ++i) {
        books[i] = fixture.place("test:book",
                                 Pose::freeAt({5.05 + .25 * i, 1.8, 5.2}));
        CHECK(fixture.placed.find(books[i].id)->support == table.id);
    }

    SupportLoss loss(fixture.placed, fixture.items, fixture.drops);
    CHECK(loss.removePlaced(table.id, fixture.terrain).ok);
    EQUAL(SupportLoss::settleDrops(fixture.drops, fixture.placed,
                                   fixture.terrain),
          books.size(), "settled books");

    const auto before = items_codec::decode(
        items_codec::encode(fixture.items.snapshot(), fixture.placed.snapshot(),
                            fixture.drops.snapshot()));
    fixture.drops.restore(before.drops);

    const Vec3d down{0, -1, 0};
    const Vec3d first{5.15, 5, 5.35};
    const auto pick = [&](const Vec3d& origin) {
        return castWorldRay(world.chunks, &fixture.placed, origin, down, 10,
                            false, true, &fixture.drops);
    };
    world.tile(5, 2, 5).block_id = 1;
    CHECK(pick(first)->kind == WorldRayHit::Kind::Tile);
    world.tile(5, 2, 5).block_id = 0;
    CHECK(castWorldRay(world.chunks, &fixture.placed, first, down)->kind ==
          WorldRayHit::Kind::Tile);

    for (size_t i = 0; i < books.size(); ++i) {
        const Vec3d origin = first + Vec3d{.25 * i, 0, 0};
        const auto hit = pick(origin);
        CHECK(hit && hit->kind == WorldRayHit::Kind::LooseDrop);
        CHECK(fixture.drops.find(hit->drop)->item == books[i].item);
        CHECK(loss.removeDrop(hit->drop));
        CHECK(!loss.removeDrop(hit->drop));
        CHECK(!fixture.items.find(books[i].item));
        CHECK(pick(origin)->kind == WorldRayHit::Kind::Tile);
    }
    CHECK(fixture.drops.records().empty());
}

TEST(support_loss_terrain_wall_ceiling_and_floating) {
    Fixture fixture("terrain_support");
    fixture.terrain.solids.insert(Cell{9, 0, 5});
    fixture.terrain.solids.insert(Cell{5, 10, 5});
    fixture.terrain.solids.insert(Cell{20, -1, 20});

    PlacementSurface wall;
    wall.kind = PlacementSurface::Kind::TerrainTile;
    wall.terrain_tile = WorldCell{9, 0, 5};
    wall.point = {10.0, 0.1, 5.5};
    wall.normal = {1.0, 0.0, 0.0};
    wall.role = items::SupportRole::Wall;
    const Placement lamp = fixture.placeSurface("test:wall_lamp", wall);
    CHECK(fixture.placed.find(lamp.id)->support == 0);

    PlacementSurface ceiling;
    ceiling.kind = PlacementSurface::Kind::TerrainTile;
    ceiling.terrain_tile = WorldCell{5, 10, 5};
    ceiling.point = {5.0, 10.0, 5.0};
    ceiling.normal = {0.0, -1.0, 0.0};
    const Placement light = fixture.placeSurface("test:ceiling_lamp", ceiling);

    const Placement book =
        fixture.place("test:book", Pose::freeAt({20, 0, 20}));
    const Placement magic =
        fixture.place("test:magic", Pose::freeAt({50, 5, 50}));

    SupportLoss loss(fixture.placed, fixture.items, fixture.drops);

    // The wall lamp loses its tile.
    fixture.terrain.solids.erase(Cell{9, 0, 5});
    const std::vector<WorldCell> wallEdit{{9, 0, 5}};
    SupportLossResult wallLoss = loss.terrainChanged(wallEdit, fixture.terrain);
    CHECK(wallLoss.ok);
    CHECK(fixture.placed.find(lamp.id) == nullptr);
    EQUAL(wallLoss.drops.size(), std::size_t(1), "wall lamp drop");

    // The ceiling lamp loses the solid tile above it.
    fixture.terrain.solids.erase(Cell{5, 10, 5});
    const std::vector<WorldCell> ceilingEdit{{5, 10, 5}};
    SupportLossResult ceilingLoss =
        loss.terrainChanged(ceilingEdit, fixture.terrain);
    CHECK(fixture.placed.find(light.id) == nullptr);
    EQUAL(ceilingLoss.drops.size(), std::size_t(1), "ceiling lamp drop");

    // The book loses its terrain floor.
    fixture.terrain.solids.erase(Cell{20, -1, 20});
    const std::vector<WorldCell> floorEdit{{20, -1, 20}};
    SupportLossResult floorLoss =
        loss.terrainChanged(floorEdit, fixture.terrain);
    CHECK(fixture.placed.find(book.id) == nullptr);
    EQUAL(floorLoss.drops.size(), std::size_t(1), "book drop");

    // A support-free magical fixture stays where it is.
    const std::vector<WorldCell> unrelatedEdit{{60, -1, 60}};
    const SupportLossResult magicResult =
        loss.terrainChanged(unrelatedEdit, fixture.terrain);
    CHECK(magicResult.drops.empty());
    CHECK(fixture.placed.find(magic.id) != nullptr);

    // Unloaded terrain is not proof of loss: the record is preserved.
    fixture.terrain.solids.insert(Cell{70, -1, 70});
    const Placement other =
        fixture.place("test:book", Pose::freeAt({70, 0, 70}));
    fixture.terrain.unknown.insert(Cell{70, -1, 70});
    const std::vector<WorldCell> unknownEdit{{70, -1, 70}};
    const SupportLossResult unknownLoss =
        loss.terrainChanged(unknownEdit, fixture.terrain);
    CHECK(unknownLoss.drops.empty());
    CHECK(fixture.placed.find(other.id) != nullptr);
}

TEST(support_loss_break_retires_item_without_a_drop) {
    Fixture fixture("break");
    fixture.terrain.solids.insert(Cell{5, -1, 5});
    const Placement table =
        fixture.place("test:table", Pose::freeAt({5, 0, 5}));
    const Placement breakable =
        fixture.place("test:breakable", Pose::freeAt({5.2, 0.8, 5.2}));

    SupportLoss loss(fixture.placed, fixture.items, fixture.drops);
    const SupportLossResult result =
        loss.removePlaced(table.id, fixture.terrain);
    CHECK(result.ok);
    CHECK(fixture.placed.find(breakable.id) == nullptr);
    CHECK(fixture.drops.recordMap().empty());
    EQUAL(result.affected.size(), std::size_t(1), "one broken record");
    CHECK(result.affected.front().behavior ==
          items::UnsupportedBehavior::Break);
    CHECK(result.affected.front().item_destroyed);
    CHECK(fixture.items.find(breakable.item) == nullptr);
}

TEST(support_loss_chain_and_batch_conserve_every_item) {
    Fixture fixture("chain");
    fixture.terrain.solids.insert(Cell{5, -1, 5});
    const Placement lower =
        fixture.place("test:table", Pose::freeAt({5, 0, 5}));
    const Placement upper =
        fixture.place("test:table", Pose::freeAt({5, 0.8, 5}));
    const Placement book =
        fixture.place("test:book", Pose::freeAt({5.2, 1.6, 5.2}));
    CHECK(fixture.placed.find(upper.id)->support == lower.id);
    CHECK(fixture.placed.find(book.id)->support == upper.id);

    SupportLoss loss(fixture.placed, fixture.items, fixture.drops);
    const SupportLossResult result =
        loss.removePlaced(lower.id, fixture.terrain);
    CHECK(result.ok);
    EQUAL(result.drops.size(), std::size_t(2), "chain drops both survivors");
    CHECK(fixture.placed.find(lower.id) == nullptr);
    CHECK(fixture.placed.find(upper.id) == nullptr);
    CHECK(fixture.placed.find(book.id) == nullptr);
    EQUAL(countItemReferences(fixture.placed, fixture.drops, upper.item),
          std::size_t(1), "upper table appears once");
    EQUAL(countItemReferences(fixture.placed, fixture.drops, book.item),
          std::size_t(1), "book appears once");

    // Two unrelated supporters removed in one batch share one operation.
    Fixture batch("batch");
    batch.terrain.solids.insert(Cell{5, -1, 5});
    batch.terrain.solids.insert(Cell{30, -1, 30});
    const Placement first = batch.place("test:table", Pose::freeAt({5, 0, 5}));
    const Placement firstBook =
        batch.place("test:book", Pose::freeAt({5.2, 0.8, 5.2}));
    const Placement second =
        batch.place("test:table", Pose::freeAt({30, 0, 30}));
    const Placement secondBook =
        batch.place("test:book", Pose::freeAt({30.2, 0.8, 30.2}));
    SupportLoss batchLoss(batch.placed, batch.items, batch.drops);
    const std::vector<PlacedItemId> roots{first.id, second.id};
    const SupportLossResult batched =
        batchLoss.removePlaced(roots, batch.terrain);
    CHECK(batched.ok);
    EQUAL(batched.drops.size(), std::size_t(2), "both books drop");
    for (LooseDropId id : batched.drops)
        CHECK(batch.drops.find(id)->operation == batched.operation);
    EQUAL(countItemReferences(batch.placed, batch.drops, firstBook.item),
          std::size_t(1), "first book appears once");
    EQUAL(countItemReferences(batch.placed, batch.drops, secondBook.item),
          std::size_t(1), "second book appears once");
}

TEST(support_loss_reload_during_fall_conserves_items) {
    Fixture fixture("reload");
    fixture.terrain.solids.insert(Cell{5, -1, 5});
    const Placement lower =
        fixture.place("test:table", Pose::freeAt({5, 0, 5}));
    const Placement upper =
        fixture.place("test:table", Pose::freeAt({5, 0.8, 5}));
    const Placement book =
        fixture.place("test:book", Pose::freeAt({5.2, 1.6, 5.2}));

    SupportLoss loss(fixture.placed, fixture.items, fixture.drops);
    const SupportLossResult result =
        loss.removePlaced(lower.id, fixture.terrain);
    EQUAL(result.drops.size(), std::size_t(2), "the chain fell together");

    const Bytes encoded =
        items_codec::encode(fixture.items.snapshot(), fixture.placed.snapshot(),
                            fixture.drops.snapshot());
    const items_codec::File file = items_codec::decode(encoded);
    EQUAL(file.drops.drops.size(), std::size_t(2), "drops survive encode");
    CHECK(file.drops == fixture.drops.snapshot());

    items::ItemStore restoredItems(&fixture.registry);
    restoredItems.restore(file.store);
    PlacedItemStore restoredPlaced(&fixture.registry);
    restoredPlaced.setWorldWrap(fixture.placed.worldWrap());
    restoredPlaced.restore(file.placed);
    LooseDropStore restoredDrops(&fixture.registry);
    restoredDrops.setWorldWrap(fixture.placed.worldWrap());
    restoredDrops.restore(file.drops);

    CHECK(restoredItems.find(upper.item) != nullptr);
    CHECK(restoredItems.find(book.item) != nullptr);
    CHECK(restoredPlaced.find(upper.id) == nullptr);
    CHECK(restoredPlaced.find(book.id) == nullptr);
    EQUAL(restoredDrops.recordMap().size(), std::size_t(2), "two restored");
    EQUAL(countItemReferences(restoredPlaced, restoredDrops, upper.item),
          std::size_t(1), "upper table appears once");
    EQUAL(countItemReferences(restoredPlaced, restoredDrops, book.item),
          std::size_t(1), "book appears once");
    for (LooseDropId id : result.drops) {
        const LooseDrop* restored = restoredDrops.find(id);
        CHECK(restored != nullptr);
        CHECK(restored->phase == LooseDropPhase::Falling);
        CHECK(SupportLoss::settleDrop(restoredDrops, fixture.placed,
                                      fixture.terrain, restored->id));
        CHECK(restoredDrops.find(id)->phase == LooseDropPhase::Settled);
    }

    // The same records round-trip through the save catalog.
    const std::filesystem::path root =
        std::filesystem::path(TEST_SCRATCH_DIR) / "support_loss_catalog";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    SaveSlot slot;
    slot.directory = root;
    save_catalog::writeItems(slot, fixture.items.snapshot(),
                             fixture.placed.snapshot(),
                             fixture.drops.snapshot());
    const items_codec::File loaded = save_catalog::readItems(slot);
    CHECK(loaded.drops == fixture.drops.snapshot());
    std::filesystem::remove_all(root);
}

TEST(support_loss_local_jolt_body_settles) {
    Fixture fixture("jolt");
    fixture.terrain.solids.insert(Cell{5, -1, 5});
    const Placement table =
        fixture.place("test:table", Pose::freeAt({5, 0, 5}));
    fixture.place("test:book", Pose::freeAt({5.2, 0.8, 5.2}));

    SupportLoss loss(fixture.placed, fixture.items, fixture.drops);
    const SupportLossResult result =
        loss.removePlaced(table.id, fixture.terrain);
    EQUAL(result.drops.size(), std::size_t(1), "book starts falling");

    physics::World world;
    physics::BodySettings floor;
    floor.type = physics::BodyType::Static;
    floor.shapes = {
        physics::SubShape{physics::Shape::box({100, 0.5, 100}), {}}};
    floor.pose.position = {5, -0.5, 5};
    CHECK(world.addBody(floor) != 0);

    LooseDropBodies bodies;
    bodies.refresh(world, fixture.drops, fixture.items, {5, 2, 5}, 2);
    EQUAL(bodies.bodyCount(), std::size_t(1), "one local drop body");

    std::vector<DropSettle> settled;
    for (int frame = 0; frame < 300 && settled.empty(); ++frame) {
        CHECK(world.step(1.0 / 60.0) == physics::StepResult::Ok);
        settled = bodies.takeSettled(fixture.drops, 5);
    }
    CHECK(!settled.empty());
    CHECK(bodies.bodyCount() == 0);
    for (const DropSettle& drop : settled) {
        CHECK(drop.id == result.drops.front());
        CHECK(fixture.drops.settle(drop.id, drop.pose));
        const LooseDrop* saved = fixture.drops.find(drop.id);
        CHECK(saved != nullptr);
        CHECK(saved->phase == LooseDropPhase::Settled);
        CHECK(near(saved->pose.position.y, 0.0, 0.2));
    }
}

TEST(support_loss_codec_rejects_malformed_data) {
    Fixture fixture("codec");
    fixture.terrain.solids.insert(Cell{5, -1, 5});
    const Placement table =
        fixture.place("test:table", Pose::freeAt({5, 0, 5}));
    fixture.place("test:book", Pose::freeAt({5.2, 0.8, 5.2}));
    SupportLoss loss(fixture.placed, fixture.items, fixture.drops);
    const SupportLossResult result =
        loss.removePlaced(table.id, fixture.terrain);
    CHECK(!result.drops.empty());
    const LooseDropSnapshot valid = fixture.drops.snapshot();

    const items_codec::File empty =
        items_codec::decode(SectionContainer{}.encode());
    CHECK(empty.drops.drops.empty());

    {
        LooseDropSnapshot duplicate = valid;
        duplicate.drops.push_back(duplicate.drops.front());
        try {
            (void)loose_drops_codec::encode(duplicate);
            throw std::runtime_error("duplicate drop ids accepted");
        } catch (const SerializationError&) {
        }
    }
    {
        LooseDropSnapshot duplicate = valid;
        LooseDrop copy = duplicate.drops.front();
        copy.id += 1;
        duplicate.drops.push_back(copy);
        try {
            (void)loose_drops_codec::encode(duplicate);
            throw std::runtime_error("duplicate item accepted");
        } catch (const SerializationError&) {
        }
    }
    {
        LooseDropSnapshot broken = valid;
        broken.drops.front().pose.rotation.x =
            std::numeric_limits<double>::quiet_NaN();
        try {
            (void)loose_drops_codec::encode(broken);
            throw std::runtime_error("non-finite drop pose accepted");
        } catch (const SerializationError&) {
        }
    }
    {
        SectionContainer container;
        container.put("DROP", 2, loose_drops_codec::encode(valid));
        try {
            (void)items_codec::decode(container.encode());
            throw std::runtime_error("DROP version 2 accepted");
        } catch (const SerializationError&) {
        }
    }
    {
        Bytes payload = loose_drops_codec::encode(valid);
        payload.push_back(std::byte{0});
        try {
            (void)loose_drops_codec::decode(payload);
            throw std::runtime_error("trailing DROP accepted");
        } catch (const SerializationError&) {
        }
    }
}
