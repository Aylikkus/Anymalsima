#include <algorithm>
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
#include <vector>

#include "items/item_registry.hpp"
#include "items/item_store.hpp"
#include "serialization/file_io.hpp"
#include "test.hpp"
#include "world/placeables/placed_item_store.hpp"
#include "world/save/items_codec.hpp"
#include "world/save/placeables_codec.hpp"
#include "world/save/save_catalog.hpp"

using namespace anym;
using namespace anym::placeables;

namespace {

struct Scratch {
    explicit Scratch(std::string_view name) {
        root = std::filesystem::path(TEST_SCRATCH_DIR) /
               ("placeables_" + std::string(name));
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

constexpr std::string_view SmallItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:small",
    name = "item.test.small.name",
    mass_kg = 1.0,
    carry_mode = "inventory",
    model = { path = "models/items/test_small.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { 0, 0, 0 }, max = { 1, 1, 1 } },
        collision = { { name = "body", min = { 0, 0, 0 }, max = { 1, 1, 1 } } },
        support = { "floor" }
    }
}
return item
)LUA";

constexpr std::string_view SeamItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:seam",
    name = "item.test.seam.name",
    mass_kg = 5.0,
    carry_mode = "two_handed",
    model = { path = "models/items/test_seam.glb" },
    placeable = {
        placement = "snapped",
        bounds = { min = { 0, 0, 0 }, max = { 2, 1, 2 } },
        collision = { { name = "body", min = { 0, 0, 0 }, max = { 2, 1, 2 } } },
        support = { "floor" }
    },
    construction = {
        footprint = { x = 2, z = 2 },
        stages = { { id = "build", work = 2.0 } }
    }
}
return item
)LUA";

constexpr std::string_view LargeItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:large",
    name = "item.test.large.name",
    mass_kg = 500.0,
    carry_mode = "two_handed",
    model = { path = "models/items/test_large.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { 0, 0, 0 }, max = { 16, 16, 16 } },
        collision = {
            { name = "body", min = { 0, 0, 0 }, max = { 16, 16, 16 } }
        }
    },
    construction = {
        footprint = { x = 16, z = 16 },
        stages = { { id = "frame", work = 64.0 } }
    }
}
return item
)LUA";

constexpr std::string_view SnappedCellsItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:cells",
    name = "item.test.cells.name",
    mass_kg = 2.0,
    carry_mode = "inventory",
    model = { path = "models/items/test_cells.glb" },
    placeable = {
        placement = "snapped",
        bounds = { min = { 0, 0, 0 }, max = { 2, 2, 2 } },
        collision = { { name = "body", min = { 0, 0, 0 }, max = { 2, 2, 2 } } },
        full_cells = { { 0, 0, 0 }, { 1, 0, 0 }, { 1, 0, 1 } }
    },
    construction = {
        footprint = { x = 2, z = 2 },
        stages = { { id = "build", work = 1.0 } }
    }
}
return item
)LUA";

constexpr std::string_view FreeCellsItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:freecells",
    name = "item.test.freecells.name",
    mass_kg = 2.0,
    carry_mode = "inventory",
    model = { path = "models/items/test_freecells.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { 0, 0, 0 }, max = { 2, 2, 2 } },
        collision = { { name = "body", min = { 0, 0, 0 }, max = { 2, 2, 2 } } },
        full_cells = { { 0, 0, 0 }, { 1, 0, 0 }, { 1, 0, 1 } }
    },
    construction = {
        footprint = { x = 2, z = 2 },
        stages = { { id = "build", work = 1.0 } }
    }
}
return item
)LUA";

