#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "items/item_registry.hpp"
#include "items/item_store.hpp"
#include "serialization/file_io.hpp"
#include "test.hpp"
#include "world/placeables/loose_drops.hpp"
#include "world/placeables/picking.hpp"
#include "world/placeables/placed_item_store.hpp"
#include "world/placeables/placement.hpp"
#include "world/save/items_codec.hpp"
#include "world/topology/surface_topology.hpp"

using namespace anym;
using namespace anym::placeables;

namespace {

constexpr int64_t AtlasTiles = 128;

constexpr std::string_view Box2 = R"LUA(
local item = {
    api_version = 1,
    id = "test:box2",
    name = "item.test.box2.name",
    mass_kg = 2.0,
    carry_mode = "inventory",
    model = { path = "models/items/test_box2.glb" },
    placeable = {
        placement = "snapped",
        bounds = { min = { 0, 0, 0 }, max = { 2, 1, 2 } },
        collision = {
            {
                name = "body",
                min = { 0, 0, 0 },
                max = { 2, 1, 2 },
                support = "floor"
            }
        },
        full_cells = { { 0, 0, 0 }, { 1, 0, 0 } },
        support = { "floor" }
    },
    construction = {
        footprint = { x = 2, z = 2 },
        stages = { { id = "build", work = 1.0 } }
    }
}
return item
)LUA";

constexpr std::string_view Box1 = R"LUA(
local item = {
    api_version = 1,
    id = "test:box1",
    name = "item.test.box1.name",
    mass_kg = 1.0,
    carry_mode = "inventory",
    model = { path = "models/items/test_box1.glb" },
    placeable = {
        placement = "free",
        bounds = { min = { 0, 0, 0 }, max = { 1, 1, 1 } },
        collision = {
            {
                name = "body",
                min = { 0, 0, 0 },
                max = { 1, 1, 1 },
                support = "floor"
            }
        },
        support = { "floor" }
    }
}
return item
)LUA";

struct Scratch {
    explicit Scratch(std::string_view name) {
        root = std::filesystem::path(TEST_SCRATCH_DIR) /
               ("sphere_items_" + std::string(name));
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
    std::filesystem::path root;
};

struct Fixture {
    explicit Fixture(std::string_view name) : scratch(name), placed(&registry) {
        scratch.write("assets/data/items/box2.lua", Box2);
        scratch.write("assets/data/items/box1.lua", Box1);
        Json manifest = Json::object();
        manifest["item_scripts"] = Json::array(
            {"assets/data/items/box2.lua", "assets/data/items/box1.lua"});
        manifest["item_definitions"] = Json::array();
        FileIO::writeJson((scratch.root / "assets/definitions.json").string(),
                          manifest);
        registry.loadFromManifest(scratch.root / "assets/definitions.json",
                                  scratch.root);
        items.setRegistry(&registry);
        placed.setRegistry(&registry);
        placed.setTopology(SurfaceTopology::forSphere(AtlasTiles));
        drops.setRegistry(&registry);
        drops.setTopology(SurfaceTopology::forSphere(AtlasTiles));
    }

    items::ItemId makeItem(std::string_view key) {
        std::string error;
        const items::ItemId id = items.createItem(key, 1, {}, 0, &error);
        if (id == 0) throw std::runtime_error(error);
        return id;
    }

    PlacedItemId place(std::string_view key, Pose pose,
                       ConstructionPhase phase = ConstructionPhase::Complete) {
        PlacedItemInit init;
        init.definition = std::string(key);
        init.item = makeItem(key);
        init.pose = pose;
        init.phase = phase;
        std::string error;
        const PlacedItemId id = placed.create(std::move(init), &error);
        if (id == 0) throw std::runtime_error(error);
        return id;
    }

    Scratch scratch;
    items::ItemRegistry registry;
    items::ItemStore items;
    PlacedItemStore placed;
    LooseDropStore drops;
};

bool containsImage(const std::vector<PlacedItemImage>& images, PlacedItemId id,
                   SurfaceTurn turn) {
    return std::any_of(images.begin(), images.end(),
                       [&](const PlacedItemImage& image) {
                           return image.id == id && image.turn == turn;
                       });
}

bool containsResidency(const std::vector<ResidencyImage>& list, PlacedItemId id,
                       SurfaceTurn turn) {
    return std::any_of(list.begin(), list.end(),
                       [&](const ResidencyImage& entry) {
                           return entry.id == id && entry.turn == turn;
                       });
}

class FloorTerrain final : public PlacementTerrain {
   public:
    uint64_t revision() const override { return 7; }
    std::optional<bool> solidAt(int64_t, int64_t y, int64_t) const override {
        return y == 99;
    }
    std::optional<bool> liquidAt(int64_t, int64_t, int64_t) const override {
        return false;
    }
};

}  // namespace

