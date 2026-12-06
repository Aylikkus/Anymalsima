#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "items/item_registry.hpp"
#include "render/model_cache.hpp"
#include "serialization/file_io.hpp"
#include "test.hpp"
#include "world/placeables/chunk_placement_terrain.hpp"
#include "world/placeables/placement.hpp"
#include "world_fixture.hpp"

using namespace anym;
using namespace anym::placeables;

namespace {

constexpr double kPi = 3.14159265358979323846;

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
               ("placement_" + std::string(name));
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
        support = { "floor" }
    }
}
return item
)LUA";

constexpr std::string_view WallItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:wall",
    name = "item.test.wall.name",
    mass_kg = 20.0,
    carry_mode = "two_handed",
    model = { path = "models/items/test_wall.glb" },
    placeable = {
        placement = "snapped",
        bounds = { min = { 0, 0, 0 }, max = { 1, 1, 1 } },
        collision = {
            { name = "body", min = { 0, 0, 0 }, max = { 1, 1, 1 },
              support = "wall" }
        }
    }
}
return item
)LUA";

constexpr std::string_view LampItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:lamp",
    name = "item.test.lamp.name",
    mass_kg = 1.0,
    carry_mode = "inventory",
    model = { path = "models/items/test_lamp.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { 0, 0, 0 }, max = { 0.1, 0.2, 0.2 } },
        collision = {
            { name = "body", min = { 0, 0, 0 }, max = { 0.1, 0.2, 0.2 } }
        },
        support = { "wall" }
    }
}
return item
)LUA";

constexpr std::string_view CeilingItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:ceiling",
    name = "item.test.ceiling.name",
    mass_kg = 1.5,
    carry_mode = "inventory",
    model = { path = "models/items/test_ceiling.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { 0, 0, 0 }, max = { 0.2, 0.1, 0.2 } },
        collision = {
            { name = "body", min = { 0, 0, 0 }, max = { 0.2, 0.1, 0.2 } }
        },
        support = { "ceiling" }
    }
}
return item
)LUA";

constexpr std::string_view BlockItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:block",
    name = "item.test.block.name",
    mass_kg = 100.0,
    carry_mode = "two_handed",
    model = { path = "models/items/test_block.glb" },
    placeable = {
        placement = "snapped",
        bounds = { min = { 0, 0, 0 }, max = { 1, 1, 1 } },
        collision = {
            { name = "body", min = { 0, 0, 0 }, max = { 1, 1, 1 } }
        },
        full_cells = { { 0, 0, 0 } }
    }
}
return item
)LUA";

constexpr std::string_view SnappedItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:snapped",
    name = "item.test.snapped.name",
    mass_kg = 5.0,
    carry_mode = "two_handed",
    model = { path = "models/items/test_snapped.glb" },
    placeable = {
        placement = "snapped",
        bounds = { min = { 0, 0, 0 }, max = { 2, 1, 1 } },
        collision = {
            { name = "body", min = { 0, 0, 0 }, max = { 2, 1, 1 } }
        },
        support = { "floor" }
    },
    construction = {
        footprint = { x = 2, z = 1 },
        stages = { { id = "build", work = 2.0 } }
    }
}
return item
)LUA";

struct Fixture {
    explicit Fixture(std::string_view name)
        : scratch(name), store(&registry), terrain() {
        scratch.write("assets/data/items/book.lua", BookItem);
        scratch.write("assets/data/items/table.lua", TableItem);
        scratch.write("assets/data/items/wall.lua", WallItem);
        scratch.write("assets/data/items/lamp.lua", LampItem);
        scratch.write("assets/data/items/ceiling.lua", CeilingItem);
        scratch.write("assets/data/items/block.lua", BlockItem);
        scratch.write("assets/data/items/snapped.lua", SnappedItem);
        scratch.manifest({
            "assets/data/items/book.lua",
            "assets/data/items/table.lua",
            "assets/data/items/wall.lua",
            "assets/data/items/lamp.lua",
            "assets/data/items/ceiling.lua",
            "assets/data/items/block.lua",
            "assets/data/items/snapped.lua",
        });
        registry.loadFromManifest(scratch.root / "assets/definitions.json",
                                  scratch.root);
        store.setRegistry(&registry);
        store.setWorldWrap(WorldWrap::fromRegions(2, 2));
    }

