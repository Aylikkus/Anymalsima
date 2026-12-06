#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "items/item_registry.hpp"
#include "items/item_store.hpp"
#include "serialization/file_io.hpp"
#include "test.hpp"
#include "world/placeables/composites.hpp"
#include "world/placeables/loose_drops.hpp"
#include "world/placeables/support_loss.hpp"
#include "world/save/items_codec.hpp"

using namespace anym;
using namespace anym::placeables;

namespace {

using Cell = std::tuple<int64_t, int64_t, int64_t>;

struct FakeTerrain final : PlacementTerrain {
    std::vector<Cell> solids;

    uint64_t revision() const override { return 1; }

    std::optional<bool> solidAt(int64_t x, int64_t y,
                                int64_t z) const override {
        return std::find(solids.begin(), solids.end(), Cell{x, y, z}) !=
               solids.end();
    }
};

struct Scratch {
    explicit Scratch(std::string_view name) {
        root = std::filesystem::path(TEST_SCRATCH_DIR) /
               ("composite_" + std::string(name));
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

constexpr std::string_view FrameItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:frame",
    name = "item.test.frame.name",
    mass_kg = 12.0,
    carry_mode = "inventory",
    tags = { "cart" },
    model = { path = "models/items/frame.glb" },
    placeable = {
        placement = "snapped",
        bounds = { min = { 0, 0, 0 }, max = { 1.0, 1.0, 1.0 } },
        collision = { { name = "body", min = { 0, 0, 0 },
                        max = { 1.0, 1.0, 1.0 } } },
        support = { "floor" }
    },
    composite = {
        group = "test:cart_group",
        parts = {
            { id = "frame", item = "test:frame", anchor = true },
            { id = "wheel", item = "test:wheel", offset = { 1, 0, 0 } },
            { id = "seat", item = "test:seat", offset = { 0, 0, 1 },
              required = false }
        },
        capabilities = {
            { kind = "interaction", action = "test:inspect",
              requires = { "frame" } },
            { kind = "interaction", action = "test:drive",
              requires = { "frame", "wheel" } },
            { kind = "interaction", action = "test:sit",
              requires = { "frame", "seat" } },
            { kind = "interaction", action = "test:assemble" }
        }
    }
}
return item
)LUA";

constexpr std::string_view WheelItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:wheel",
    name = "item.test.wheel.name",
    mass_kg = 2.0,
    carry_mode = "inventory",
    tags = { "cart" },
    model = { path = "models/items/wheel.glb" },
    placeable = {
        placement = "snapped",
        bounds = { min = { 0, 0, 0 }, max = { 1.0, 1.0, 1.0 } },
        collision = { { name = "body", min = { 0, 0, 0 },
                        max = { 1.0, 1.0, 1.0 } } },
        support = { "floor" }
    }
}
return item
)LUA";

constexpr std::string_view SeatItem = R"LUA(
local item = {
    api_version = 1,
    id = "test:seat",
    name = "item.test.seat.name",
    mass_kg = 1.0,
    carry_mode = "inventory",
    tags = { "cart" },
    model = { path = "models/items/seat.glb" },
    placeable = {
        placement = "snapped",
        bounds = { min = { 0, 0, 0 }, max = { 1.0, 1.0, 1.0 } },
        collision = { { name = "body", min = { 0, 0, 0 },
                        max = { 1.0, 1.0, 1.0 } } },
        support = { "floor" }
    }
}
return item
)LUA";

struct Fixture {
    explicit Fixture(std::string_view name) : scratch(name), store(&registry) {
        scratch.write("assets/data/items/frame.lua", FrameItem);
        scratch.write("assets/data/items/wheel.lua", WheelItem);
        scratch.write("assets/data/items/seat.lua", SeatItem);
        scratch.manifest({"assets/data/items/frame.lua",
                          "assets/data/items/wheel.lua",
                          "assets/data/items/seat.lua"});
        registry.loadFromManifest(scratch.root / "assets/definitions.json",
                                  scratch.root);
        items.setRegistry(&registry);
        store.setRegistry(&registry);
        store.setWorldWrap(WorldWrap::fromRegions(2, 2));
        // The anchor sits on the last tile before the X/Z seam; the wheel lands
        // one tile into the wrapped side.
        terrain.solids.push_back(Cell{255, -1, 0});
        terrain.solids.push_back(Cell{0, -1, 0});
        terrain.solids.push_back(Cell{255, -1, 1});
    }