struct Fixture {
    explicit Fixture(std::string_view name) : scratch(name), placed(&registry) {
        scratch.write("assets/data/items/small.lua", SmallItem);
        scratch.write("assets/data/items/seam.lua", SeamItem);
        scratch.write("assets/data/items/large.lua", LargeItem);
        scratch.write("assets/data/items/cells.lua", SnappedCellsItem);
        scratch.write("assets/data/items/freecells.lua", FreeCellsItem);
        scratch.manifest({
            "assets/data/items/small.lua",
            "assets/data/items/seam.lua",
            "assets/data/items/large.lua",
            "assets/data/items/cells.lua",
            "assets/data/items/freecells.lua",
        });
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

    PlacedItemId place(std::string_view key, Pose pose,
                       ConstructionPhase phase = ConstructionPhase::Complete,
                       items::ItemId item = 0, ConstructionSite site = {}) {
        if (item == 0) item = makeItem(key);
        PlacedItemInit init;
        init.definition = std::string(key);
        init.item = item;
        init.pose = pose;
        init.phase = phase;
        init.construction = std::move(site);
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

Rotation axisAngle(Vec3d axis, double radians) {
    const double length =
        std::sqrt(axis.x * axis.x + axis.y * axis.y + axis.z * axis.z);
    if (!(length > 0)) return {};
    axis.x /= length;
    axis.y /= length;
    axis.z /= length;
    const double s = std::sin(radians * 0.5);
    return {axis.x * s, axis.y * s, axis.z * s, std::cos(radians * 0.5)};
}

bool contains(const std::vector<PlacedItemId>& list, PlacedItemId id) {
    return std::find(list.begin(), list.end(), id) != list.end();
}

std::vector<PlacedItemId> one(PlacedItemId id) { return {id}; }

void expectCodecRejected(const Bytes& bytes, std::string_view context) {
    try {
        (void)items_codec::decode(bytes);
    } catch (const SerializationError&) {
        return;
    }
    throw std::runtime_error(std::string(context) +
                             ": corrupt items.dat was accepted");
}

}  // namespace

TEST(placeable_snapped_free_seam_queries) {
    Fixture fixture("seams");
    const PlacedItemId chunkId = fixture.place(
        "test:seam", Pose::anchored(15, 100, 15), ConstructionPhase::Complete);
    CHECK(fixture.placed.queryChunk(0, 6, 0) == one(chunkId));
    CHECK(fixture.placed.queryChunk(1, 6, 0) == one(chunkId));
    CHECK(fixture.placed.queryChunk(0, 6, 1) == one(chunkId));
    CHECK(fixture.placed.queryChunk(1, 6, 1) == one(chunkId));
    CHECK(fixture.placed.queryChunk(2, 6, 2).empty());
    CHECK(
        fixture.placed.query(WorldAabb{{15, 100, 15}, {17, 101, 17}}).size() ==
        1);

    // Region seam at x = 128 in a two-region world.
    const PlacedItemId regionId = fixture.place(
        "test:seam", Pose::anchored(127, 100, 10), ConstructionPhase::Complete);
    const auto region0 = fixture.placed.queryRegion(0, 0);
    CHECK(contains(region0, chunkId));
    CHECK(contains(region0, regionId));
    CHECK(region0.size() == 2);
    CHECK(fixture.placed.queryRegion(1, 0) == one(regionId));

    // X and Z wrap: canonical images sit on both sides of the seam.
    const PlacedItemId xId = fixture.place(
        "test:seam", Pose::anchored(255, 100, 10), ConstructionPhase::Complete);
    CHECK(contains(fixture.placed.queryChunk(15, 6, 0), xId));
    CHECK(contains(fixture.placed.queryChunk(0, 6, 0), xId));
    const PlacedItemId zId = fixture.place(
        "test:seam", Pose::anchored(10, 100, 255), ConstructionPhase::Complete);
    CHECK(contains(fixture.placed.queryChunk(0, 6, 15), zId));
    CHECK(contains(fixture.placed.queryChunk(0, 6, 0), zId));

    // Every query returns each covered ID exactly once, even where records
    // share chunk buckets across several seams.
    const auto all =
        fixture.placed.query(WorldAabb{{0, 0, 0}, {256, 1024, 256}});
    CHECK(all.size() == 4);
    for (PlacedItemId id : all)
        CHECK(std::count(all.begin(), all.end(), id) == 1);
}

TEST(placeable_rotated_free_touches_many_chunks) {
    Fixture fixture("rotated");
    const Rotation rotation = axisAngle({0, 1, 0}, 0.7853981633974483);
    const items::ItemDefinition* large = fixture.registry.find("test:large");
    CHECK(large != nullptr);
    CHECK(large->valid);
    CHECK(large->placeable.has_value());
    CHECK(large->placeable->bounds.has_value());
    const PlacedItemId id =
        fixture.place("test:large", Pose::freeAt({-5, 100, -5}, rotation),
                      ConstructionPhase::Complete);
    CHECK(fixture.placed.worldBounds(id).has_value());
    const auto chunks = fixture.placed.coveredChunks(id);
    CHECK(chunks.size() > 8);
    CHECK(std::set<placeables::PlacedChunk>(chunks.begin(), chunks.end())
              .size() == chunks.size());
    for (const placeables::PlacedChunk& chunk : chunks) {
        const auto found = fixture.placed.queryChunk(chunk);
        CHECK(found == one(id));
    }
    const Residency residency = fixture.placed.residencyFor(
        std::span<const placeables::PlacedChunk>(chunks));
    CHECK(residency.presentation == one(id));
    CHECK(residency.collision == one(id));
}

TEST(placeable_construction_site_reserves_without_collision) {
    Fixture fixture("construction");
    ConstructionSite site;
    site.work_completed = 0.5;
    site.delivered.push_back({"core:wood", 2});
    const PlacedItemId blueprint =
        fixture.place("test:seam", Pose::anchored(10, 100, 10),
                      ConstructionPhase::Blueprint, 0, site);
    const PlacedItemRecord* record = fixture.placed.find(blueprint);
    CHECK(record != nullptr);
    CHECK(!record->active());
    CHECK(record->construction.work_completed == 0.5);

    // The reserved footprint still blocks another placement query.
    CHECK(fixture.placed.queryChunk(0, 6, 0) == one(blueprint));
    const std::vector<placeables::PlacedChunk> chunks = {{0, 6, 0}};
    const Residency before = fixture.placed.residencyFor(
        std::span<const placeables::PlacedChunk>(chunks));
    CHECK(before.presentation == one(blueprint));
    CHECK(before.collision.empty());
    CHECK(before.full_cells.empty());

    std::string error;
    CHECK(fixture.placed.setConstructionPhase(
        blueprint, ConstructionPhase::Complete, &error));
    const Residency after = fixture.placed.residencyFor(
        std::span<const placeables::PlacedChunk>(chunks));
    CHECK(after.presentation == one(blueprint));
    CHECK(after.collision == one(blueprint));
}

TEST(placeable_full_cell_snapshot_tracks_revision) {
    Fixture fixture("cells");
    const PlacedItemId snapped = fixture.place(
        "test:cells", Pose::anchored(10, 100, 10), ConstructionPhase::Complete);
    FullCellSnapshot cells = fixture.placed.fullCellSnapshot();
    CHECK(cells.revision == fixture.placed.revision());
    CHECK(cells.cells.size() == 3);
    CHECK((cells.cells[0] == FullCell{WorldCell{10, 100, 10}, snapped}));
    CHECK((cells.cells[1] == FullCell{WorldCell{11, 100, 10}, snapped}));
    CHECK((cells.cells[2] == FullCell{WorldCell{11, 100, 11}, snapped}));

    // A free pose contributes only when it is grid-aligned.
    const uint64_t beforeFree = fixture.placed.revision();
    const PlacedItemId free = fixture.place(
        "test:freecells", Pose::freeAt({20, 100, 20}, yawRotation(1)),
        ConstructionPhase::Complete);
    cells = fixture.placed.fullCellSnapshot();
    CHECK(cells.cells.size() == 6);
    CHECK(cells.revision > beforeFree);
    CHECK(contains(fixture.placed.queryChunk(1, 6, 1), free));

    std::string error;
    CHECK(fixture.placed.updatePose(
        free, Pose::freeAt({20.25, 100, 20}, yawRotation(1)), &error));
    CHECK(fixture.placed.fullCellSnapshot().cells.size() == 3);

    const uint64_t beforeRemove = fixture.placed.revision();
    CHECK(fixture.placed.remove(snapped));
    CHECK(fixture.placed.fullCellSnapshot().cells.empty());
    CHECK(fixture.placed.revision() > beforeRemove);
}

TEST(placeable_unload_reload_is_stable) {
    Fixture fixture("reload");
    const PlacedItemId snapped =
        fixture.place("test:seam", Pose::anchored(255, 100, 255),
                      ConstructionPhase::Complete);
    const Rotation rotation = axisAngle({1, 0, 1}, 0.6);
    const PlacedItemId free = fixture.place(
        "test:large", Pose::freeAt({30.5, 90.25, 40.75}, rotation),
        ConstructionPhase::Complete);
    const PlacedItemId blueprint = fixture.place(
        "test:cells", Pose::anchored(20, 80, 20), ConstructionPhase::Blueprint);
    std::string error;
    CHECK(fixture.placed.setLinks(free, snapped, "top", 0, "", &error));

    const PlacedItemSnapshot saved = fixture.placed.snapshot();
    const Bytes encoded = items_codec::encode(fixture.items.snapshot(), saved);
    const items_codec::File file = items_codec::decode(encoded);
    CHECK(file.placed == saved);

    PlacedItemStore restored(&fixture.registry);
    restored.setWorldWrap(fixture.placed.worldWrap());
    restored.restore(file.placed);
    CHECK(restored.snapshot() == saved);
    CHECK(restored.queryChunk(15, 6, 15) == one(snapped));
    CHECK(restored.worldBounds(free) == fixture.placed.worldBounds(free));
    CHECK(restored.find(free)->support == snapped);
    CHECK(restored.fullCellSnapshot() == fixture.placed.fullCellSnapshot());
    CHECK(restored.find(blueprint)->phase == ConstructionPhase::Blueprint);

    // An unknown saved definition is preserved but cannot be queried.
    PlacedItemSnapshot unknown;
    PlacedItemRecord record;
    record.id = 1;
    record.item = 999;
    record.definition = "gone:removed";
    record.pose = Pose::freeAt({1, 2, 3});
    record.revision = 1;
    unknown.records.push_back(record);
    PlacedItemStore missing(&fixture.registry);
    missing.setWorldWrap(fixture.placed.worldWrap());
    missing.restore(unknown);
    CHECK(missing.find(1) != nullptr);
    CHECK(missing.worldBounds(1) == std::nullopt);
    CHECK(missing.queryColumn(0, 0).empty());
    CHECK(missing.snapshot().records[0].definition == "gone:removed");
}

TEST(placeable_codec_rejects_malformed_data) {
    Fixture fixture("codec");
    const PlacedItemId id = fixture.place("test:seam", Pose::anchored(1, 2, 3));
    const PlacedItemSnapshot valid = fixture.placed.snapshot();

    // Missing sections decode as empty stores.
    const items_codec::File empty =
        items_codec::decode(SectionContainer{}.encode());
    CHECK(empty.store.items.empty());
    CHECK(empty.placed.records.empty());

    // Duplicate IDs and non-finite rotations are rejected before writing.
    {
        PlacedItemSnapshot duplicate = valid;
        duplicate.records.push_back(duplicate.records.front());
        try {
            (void)placeables_codec::encode(duplicate);
            throw std::runtime_error("duplicate placed ids accepted");
        } catch (const SerializationError&) {
        }
    }
    {
        PlacedItemSnapshot broken = valid;
        broken.records.front().pose.mode = items::PlacementMode::Free;
        broken.records.front().pose.free.rotation.x =
            std::numeric_limits<double>::quiet_NaN();
        try {
            (void)placeables_codec::encode(broken);
            throw std::runtime_error("non-finite rotation accepted");
        } catch (const SerializationError&) {
        }
    }

    // Unsupported PLAC version and trailing payload.
    {
        SectionContainer container;
        container.put("PLAC", 3, placeables_codec::encode(valid));
        expectCodecRejected(container.encode(), "PLAC version 3");
    }
    {
        Bytes payload = placeables_codec::encode(valid);
        payload.push_back(std::byte{0});
        try {
            (void)placeables_codec::decode(payload);
            throw std::runtime_error("trailing PLAC accepted");
        } catch (const SerializationError&) {
        }
    }
    CHECK(fixture.placed.find(id) != nullptr);
}

TEST(placeable_save_catalog_roundtrip) {
    const std::filesystem::path root =
        std::filesystem::path(TEST_SCRATCH_DIR) / "placeable_save_catalog";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    SaveSlot slot;
    slot.directory = root;

    CHECK(save_catalog::readItems(slot).placed.records.empty());

    Fixture fixture("catalog");
    const PlacedItemId id =
        fixture.place("test:seam", Pose::anchored(127, 100, 1));
    SectionContainer legacy;
    const auto old = fixture.placed.snapshot();
    legacy.put("PLAC", 1, placeables_codec::encode(old));
    CHECK(items_codec::decode(legacy.encode()).placed == old);

    auto centered = Pose::anchored(127, 100, 1);
    centered.snapped.halfSteps = 3;
    CHECK(fixture.placed.updatePose(id, centered));
    save_catalog::writeItems(slot, fixture.items.snapshot(),
                             fixture.placed.snapshot());
    const items_codec::File loaded = save_catalog::readItems(slot);
    CHECK(loaded.store == fixture.items.snapshot());
    CHECK(loaded.placed == fixture.placed.snapshot());
    PlacedItemStore restored(&fixture.registry);
    restored.setWorldWrap(fixture.placed.worldWrap());
    restored.restore(loaded.placed);
    CHECK(restored.queryRegion(0, 0) == one(id));
    CHECK(restored.queryRegion(1, 0) == one(id));
    std::filesystem::remove_all(root);
}