TEST(sphere_item_side_midpoint_keeps_one_record_and_two_images) {
    Fixture fixture("images");
    const PlacedItemId id =
        fixture.place("test:box2", Pose::anchored(127, 100, 63));
    const WorldAabb area{{127, 100, 63}, {130, 102, 66}};

    const auto images = fixture.placed.images(area);
    CHECK(containsImage(images, id, SurfaceTurn::Identity));
    CHECK(containsImage(images, id, SurfaceTurn::Rotate180));
    // One saved object is returned once by an identity query.
    CHECK(fixture.placed.query(area) == std::vector<PlacedItemId>{id});
    CHECK(fixture.placed.recordMap().size() == 1);

    // The signed images live in distinct signed chunks but one canonical
    // record, and image residency is keyed by image rather than by chunk.
    const std::vector<PlacedChunk> chunks{{7, 6, 3}, {8, 6, 4}};
    const ImageResidency residency = fixture.placed.imageResidencyFor(chunks);
    CHECK(containsResidency(residency.presentation, id, SurfaceTurn::Identity));
    CHECK(
        containsResidency(residency.presentation, id, SurfaceTurn::Rotate180));
    CHECK(containsResidency(residency.collision, id, SurfaceTurn::Identity));
    CHECK(containsResidency(residency.collision, id, SurfaceTurn::Rotate180));
    CHECK(residency.presentation.size() == 2);

    // A Rotate180 image turns the free rotation, but snapped yaw is unchanged
    // in the saved record. The authored full cells stay canonical and unique.
    const FullCellSnapshot cells = fixture.placed.fullCellSnapshot();
    CHECK(cells.cells.size() == 2);
    CHECK((cells.cells[0].cell == WorldCell{127, 100, 63}));
    CHECK((cells.cells[1].cell == WorldCell{127, 100, 64}));
}

TEST(sphere_item_picking_and_placement_cross_the_seam) {
    Fixture fixture("place");
    FloorTerrain terrain;
    PlacementRequest request;
    request.definition = "test:box2";
    request.item = fixture.makeItem("test:box2");
    request.pose = Pose::anchored(127, 100, 63);
    const PlacementResult preview =
        previewPlacement(fixture.placed, terrain, request);
    CHECK(preview.valid);
    CHECK(preview.world_bounds.valid());
    // Saved pose is canonical; evaluation stays in the request chart.
    CHECK(preview.pose.snapped.x == 127);
    CHECK(preview.pose.snapped.z == 63);

    const PlacementResult committed =
        commitPlacement(fixture.placed, terrain, request);
    CHECK(committed.valid);
    const PlacedItemId id = committed.id;
    CHECK(fixture.placed.find(id) != nullptr);

    // Looking from either side finds the same record, through the required
    // image. The ray direction is the caller's unwrapped chart.
    const auto near =
        castPlacedItemRay(fixture.placed, {125.5, 100.5, 64.0}, {1, 0, 0}, 20);
    CHECK(near.has_value());
    CHECK(near->id == id);
    CHECK(near->turn == SurfaceTurn::Identity);

    const auto far =
        castPlacedItemRay(fixture.placed, {128.0, 100.5, 64.0}, {1, 0, 0}, 20);
    CHECK(far.has_value());
    CHECK(far->id == id);
}

TEST(sphere_item_free_pose_keeps_upper_alias_and_reflects_rotation) {
    Fixture fixture("alias");
    const Rotation yaw = yawRotation(0);
    const PlacedItemId id = fixture.place(
        "test:box1", Pose::freeAt({double(AtlasTiles), 100.0, 63.0}, yaw));
    const PlacedItemRecord* record = fixture.placed.find(id);
    CHECK(record != nullptr);
    CHECK(record->pose.free.position.x == double(AtlasTiles));
    CHECK(record->pose.free.position.z == 63.0);

    const Rotation halfYaw = yawRotation(0);
    const PlacedItemId other =
        fixture.place("test:box1", Pose::freeAt({127.5, 100.0, 63.5}, halfYaw));
    const auto images =
        fixture.placed.images(WorldAabb{{126, 100, 62}, {130, 102, 66}});
    const auto found = std::find_if(
        images.begin(), images.end(), [&](const PlacedItemImage& image) {
            return image.id == other && image.turn == SurfaceTurn::Rotate180;
        });
    CHECK(found != images.end());
    // yaw 0 rotated by pi has w = cos(pi/2) = 0, y = 1.
    CHECK(std::abs(found->pose.rotation.w) < 1e-9);
    CHECK(std::abs(found->pose.rotation.y - 1.0) < 1e-9);
}

TEST(sphere_item_reload_preserves_images_and_cells) {
    Fixture fixture("reload");
    const PlacedItemId id =
        fixture.place("test:box2", Pose::anchored(127, 100, 63));
    const WorldAabb area{{126, 100, 62}, {131, 102, 67}};
    const auto before = fixture.placed.images(area);
    const FullCellSnapshot beforeCells = fixture.placed.fullCellSnapshot();

    const Bytes bytes = items_codec::encode(fixture.items.snapshot(),
                                            fixture.placed.snapshot());
    const items_codec::File file = items_codec::decode(bytes);
    PlacedItemStore restored(&fixture.registry);
    restored.setTopology(SurfaceTopology::forSphere(AtlasTiles));
    restored.restore(file.placed);

    CHECK(restored.recordMap().size() == 1);
    CHECK(restored.images(area) == before);
    CHECK(restored.fullCellSnapshot() == beforeCells);
    CHECK(restored.query(area) == std::vector<PlacedItemId>{id});
}