    items::ItemId create(std::string_view definition) {
        std::string error;
        const items::ItemId item =
            items.createItem(definition, 1, {}, 1, &error);
        if (item == 0) throw std::runtime_error(error);
        return item;
    }

    CompositePlacementRequest request(Pose pose = Pose::anchored(255, 0, 0)) {
        CompositePlacementRequest result;
        result.definition = "test:frame";
        result.pose = pose;
        result.owner = 1;
        result.items = {create("test:frame"), create("test:wheel"),
                        create("test:seat")};
        return result;
    }

    Scratch scratch;
    items::ItemRegistry registry;
    items::ItemStore items;
    PlacedItemStore store;
    LooseDropStore drops;
    FakeTerrain terrain;
};

std::vector<std::string> activeActions(const CompositeGroupState& state) {
    std::vector<std::string> actions;
    for (const items::Capability* capability : state.activeCapabilities())
        if (capability && !capability->action.empty())
            actions.push_back(capability->action);
    return actions;
}

bool containsAction(const std::vector<std::string>& actions,
                    std::string_view action) {
    return std::find(actions.begin(), actions.end(), action) != actions.end();
}

}  // namespace

TEST(composite_definition_parses_group_parts_and_capabilities) {
    Fixture fixture("definition");
    const items::ItemDefinition* frame = fixture.registry.find("test:frame");
    CHECK(frame != nullptr);
    CHECK(frame->valid);
    CHECK(frame->composite.has_value());
    CHECK(frame->composite->group == "test:cart_group");
    CHECK(frame->composite->parts.size() == 3);
    CHECK(frame->composite->parts[0].anchor);
    CHECK(frame->composite->parts[1].item == "test:wheel");
    CHECK(frame->composite->parts[2].required == false);
    CHECK(frame->composite->capabilities.size() == 4);
    CHECK(frame->composite->capabilities[1].required_parts.size() == 2);

    // Composite actions are part of the same native action catalog an NPC
    // queries; no script or model is needed.
    const auto actions = fixture.registry.findActions("test:drive");
    CHECK(!actions.empty());
    CHECK(actions.front()->item == "test:frame");

    // The anchor is a real item at the zero local pose. A second anchor or a
    // foreign anchor item is rejected.
    constexpr std::string_view bad = R"LUA(
    local item = {
        api_version = 1, id = "test:bad", name = "item.test.bad.name",
        mass_kg = 1.0, carry_mode = "inventory",
        model = { path = "models/items/bad.glb" },
        placeable = { placement = "snapped",
            bounds = { min = { 0, 0, 0 }, max = { 1, 1, 1 } },
            collision = { { name = "body", min = { 0, 0, 0 },
                            max = { 1, 1, 1 } } } },
        composite = { group = "test:bad_group", parts = {
            { id = "a", item = "test:bad", anchor = true, offset = { 1, 0, 0 } }
        } }
    }
    return item
    )LUA";
    Fixture badFixture("bad_definition");
    badFixture.scratch.write("assets/data/items/bad.lua", bad);
    badFixture.scratch.manifest({"assets/data/items/bad.lua"});
    items::ItemRegistry badRegistry;
    badRegistry.loadFromManifest(
        badFixture.scratch.root / "assets/definitions.json",
        badFixture.scratch.root);
    CHECK(!badRegistry.find("test:bad")->valid);
}

