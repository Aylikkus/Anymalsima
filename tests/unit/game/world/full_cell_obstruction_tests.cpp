#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "items/item_registry.hpp"
#include "items/item_store.hpp"
#include "serialization/file_io.hpp"
#include "test.hpp"
#include "world/consts.hpp"
#include "world/hydrology/reservoirs.hpp"
#include "world/placeables/full_cell_overlay.hpp"
#include "world/placeables/placed_item_store.hpp"
#include "world/placeables/placement.hpp"
#include "world/save/world_meta.hpp"
#include "world/sky/sky_column.hpp"
#include "world_fixture.hpp"

using namespace anym;
using namespace anym::placeables;

namespace {

struct Scratch {
    explicit Scratch(std::string_view name) {
        root = std::filesystem::path(TEST_SCRATCH_DIR) /
               ("full_cells_" + std::string(name));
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

constexpr std::string_view CellsItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:cells",
    name = "item.test.cells.name",
    mass_kg = 2.0,
    carry_mode = "inventory",
    model = { path = "models/items/test_cells.glb" },
    placeable = {
        placement = "snapped",
        bounds = { min = { 0, 0, 0 }, max = { 1, 1, 1 } },
        collision = { { name = "body", min = { 0, 0, 0 }, max = { 1, 1, 1 } } },
        full_cells = { { 0, 0, 0 } }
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
        bounds = { min = { 0, 0, 0 }, max = { 1, 0.25, 1 } },
        collision = {
            { name = "body", min = { 0, 0, 0 }, max = { 1, 0.25, 1 } }
        },
        support = { "floor" }
    }
}
return item
)LUA";

struct Fixture {
    explicit Fixture(std::string_view name) : scratch(name), placed(&registry) {
        scratch.write("assets/data/items/cells.lua", CellsItem);
        scratch.write("assets/data/items/book.lua", BookItem);
        scratch.manifest(
            {"assets/data/items/cells.lua", "assets/data/items/book.lua"});
        registry.loadFromManifest(scratch.root / "assets/definitions.json",
                                  scratch.root);
        items.setRegistry(&registry);
        placed.setRegistry(&registry);
        placed.setWorldWrap(WorldWrap::fromRegions(2, 2));
    }

    items::ItemId makeItem(std::string_view key) {
        std::string error;
        const items::ItemId id = items.createItem(key, 1, {}, 0, &error);
        if (id == 0) throw std::runtime_error(error);
        return id;
    }

    PlacedItemId place(std::string_view key, Pose pose) {
        PlacedItemInit init;
        init.definition = std::string(key);
        init.item = makeItem(key);
        init.pose = pose;
        std::string error;
        const PlacedItemId id = placed.create(std::move(init), &error);
        if (id == 0) throw std::runtime_error(error);
        return id;
    }

    Scratch scratch;
    items::ItemRegistry registry;
    items::ItemStore items;
    PlacedItemStore placed;
};

struct LiquidTerrain final : PlacementTerrain {
    uint64_t revision() const override { return 1; }
    std::optional<bool> solidAt(int64_t, int64_t, int64_t) const override {
        return false;
    }
    std::optional<bool> liquidAt(int64_t x, int64_t y,
                                 int64_t z) const override {
        return x == 10 && y == 100 && z == 10;
    }
};

}  // namespace

TEST(full_cell_overlay_projects_store_seams_and_persists) {
    Fixture fixture("store_seams");
    const PlacedItemId a =
        fixture.place("test:cells", Pose::anchored(15, 100, 15));
    const PlacedItemId b =
        fixture.place("test:cells", Pose::anchored(30, 100, 30));
    // A partial item contributes no whole-cell obstruction.
    const PlacedItemId book =
        fixture.place("test:book", Pose::freeAt({20.5, 100.0, 20.5}));

    const FullCellOverlay overlay = buildFullCellOverlay(fixture.placed);
    CHECK(overlay.contains({15, 100, 15}));
    CHECK(overlay.contains({30, 100, 30}));
    CHECK(!overlay.contains({16, 100, 15}));
    CHECK(overlay.columnTop(15, 15) == std::optional<int64_t>(100));
    CHECK(overlay.hasChunk({0, 6, 0}));
    // The two cells sit in different X/Z buckets, so each bucket owns one.
    CHECK(overlay.chunkCells({0, 6, 0}).size() == 1);
    CHECK(overlay.chunkCells({1, 6, 1}).size() == 1);

    // Save/restore rebuilds the same overlay from the same persistent records.
    const PlacedItemSnapshot snapshot = fixture.placed.snapshot();
    PlacedItemStore restored(&fixture.registry);
    restored.setWorldWrap(WorldWrap::fromRegions(2, 2));
    restored.restore(snapshot);
    const FullCellOverlay after = buildFullCellOverlay(restored);
    CHECK(std::ranges::equal(overlay.cells(), after.cells()));

    // Removing a record opens exactly its bucket; a partial record never did.
    CHECK(fixture.placed.remove(a));
    const FullCellOverlay removed = buildFullCellOverlay(fixture.placed);
    CHECK(!removed.contains({15, 100, 15}));
    const auto changed = changedFullCellChunks(overlay, removed);
    CHECK(std::ranges::find(changed, PlacedChunk{0, 6, 0}) != changed.end());
    CHECK(std::ranges::find(changed, PlacedChunk{1, 6, 1}) == changed.end());
    CHECK(book != 0);
    CHECK(b != 0);
}