    items::ItemId nextItem() { return next_item_++; }

    PlacementRequest request(std::string_view key, Pose pose) {
        PlacementRequest result;
        result.definition = std::string(key);
        result.item = nextItem();
        result.pose = pose;
        return result;
    }

    PlacedItemId placeRaw(std::string_view key, Pose pose,
                          ConstructionPhase phase = ConstructionPhase::Complete,
                          items::ItemId item = 0) {
        if (item == 0) item = nextItem();
        PlacedItemInit init;
        init.definition = std::string(key);
        init.item = item;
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
    FakeTerrain terrain;
    items::ItemId next_item_ = 1;
};

bool near(double a, double b, double epsilon = 1e-6) {
    return std::abs(a - b) <= epsilon;
}

PlacementSurface surfaceAt(Vec3d point, Vec3d normal,
                           items::SupportRole role = items::SupportRole::None) {
    PlacementSurface result;
    result.point = point;
    result.normal = normal;
    result.role = role;
    return result;
}

void expectFailure(const PlacementResult& preview,
                   const PlacementResult& commit, PlacementFailure failure,
                   std::string_view context) {
    EQUAL(int(preview.failure), int(failure),
          std::string(context) + " preview failure");
    EQUAL(int(commit.failure), int(failure),
          std::string(context) + " commit failure");
    CHECK(!preview.valid);
    CHECK(!commit.valid);
    CHECK(preview.reason == commit.reason);
    CHECK(commit.id == 0);
}

}  // namespace

TEST(placement_floor_terrain_air_and_failure_parity) {
    Fixture fixture("floor");
    fixture.terrain.solids.insert(Cell{0, -1, 0});

    PlacementRequest valid =
        fixture.request("test:book", Pose::freeAt({0, 0, 0}));
    auto newItem = valid;
    newItem.item = 0;
    CHECK(previewNewPlacement(fixture.store, fixture.terrain, newItem).valid);
    CHECK(commitPlacement(fixture.store, fixture.terrain, newItem).failure ==
          PlacementFailure::MissingItem);
    CHECK(fixture.store.records().empty());

    const PlacementResult preview =
        previewPlacement(fixture.store, fixture.terrain, valid);
    CHECK(preview.valid);
    CHECK(preview.support.kind == items::SupportKind::Floor);
    CHECK(preview.support.supporter == 0);
    CHECK(near(preview.world_bounds.min.y, 0.0));

    PlacementResult committed =
        commitPlacement(fixture.store, fixture.terrain, valid);
    CHECK(committed.valid);
    CHECK(committed.id != 0);
    const PlacedItemRecord* record = fixture.store.find(committed.id);
    CHECK(record != nullptr);
    CHECK(record->support == 0);

    // The same book rests on terrain, but not on air, a gap, or solid rock.
    PlacementRequest air =
        fixture.request("test:book", Pose::freeAt({100, 0, 100}));
    expectFailure(previewPlacement(fixture.store, fixture.terrain, air),
                  commitPlacement(fixture.store, fixture.terrain, air),
                  PlacementFailure::UnsupportedFloor, "air");

    PlacementRequest floating =
        fixture.request("test:book", Pose::freeAt({0, 0.5, 0}));
    expectFailure(previewPlacement(fixture.store, fixture.terrain, floating),
                  commitPlacement(fixture.store, fixture.terrain, floating),
                  PlacementFailure::UnsupportedFloor, "floating");

    fixture.terrain.solids.insert(Cell{20, 0, 20});
    PlacementRequest inside =
        fixture.request("test:book", Pose::freeAt({20, 0, 20}));
    expectFailure(previewPlacement(fixture.store, fixture.terrain, inside),
                  commitPlacement(fixture.store, fixture.terrain, inside),
                  PlacementFailure::TerrainOverlap, "solid rock");

    fixture.terrain.unknown.insert(Cell{30, -1, 30});
    PlacementRequest unloaded =
        fixture.request("test:book", Pose::freeAt({30, 0, 30}));
    expectFailure(previewPlacement(fixture.store, fixture.terrain, unloaded),
                  commitPlacement(fixture.store, fixture.terrain, unloaded),
                  PlacementFailure::TerrainUnloaded, "unloaded support");
}