TEST(sphere_loose_drop_keeps_one_body_per_signed_image) {
    Fixture fixture("drops");
    LooseDropInit init;
    init.item = fixture.makeItem("test:box1");
    init.definition = "test:box1";
    init.pose = FreePose{{127.5, 100.0, 63.5}, yawRotation(0)};
    std::string error;
    const LooseDropId id = fixture.drops.create(std::move(init), &error);
    CHECK(id != 0);

    const WorldAabb area{{126, 99, 62}, {131, 102, 67}};
    const auto images = fixture.drops.images(area);
    CHECK(std::any_of(
        images.begin(), images.end(), [&](const LooseDropImage& image) {
            return image.id == id && image.turn == SurfaceTurn::Identity;
        }));
    CHECK(std::any_of(
        images.begin(), images.end(), [&](const LooseDropImage& image) {
            return image.id == id && image.turn == SurfaceTurn::Rotate180;
        }));
    CHECK(fixture.drops.query(area) == std::vector<LooseDropId>{id});

    // Canonicalizing a settled image is idempotent: the saved drop is one
    // record and never becomes a second item.
    const LooseDropImage& rotated = *std::find_if(
        images.begin(), images.end(), [&](const LooseDropImage& image) {
            return image.turn == SurfaceTurn::Rotate180;
        });
    const FreePose canonical = fixture.drops.canonicalPose(rotated.pose);
    const FreePose again = fixture.drops.canonicalPose(canonical);
    CHECK(std::abs(canonical.position.x - again.position.x) < 1e-9);
    CHECK(std::abs(canonical.position.z - again.position.z) < 1e-9);
}

TEST(sphere_item_snapped_yaw_round_trips_an_image_turn) {
    Fixture fixture("yaw");
    const PlacedItemId id =
        fixture.place("test:box2", Pose::anchored(129, 100, 64, 1));
    const PlacedItemRecord* record = fixture.placed.find(id);
    CHECK(record != nullptr);
    // x = N + 1 canonicalizes through the joint integer rule and gains the
    // two quarter turns. The saved pose is canonical; drawing adds them back.
    CHECK(record->pose.snapped.x == 127);
    CHECK(record->pose.snapped.z == 64);
    CHECK(record->pose.snapped.yaw == 3);

    const auto image = fixture.placed.nearestImage(id, 130, 64);
    CHECK(image.has_value());
    CHECK(image->turn == SurfaceTurn::Rotate180);
    // Effective image yaw is the original quarter turn.
    const double angle =
        2.0 * std::atan2(image->pose.rotation.y, image->pose.rotation.w);
    CHECK(std::abs(std::remainder(angle - 3.14159265358979323846 * 0.5,
                                  2.0 * 3.14159265358979323846)) < 1e-9);
}

TEST(sphere_item_south_corner_is_one_record_across_images) {
    Fixture fixture("corner");
    const PlacedItemId id =
        fixture.place("test:box2", Pose::anchored(127, 100, 127));
    // The canonical South corner and its opposite image are one saved object
    // and one set of canonical full cells.
    const WorldAabb corner{{126, 100, 126}, {130, 102, 130}};
    CHECK(fixture.placed.query(corner) == std::vector<PlacedItemId>{id});
    const auto images = fixture.placed.images(corner);
    CHECK(!images.empty());
    CHECK(std::all_of(
        images.begin(), images.end(),
        [&](const PlacedItemImage& image) { return image.id == id; }));

    const WorldAabb opposite{{-2, 100, -2}, {2, 102, 2}};
    CHECK(fixture.placed.query(opposite) == std::vector<PlacedItemId>{id});
    CHECK(!fixture.placed.images(opposite).empty());
    CHECK(fixture.placed.recordMap().size() == 1);
    CHECK(fixture.placed.fullCellSnapshot().cells.size() == 2);
}

TEST(sphere_item_support_resolves_the_rotated_supporter_image) {
    Fixture fixture("support");
    FloorTerrain terrain;
    PlacementRequest supporter;
    supporter.definition = "test:box2";
    supporter.item = fixture.makeItem("test:box2");
    supporter.pose = Pose::anchored(127, 100, 63);
    const PlacementResult base =
        commitPlacement(fixture.placed, terrain, supporter);
    CHECK(base.valid);

    // The supporter's top is y = 101. The dependent's bottom sits on it. The
    // support query sees each required signed image and records the supporter
    // once by ID.
    PlacementRequest dependent;
    dependent.definition = "test:box1";
    dependent.item = fixture.makeItem("test:box1");
    dependent.pose = Pose::freeAt({128, 101, 64});
    const PlacementResult result =
        previewPlacement(fixture.placed, terrain, dependent);
    CHECK(result.valid);
    CHECK(result.support.kind == items::SupportKind::Floor);
    CHECK(result.support.supporter == base.id);
}