TEST(composite_pose_resolution_covers_snapped_and_free_parts) {
    Fixture fixture("poses");
    const items::ItemDefinition* frame = fixture.registry.find("test:frame");
    const items::ItemDefinition* wheel = fixture.registry.find("test:wheel");
    const auto& parts = frame->composite->parts;

    const CompositePoseResult snapped = resolveCompositePartPose(
        *frame, parts[1], *wheel, Pose::anchored(10, 2, 20, 1));
    CHECK(snapped.ok);
    CHECK(snapped.pose.mode == items::PlacementMode::Snapped);
    // Local +X rotated by one quarter turn becomes -Z.
    CHECK(snapped.pose.snapped.x == 10);
    CHECK(snapped.pose.snapped.y == 2);
    CHECK(snapped.pose.snapped.z == 19);
    CHECK(snapped.pose.snapped.yaw == 1);

    // Half-tile local offsets accumulate with half-tile anchors and wrap the
    // fractional bits instead of losing them.
    items::CompositePartDefinition half = parts[1];
    half.offset = {0.5, 0.0, 0.0};
    Pose anchor = Pose::anchored(4, 0, 4, 1);
    anchor.snapped.halfSteps = 1;
    const CompositePoseResult combined =
        resolveCompositePartPose(*frame, half, *wheel, anchor);
    CHECK(combined.ok);
    CHECK(combined.pose.snapped.x == 4);
    CHECK(combined.pose.snapped.z == 3);
    CHECK((combined.pose.snapped.halfSteps & 2) != 0);

    // A free part follows the anchor rotation and accepts continuous offsets.
    items::ItemDefinition freeWheel = *wheel;
    freeWheel.placeable->mode = items::PlacementMode::Free;
    items::CompositePartDefinition freePart = parts[1];
    freePart.offset = {2.0, 0.5, 0.0};
    freePart.yaw = 1;
    const Pose freeAnchor = Pose::freeAt({3.0, 1.0, 5.0}, yawRotation(1));
    const CompositePoseResult free =
        resolveCompositePartPose(*frame, freePart, freeWheel, freeAnchor);
    CHECK(free.ok);
    CHECK(free.pose.mode == items::PlacementMode::Free);
    CHECK(std::abs(free.pose.free.position.x - 3.0) < 1e-9);
    CHECK(std::abs(free.pose.free.position.y - 1.5) < 1e-9);
    CHECK(std::abs(free.pose.free.position.z - 3.0) < 1e-9);
}