TEST(placement_snapped_quarter_turns_rotate_geometry) {
    Fixture fixture("snapped");
    fixture.terrain.solids.insert(Cell{5, -1, 4});

    const PlacementRequest request =
        fixture.request("test:snapped", Pose::anchored(5, 0, 5, 1));
    const PlacementResult result =
        commitPlacement(fixture.store, fixture.terrain, request);
    CHECK(result.valid);
    CHECK(result.id != 0);

    // A 2x1 footprint at yaw 1 spans one tile in X and two in Z.
    CHECK(near(result.world_bounds.min.x, 5.0));
    CHECK(near(result.world_bounds.max.x, 6.0));
    CHECK(near(result.world_bounds.min.z, 3.0));
    CHECK(near(result.world_bounds.max.z, 5.0));
    CHECK(result.support.kind == items::SupportKind::Floor);

    const PlacedItemRecord* record = fixture.store.find(result.id);
    CHECK(record != nullptr);
    CHECK(record->pose.snapped.yaw == 1);
}

TEST(placement_shipped_table_floor_collider_supports_book) {
    items::ItemRegistry registry;
    registry.loadFromManifest(ITEM_MANIFEST_PATH, ASSET_ROOT);
    anym::render::ModelCache cache;
    registry.resolveModels(cache, ASSET_ROOT);

    const items::ItemDefinition* tableDefinition = registry.find("core:table");
    const items::ItemDefinition* bookDefinition = registry.find("core:book");
    CHECK(tableDefinition != nullptr && tableDefinition->valid);
    CHECK(bookDefinition != nullptr && bookDefinition->valid);

    PlacedItemStore store(&registry);
    store.setWorldWrap(WorldWrap::fromRegions(2, 2));
    EmptyPlacementTerrain terrain;

    // A snapped floor asset must sit on a real voxel floor at an integer Y.
    FakeTerrain fixtureFloor;
    fixtureFloor.solids.insert(Cell{5, 99, 5});
    for (const auto* key : {"core:table", "core:campfire"}) {
        const auto* fixture = registry.find(key);
        CHECK(fixture && fixture->valid);
        PlacementSurface floor;
        floor.terrain_tile = WorldCell{5, 99, 5};
        // The ray reports tile 5 even when its hit point rounds to the far
        // edge.
        floor.point = {6, 100, 5.02};
        for (int turn = 0; turn < 4; ++turn) {
            const auto pose = alignToSurface(*fixture, floor, turn * kPi * .5);
            CHECK(pose && pose->mode == items::PlacementMode::Snapped);
            CHECK(resolvedPose(*pose).position == Vec3d(5.5, 100, 5.5));
            PlacementRequest request;
            request.definition = key;
            request.pose = *pose;
            const auto preview =
                previewNewPlacement(store, fixtureFloor, request);
            EQUAL(preview.valid, true, preview.reason);
            const auto center = preview.world_bounds.center();
            CHECK(near(center.x, 5.5, .01));
            CHECK(near(center.z, 5.5, .01));
        }
    }

    PlacedItemInit tableInit;
    tableInit.definition = "core:table";
    tableInit.item = 1;
    tableInit.pose = Pose::anchored(5, 100, 5);
    const PlacedItemId tableId = store.create(std::move(tableInit), nullptr);
    CHECK(tableId != 0);

    const PlacedItemRecord* table = store.find(tableId);
    CHECK(table != nullptr);
    const items::PlaceableDefinition* placeable = store.placeable(*table);
    CHECK(placeable != nullptr);

    const items::CollisionPart* floorPart = nullptr;
    const items::SupportSurface* floorSurface = nullptr;
    for (const items::CollisionPart& part : placeable->collision) {
        for (const items::SupportSurface& surface : part.support_surfaces) {
            if (surface.role != items::SupportRole::Floor) continue;
            floorPart = &part;
            floorSurface = &surface;
            break;
        }
        if (floorPart) break;
    }
    CHECK(floorPart != nullptr);
    CHECK(floorSurface != nullptr);
    CHECK(floorSurface->normal.y > 0.95);

    CHECK(table->pose.mode == items::PlacementMode::Snapped);
    const Vec3d planePoint =
        Vec3d{5.0, 100.0, 5.0} + floorSurface->boundary.front();
    PlacementSurface surface;
    surface.kind = PlacementSurface::Kind::PlacedCollider;
    surface.supporter = tableId;
    surface.part = floorPart->name;
    surface.point = {5.0, planePoint.y, 5.0};
    surface.normal = floorSurface->normal;
    surface.role = items::SupportRole::Floor;

    std::string alignError;
    const std::optional<Pose> bookPose =
        alignToSurface(*bookDefinition, surface, 0.0, &alignError);
    CHECK(bookPose.has_value());

    PlacementRequest request;
    request.definition = "core:book";
    request.item = 2;
    request.pose = *bookPose;
    const PlacementResult preview = previewPlacement(store, terrain, request);
    EQUAL(preview.valid, true, preview.reason);
    CHECK(preview.support.kind == items::SupportKind::Floor);
    CHECK(preview.support.supporter == tableId);
    CHECK(preview.support.part == floorPart->name);

    const PlacementResult committed = commitPlacement(store, terrain, request);
    CHECK(committed.valid);
    CHECK(committed.id != 0);
    const PlacedItemRecord* book = store.find(committed.id);
    CHECK(book != nullptr);
    CHECK(book->support == tableId);
    CHECK(book->support_part == floorPart->name);

    // The book also rests on ordinary terrain.
    FakeTerrain ground;
    ground.solids.insert(Cell{8, -1, 8});
    PlacementRequest onGround;
    onGround.definition = "core:book";
    onGround.item = 3;
    onGround.pose = *alignToSurface(
        *bookDefinition,
        surfaceAt({8.4, 0.0, 8.5}, {0.0, 1.0, 0.0}, items::SupportRole::Floor),
        0.0);
    const PlacementResult groundResult =
        commitPlacement(store, ground, onGround);
    CHECK(groundResult.valid);
    CHECK(groundResult.support.supporter == 0);

    // Unloading the supporter's chunk does not clear an existing attachment.
    PlacedItemStore restored(&registry);
    restored.setWorldWrap(store.worldWrap());
    restored.restore(store.snapshot());
    const PlacedItemRecord* restoredBook = restored.find(committed.id);
    CHECK(restoredBook != nullptr);
    CHECK(restoredBook->support == tableId);
    CHECK(restoredBook->support_part == floorPart->name);
}