TEST(full_cell_overlay_sky_columns_darken_below_and_clear) {
    const FullCellOverlay overlay(std::vector<WorldCell>{{2, 15, 3}});
    const sky::Column base = sky::scanColumn(20, 0, [](int y) {
        return voxel_light::Cell(y == 10 ? uint8_t(15) : uint8_t(0));
    });
    const sky::Column dark = applyFullCells(base, overlay, 2, 3);
    EQUAL(int(dark.direct(20)), 15, "above the item");
    EQUAL(int(dark.direct(15)), 15, "the full cell itself is lit");
    EQUAL(int(dark.direct(14)), 0, "below the full cell");
    EQUAL(int(dark.direct(11)), 0, "down to the ground");
    CHECK(dark != base);

    // A different column and a partial item leave the source column intact.
    CHECK(applyFullCells(base, overlay, 3, 3) == base);
    CHECK(applyFullCells(base, FullCellOverlay{}, 2, 3) == base);

    // Chunk-bucket application covers a cell on either side of a seam.
    const FullCellOverlay seam(
        std::vector<WorldCell>{{15, 30, 0}, {16, 30, 0}});
    const sky::Tile empty;
    const sky::Tile west = applyFullCells(empty, seam, 0, 0);
    const sky::Tile east = applyFullCells(empty, seam, 1, 0);
    EQUAL(int(west.direct(sky::Tile::index(15, 0), 29)), 0, "west seam");
    EQUAL(int(east.direct(sky::Tile::index(0, 0), 29)), 0, "east seam");
    EQUAL(int(west.direct(sky::Tile::index(14, 0), 29)), 15, "neighbour");
}

TEST(full_cell_overlay_sunlight_relights_when_removed) {
    test::SunlightFixture fixture;
    fixture.load({0, 0, 0});
    fixture.load({0, 1, 0});
    const int64_t y = test::SunlightFixture::BASE_Y + 24;
    std::vector<WorldCell> cells;
    cells.reserve(16 * 16);
    for (int z = 0; z < 16; ++z)
        for (int x = 0; x < 16; ++x) cells.push_back({x, y, z});
    auto overlay = std::make_shared<FullCellOverlay>(std::move(cells));
    fixture.chunks.setFullCells(overlay);
    fixture.light();
    fixture.expectSun(8, 25, 8, 15);
    fixture.expectSun(8, 24, 8, 15);
    fixture.expectSun(8, 23, 8, 0);
    fixture.expectSun(8, 0, 8, 0);

    fixture.chunks.setFullCells(nullptr);
    fixture.light();
    fixture.expectSun(8, 25, 8, 15);
    fixture.expectSun(8, 24, 8, 15);
    fixture.expectSun(8, 23, 8, 15);
}

TEST(full_cell_overlay_fluid_profile_closes_at_world_seams) {
    World world{};
    world.width = 2;
    world.height = 2;
    world.generatorVersion = WorldWrap::ZWrapGeneratorVersion;
    world.regions.resize(4);
    for (size_t i = 0; i < world.regions.size(); ++i) {
        world.regions[i] = test::regionAt(500);
        world.regions[i].coord = {unsigned(i % 2), unsigned(i / 2)};
    }
    world.reservoirs = std::make_shared<Reservoirs>(nullptr);

    test::Assets assets;
    LocationGenerator generator;
    ThreadPool pool{1};
    ChunkMesher mesher{assets};
    ChunkManager chunks(generator, pool, &mesher, world, &assets);

    auto overlay =
        std::make_shared<FullCellOverlay>(std::vector<WorldCell>{{0, 100, 0}});
    chunks.setFullCells(overlay);
    CHECK(chunks.fullCellAt(256, 100, 256));
    CHECK(chunks.fullCellAt(0, 100, 0));

    const auto profile = chunks.fluidProfileAt({256, 100, 256});
    CHECK(profile.has_value());
    CHECK(profile->capacity == 0.f);
    CHECK(profile->closed(Face::PosX));

    chunks.setFullCells(nullptr);
    CHECK(!chunks.fullCellAt(256, 100, 256));
    CHECK(!chunks.fluidProfileAt({256, 100, 256}).has_value());
}

TEST(full_cell_placement_rejects_unaccounted_liquid) {
    Fixture fixture("liquid_rejection");
    const items::ItemId item = fixture.makeItem("test:cells");
    PlacementRequest request;
    request.definition = "test:cells";
    request.item = item;
    request.pose = Pose::anchored(10, 100, 10);

    LiquidTerrain liquid;
    const PlacementResult blocked =
        previewPlacement(fixture.placed, liquid, request);
    CHECK(!blocked.valid);
    CHECK(blocked.failure == PlacementFailure::LiquidDisplacement);

    EmptyPlacementTerrain dry;
    const PlacementResult allowed =
        previewPlacement(fixture.placed, dry, request);
    CHECK(allowed.valid);
}