TEST(composite_placement_is_atomic_and_seam_safe) {
    Fixture fixture("placement");
    CompositePlacementRequest request = fixture.request();

    // A missing floor under the wheel rejects the whole group; no anchor or
    // sibling record is left behind.
    fixture.terrain.solids.erase(
        std::remove(fixture.terrain.solids.begin(),
                    fixture.terrain.solids.end(), Cell{0, -1, 0}),
        fixture.terrain.solids.end());
    const CompositePlacementResult rejected =
        commitCompositePlacement(fixture.store, fixture.terrain, request);
    CHECK(!rejected.ok);
    CHECK(rejected.failure == PlacementFailure::UnsupportedFloor);
    CHECK(rejected.reason.find("wheel") != std::string::npos);
    CHECK(fixture.store.records().empty());

    fixture.terrain.solids.push_back(Cell{0, -1, 0});
    const CompositePlacementResult placed =
        commitCompositePlacement(fixture.store, fixture.terrain, request);
    CHECK(placed.ok);
    CHECK(placed.parts.size() == 3);
    CHECK(placed.anchor == placed.parts[0]);
    CHECK(fixture.store.records().size() == 3);

    // One group identity: each sibling resolves to the anchor, and the anchor
    // is not mistaken for a part.
    CHECK(compositeAnchor(fixture.store, placed.parts[1]) == placed.anchor);
    CHECK(compositeAnchor(fixture.store, placed.parts[2]) == placed.anchor);
    const PlacedItemRecord* wheel = fixture.store.find(placed.parts[1]);
    CHECK(wheel->definition == "test:wheel");
    CHECK(wheel->composite == placed.anchor);
    CHECK(wheel->composite_part == "wheel");
    // The wheel wrapped to canonical X = 0 while staying linked to the anchor.
    CHECK(wheel->pose.snapped.x == 0);
    CHECK(fixture.store.find(placed.anchor)->pose.snapped.x == 255);

    // Seam queries find each part exactly once across both chunk and region
    // seams; residency has no duplicate IDs.
    const std::vector<PlacedItemId> atSeam =
        fixture.store.query(WorldAabb{{254.0, -1.0, -1.0}, {257.0, 2.0, 3.0}});
    CHECK(atSeam.size() == 3);
    CHECK(std::count(atSeam.begin(), atSeam.end(), placed.anchor) == 1);
    CHECK(std::count(atSeam.begin(), atSeam.end(), placed.parts[1]) == 1);
    // The assembly crosses the region seam: the anchor and seat stay in region
    // 1 while the wrapped wheel is found in region 0.
    const std::vector<PlacedItemId> regionZero =
        fixture.store.queryRegion(0, 0);
    const std::vector<PlacedItemId> regionOne = fixture.store.queryRegion(1, 0);
    CHECK(regionZero.size() == 1);
    CHECK(regionZero[0] == placed.parts[1]);
    CHECK(regionOne.size() == 2);
    CHECK(std::count(regionOne.begin(), regionOne.end(), placed.anchor) == 1);
    CHECK(std::count(regionOne.begin(), regionOne.end(), placed.parts[2]) == 1);
    const std::array<PlacedChunk, 4> chunks{
        {{15, 0, 0}, {0, 0, 0}, {0, 0, 0}, {1, 0, 0}}};
    const Residency residency = fixture.store.residencyFor(chunks);
    CHECK(residency.presentation.size() == 3);
    CHECK(std::count(residency.presentation.begin(),
                     residency.presentation.end(), placed.anchor) == 1);

    // A sibling overlap is an authoring error and rolls the group back.
    const CompositePlacementRequest overlapFixture =
        fixture.request(Pose::anchored(100, 0, 100));
    CompositePlacementRequest overlapping = overlapFixture;
    fixture.terrain.solids.push_back(Cell{100, -1, 100});
    fixture.terrain.solids.push_back(Cell{101, -1, 100});
    fixture.terrain.solids.push_back(Cell{100, -1, 101});
    // Manually place a block at the wheel's future footprint to force the
    // world-overlap path instead of the sibling-overlap path.
    PlacedItemInit blocker;
    blocker.definition = "test:wheel";
    blocker.item = fixture.create("test:wheel");
    blocker.pose = Pose::anchored(101, 0, 100);
    CHECK(fixture.store.create(blocker) != 0);
    const CompositePlacementResult blocked =
        commitCompositePlacement(fixture.store, fixture.terrain, overlapping);
    CHECK(!blocked.ok);
    CHECK(blocked.failure == PlacementFailure::ItemOverlap);
    CHECK(blocked.anchor == 0);
    // The three original records plus the blocker remain, never a partial
    // group from the rejected placement.
    CHECK(fixture.store.records().size() == 4);
}