TEST(placement_wall_and_ceiling_attachment) {
    Fixture fixture("wall_ceiling");
    fixture.terrain.solids.insert(Cell{9, 0, 5});

    PlacementSurface wall;
    wall.kind = PlacementSurface::Kind::TerrainTile;
    wall.terrain_tile = WorldCell{9, 0, 5};
    wall.point = {10.0, 0.1, 5.5};
    wall.normal = {1.0, 0.0, 0.0};
    wall.role = items::SupportRole::Wall;

    const items::ItemDefinition* lamp = fixture.registry.find("test:lamp");
    CHECK(lamp != nullptr);
    const std::optional<Pose> lampPose = alignToSurface(*lamp, wall, 0.0);
    CHECK(lampPose.has_value());

    PlacementRequest lampRequest = fixture.request("test:lamp", *lampPose);
    const PlacementResult lampResult =
        commitPlacement(fixture.store, fixture.terrain, lampRequest);
    CHECK(lampResult.valid);
    CHECK(lampResult.support.kind == items::SupportKind::Wall);
    CHECK(lampResult.support.supporter == 0);

    // A small gap is not a wall attachment.
    PlacementSurface gap = wall;
    gap.point = {10.5, 0.1, 5.5};
    const std::optional<Pose> gapPose = alignToSurface(*lamp, gap, 0.0);
    CHECK(gapPose.has_value());
    PlacementRequest gapRequest = fixture.request("test:lamp", *gapPose);
    expectFailure(previewPlacement(fixture.store, fixture.terrain, gapRequest),
                  commitPlacement(fixture.store, fixture.terrain, gapRequest),
                  PlacementFailure::UnsupportedWall, "wall gap");

    // A placed box with COLLIDER_WALL surfaces supports the same lamp.
    CHECK(fixture.store.remove(lampResult.id));
    FakeTerrain noTerrain;
    const PlacedItemId wallId =
        fixture.placeRaw("test:wall", Pose::anchored(9, 0, 5));
    PlacementSurface wallSurface;
    wallSurface.kind = PlacementSurface::Kind::PlacedCollider;
    wallSurface.supporter = wallId;
    wallSurface.part = "body";
    wallSurface.point = {10.0, 0.1, 5.5};
    wallSurface.normal = {1.0, 0.0, 0.0};
    wallSurface.role = items::SupportRole::Wall;
    const std::optional<Pose> placedPose =
        alignToSurface(*lamp, wallSurface, 0.0);
    CHECK(placedPose.has_value());
    PlacementRequest placedRequest = fixture.request("test:lamp", *placedPose);
    const PlacementResult placed =
        commitPlacement(fixture.store, noTerrain, placedRequest);
    CHECK(placed.valid);
    CHECK(placed.support.supporter == wallId);
    CHECK(placed.support.part == "body");

    // Ceiling lights need a solid tile (or full solid placed cell) above.
    fixture.terrain.solids.insert(Cell{5, 10, 5});
    const items::ItemDefinition* ceiling =
        fixture.registry.find("test:ceiling");
    CHECK(ceiling != nullptr);
    PlacementSurface ceilingSurface;
    ceilingSurface.kind = PlacementSurface::Kind::TerrainTile;
    ceilingSurface.terrain_tile = WorldCell{5, 10, 5};
    ceilingSurface.point = {5.0, 10.0, 5.0};
    ceilingSurface.normal = {0.0, -1.0, 0.0};
    const std::optional<Pose> ceilingPose =
        alignToSurface(*ceiling, ceilingSurface, 0.0);
    CHECK(ceilingPose.has_value());
    PlacementRequest ceilingRequest =
        fixture.request("test:ceiling", *ceilingPose);
    const PlacementResult ceilingResult =
        commitPlacement(fixture.store, fixture.terrain, ceilingRequest);
    CHECK(ceilingResult.valid);
    CHECK(ceilingResult.support.kind == items::SupportKind::Ceiling);

    // Unsupported ceiling placement fails.
    PlacementSurface open = ceilingSurface;
    open.point = {50.0, 10.0, 50.0};
    const std::optional<Pose> openPose = alignToSurface(*ceiling, open, 0.0);
    CHECK(openPose.has_value());
    PlacementRequest openRequest = fixture.request("test:ceiling", *openPose);
    expectFailure(previewPlacement(fixture.store, fixture.terrain, openRequest),
                  commitPlacement(fixture.store, fixture.terrain, openRequest),
                  PlacementFailure::UnsupportedCeiling, "open ceiling");

    // A placed full solid cell above also supports the light and is saved as
    // the supporter.
    CHECK(fixture.store.remove(ceilingResult.id));
    FakeTerrain empty;
    const PlacedItemId blockId =
        fixture.placeRaw("test:block", Pose::anchored(5, 10, 5));
    const std::optional<Pose> blockPose =
        alignToSurface(*ceiling, ceilingSurface, 0.0);
    CHECK(blockPose.has_value());
    PlacementRequest blockRequest = fixture.request("test:ceiling", *blockPose);
    const PlacementResult blockResult =
        commitPlacement(fixture.store, empty, blockRequest);
    CHECK(blockResult.valid);
    CHECK(blockResult.support.supporter == blockId);
}

TEST(placement_support_across_chunk_region_and_world_seams) {
    Fixture fixture("seams");

    // X wrap: the footprint's centre lies on the canonical zero column.
    fixture.terrain.solids.insert(Cell{0, -1, 0});
    PlacementRequest xWrap =
        fixture.request("test:book", Pose::freeAt({255.95, 0, 0}));
    CHECK(previewPlacement(fixture.store, fixture.terrain, xWrap).valid);

    // Z wrap.
    PlacementRequest zWrap =
        fixture.request("test:book", Pose::freeAt({0, 0, 255.95}));
    CHECK(previewPlacement(fixture.store, fixture.terrain, zWrap).valid);

    // Region seam.
    fixture.terrain.solids.insert(Cell{128, -1, 10});
    PlacementRequest region =
        fixture.request("test:book", Pose::freeAt({127.95, 0, 10}));
    CHECK(previewPlacement(fixture.store, fixture.terrain, region).valid);

    // A placed supporter on the other side of the X seam resolves through the
    // nearest wrapped image instead of a bare canonical-distance comparison.
    FakeTerrain air;
    const PlacedItemId tableId =
        fixture.placeRaw("test:table", Pose::freeAt({255.6, 0, 0}));
    PlacementSurface surface;
    surface.kind = PlacementSurface::Kind::PlacedCollider;
    surface.supporter = tableId;
    surface.part = "top";
    surface.point = {0.2, 0.8, 0.5};
    surface.normal = {0.0, 1.0, 0.0};
    surface.role = items::SupportRole::Floor;
    const items::ItemDefinition* book = fixture.registry.find("test:book");
    CHECK(book != nullptr);
    const std::optional<Pose> pose = alignToSurface(*book, surface, 0.0);
    CHECK(pose.has_value());
    PlacementRequest request = fixture.request("test:book", *pose);
    const PlacementResult preview =
        previewPlacement(fixture.store, air, request);
    EQUAL(preview.valid, true, preview.reason);
    CHECK(preview.support.supporter == tableId);
    const PlacementResult committed =
        commitPlacement(fixture.store, air, request);
    CHECK(committed.valid);
    CHECK(fixture.store.find(committed.id)->support == tableId);
}