TEST(composite_part_removal_disables_only_its_capabilities) {
    Fixture fixture("capabilities");
    const CompositePlacementResult placed = commitCompositePlacement(
        fixture.store, fixture.terrain, fixture.request());
    CHECK(placed.ok);

    CompositeGroupState state =
        compositeGroupState(fixture.store, placed.parts[1]);
    CHECK(state.valid);
    CHECK(state.anchor == placed.anchor);
    CHECK(state.group == "test:cart_group");
    CHECK(state.complete);
    CHECK(state.missing.empty());
    CHECK(state.parts[0].part->id == "frame");
    CHECK(state.parts[1].present);
    CHECK(state.parts[2].present);
    CHECK(containsAction(activeActions(state), "test:inspect"));
    CHECK(containsAction(activeActions(state), "test:drive"));
    CHECK(containsAction(activeActions(state), "test:sit"));
    CHECK(containsAction(activeActions(state), "test:assemble"));

    SupportLoss loss(fixture.store, fixture.items, fixture.drops);
    const SupportLossResult removedSeat =
        loss.removePlaced(placed.parts[2], fixture.terrain);
    CHECK(removedSeat.retired.size() == 1);
    CHECK(removedSeat.retired[0] == placed.parts[2]);
    CHECK(fixture.store.records().size() == 2);
    CHECK(fixture.store.find(placed.anchor) != nullptr);
    CHECK(fixture.store.find(placed.parts[1]) != nullptr);

    state = compositeGroupState(fixture.store, placed.anchor);
    CHECK(state.complete);  // The seat is optional.
    CHECK(!state.hasPart("seat"));
    CHECK(containsAction(activeActions(state), "test:inspect"));
    CHECK(containsAction(activeActions(state), "test:drive"));
    CHECK(!containsAction(activeActions(state), "test:sit"));
    CHECK(containsAction(activeActions(state), "test:assemble"));

    // Removing a required part makes the group incomplete. Only capabilities
    // that do not require it stay active; the remaining anchor and seat keep
    // their own support and records.
    const SupportLossResult removedWheel =
        loss.removePlaced(placed.parts[1], fixture.terrain);
    CHECK(removedWheel.retired.size() == 1);
    state = compositeGroupState(fixture.store, placed.anchor);
    CHECK(!state.complete);
    CHECK(state.missing.size() == 1);
    CHECK(state.missing[0] == "wheel");
    CHECK(containsAction(activeActions(state), "test:inspect"));
    CHECK(!containsAction(activeActions(state), "test:drive"));
    CHECK(!containsAction(activeActions(state), "test:assemble"));
    CHECK(fixture.store.find(placed.anchor) != nullptr);

    // A missing anchor dissolves the identity but never deletes the parts.
    fixture.terrain.solids.push_back(Cell{150, -1, 150});
    fixture.terrain.solids.push_back(Cell{151, -1, 150});
    fixture.terrain.solids.push_back(Cell{150, -1, 151});
    const CompositePlacementResult second =
        commitCompositePlacement(fixture.store, fixture.terrain,
                                 fixture.request(Pose::anchored(150, 0, 150)));
    CHECK(second.ok);
    const SupportLossResult removedAnchor =
        loss.removePlaced(second.anchor, fixture.terrain);
    CHECK(removedAnchor.retired.size() == 1);
    CHECK(!compositeGroupState(fixture.store, second.anchor).valid);
    CHECK(fixture.store.find(second.parts[1]) != nullptr);
    CHECK(fixture.store.find(second.parts[2]) != nullptr);
}

TEST(composite_incomplete_group_and_links_survive_reload) {
    Fixture fixture("reload");
    const CompositePlacementResult placed = commitCompositePlacement(
        fixture.store, fixture.terrain, fixture.request());
    CHECK(placed.ok);

    SupportLoss loss(fixture.store, fixture.items, fixture.drops);
    CHECK(loss.removePlaced(placed.parts[1], fixture.terrain).retired.size() ==
          1);

    const items_codec::File file = items_codec::decode(items_codec::encode(
        fixture.items.snapshot(), fixture.store.snapshot()));
    CHECK(file.placed.records.size() == 2);

    items::ItemRegistry registry;
    registry.loadFromManifest(fixture.scratch.root / "assets/definitions.json",
                              fixture.scratch.root);
    items::ItemStore restoredItems;
    restoredItems.setRegistry(&registry);
    restoredItems.restore(file.store);
    PlacedItemStore restoredStore(&registry);
    restoredStore.setWorldWrap(WorldWrap::fromRegions(2, 2));
    restoredStore.restore(file.placed);

    const CompositeGroupState state =
        compositeGroupState(restoredStore, placed.anchor);
    CHECK(state.valid);
    CHECK(!state.complete);
    CHECK(state.anchor == placed.anchor);
    CHECK(state.parts.size() == 3);
    CHECK(state.parts[1].placed == 0);
    CHECK(!state.parts[1].present);
    CHECK(state.parts[2].present);
    CHECK(containsAction(activeActions(state), "test:inspect"));
    CHECK(!containsAction(activeActions(state), "test:drive"));
    CHECK(containsAction(activeActions(state), "test:sit"));
    CHECK(state.parts[2].part->id == "seat");
    CHECK(restoredStore.find(placed.parts[2])->composite == placed.anchor);

    // A part cannot become a group anchor of another part.
    PlacedItemSnapshot malformed = restoredStore.snapshot();
    for (PlacedItemRecord& record : malformed.records) {
        if (record.id != placed.anchor) continue;
        record.composite = placed.parts[2];
        record.composite_part = "seat";
    }
    const std::string error = validatePlacedItemSnapshot(malformed);
    CHECK(!error.empty());
    CHECK(error.find("anchor") != std::string::npos);
}