TEST(placement_overlap_cycle_and_attachment_persistence) {
    Fixture fixture("overlap_cycle");
    fixture.terrain.solids.insert(Cell{0, -1, 0});

    const PlacementRequest first =
        fixture.request("test:book", Pose::freeAt({0, 0, 0}));
    const PlacementResult firstResult =
        commitPlacement(fixture.store, fixture.terrain, first);
    CHECK(firstResult.valid);

    PlacementRequest overlapping =
        fixture.request("test:book", Pose::freeAt({0.05, 0, 0.05}));
    expectFailure(previewPlacement(fixture.store, fixture.terrain, overlapping),
                  commitPlacement(fixture.store, fixture.terrain, overlapping),
                  PlacementFailure::ItemOverlap, "shared footprint");

    // Support cycles are rejected without mutating either link.
    const PlacedItemId a =
        fixture.placeRaw("test:book", Pose::freeAt({10, 0, 10}));
    const PlacedItemId b =
        fixture.placeRaw("test:book", Pose::freeAt({20, 0, 20}));
    std::string error;
    CHECK(fixture.store.setLinks(a, b, "top", 0, "", &error));
    CHECK(!fixture.store.setLinks(b, a, "top", 0, "", &error));
    CHECK(error.find("cycle") != std::string::npos);
    CHECK(fixture.store.find(b)->support == 0);

    PlacedItemSnapshot cyclic = fixture.store.snapshot();
    for (PlacedItemRecord& record : cyclic.records) {
        if (record.id == b) record.support = a;
    }
    const std::string cycleError = validatePlacedItemSnapshot(cyclic);
    CHECK(cycleError.find("cycle") != std::string::npos);

    // A committed attachment survives snapshot/restore and a missing terrain
    // view; it is record data, not a live pointer.
    PlacedItemStore restored(&fixture.registry);
    restored.setWorldWrap(fixture.store.worldWrap());
    restored.restore(fixture.store.snapshot());
    CHECK(restored.find(a)->support == b);
    CHECK(restored.find(firstResult.id) != nullptr);
}

TEST(placement_chunk_terrain_adapter_uses_loaded_cells) {
    Fixture fixture("chunk_terrain");
    test::WorldFixture world;
    world.load({0, 0, 0});
    world.tile(1, 0, 1).block_id = 1;
    ChunkPlacementTerrain terrain(world.chunks);

    PlacementRequest request =
        fixture.request("test:book", Pose::freeAt({1.1, 1.0, 1.1}));
    const PlacementResult preview =
        previewPlacement(fixture.store, terrain, request);
    EQUAL(preview.valid, true, preview.reason);
    const PlacementResult committed =
        commitPlacement(fixture.store, terrain, request);
    CHECK(committed.valid);
    CHECK(committed.id != 0);

    // A placement whose cells are not resident cannot be mistaken for air.
    PlacementRequest unloaded =
        fixture.request("test:book", Pose::freeAt({100.0, 1.0, 100.0}));
    const PlacementResult previewUnloaded =
        previewPlacement(fixture.store, terrain, unloaded);
    CHECK(!previewUnloaded.valid);
    CHECK(previewUnloaded.failure == PlacementFailure::TerrainUnloaded);
}

TEST(placement_aligns_free_and_snapped_poses_to_surfaces) {
    Fixture fixture("align");
    const items::ItemDefinition* book = fixture.registry.find("test:book");
    const items::ItemDefinition* lamp = fixture.registry.find("test:lamp");
    const items::ItemDefinition* ceiling =
        fixture.registry.find("test:ceiling");
    const items::ItemDefinition* snapped =
        fixture.registry.find("test:snapped");
    CHECK(book != nullptr && lamp != nullptr && ceiling != nullptr &&
          snapped != nullptr);

    const std::optional<Pose> floorPose = alignToSurface(
        *book,
        surfaceAt({3.0, 7.0, 4.0}, {0.0, 1.0, 0.0}, items::SupportRole::Floor),
        0.0);
    CHECK(floorPose.has_value());
    CHECK(floorPose->mode == items::PlacementMode::Free);
    CHECK(near(floorPose->free.position.x, 2.9));
    CHECK(near(floorPose->free.position.y, 7.0));
    CHECK(near(floorPose->free.position.z, 3.85));

    const std::optional<Pose> wallPose = alignToSurface(
        *lamp,
        surfaceAt({10.0, 5.0, 5.0}, {1.0, 0.0, 0.0}, items::SupportRole::Wall),
        0.0);
    CHECK(wallPose.has_value());
    CHECK(near(wallPose->free.position.x, 10.0));
    CHECK(normalizedRotationValid(wallPose->free.rotation));

    const std::optional<Pose> ceilingPose = alignToSurface(
        *ceiling, surfaceAt({5.0, 10.0, 5.0}, {0.0, -1.0, 0.0}), 0.0);
    CHECK(ceilingPose.has_value());
    CHECK(near(ceilingPose->free.position.y, 9.9));

    const std::optional<Pose> snappedPose = alignToSurface(
        *snapped,
        surfaceAt({3.2, 7.0, 4.7}, {0.0, 1.0, 0.0}, items::SupportRole::Floor),
        kPi * 0.5);
    CHECK(snappedPose.has_value());
    CHECK(snappedPose->mode == items::PlacementMode::Snapped);
    CHECK(snappedPose->snapped.yaw == 1);
    CHECK(snappedPose->snapped.y == 7);

    std::string error;
    CHECK(!alignToSurface(*book, surfaceAt({0, 0, 0}, {0, 0, 0}), 0.0, &error)
               .has_value());
    CHECK(!error.empty());
}
