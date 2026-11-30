#include <numbers>

#include "world/editing/world_editor.hpp"
#include "world/physics/falling_payload.hpp"
#include "world/save/falling_codec.hpp"
#include "world/trees/tree_skeleton.hpp"
#include "world_fixture.hpp"

namespace {

void floorAt(test::WorldFixture& f, int x0, int x1, int z0, int z1, int y,
             uint8_t block) {
    for (int z = z0; z <= z1; ++z)
        for (int x = x0; x <= x1; ++x) f.tile(x, y, z).block_id = block;
}

uint8_t blockAt(test::WorldFixture& f, int x, int y, int z) {
    const auto* tile = f.chunks.tileAt(x, y, z);
    return tile ? tile->block_id : 0;
}

}  // namespace

// The same one-cell payload path a cut uses: gravity, splash-free landing,
// and exactly one deposited block after supported rest.
TEST(falling_one_block_settles) {
    test::WorldFixture f;
    f.load({0, 0, 0});
    floorAt(f, 2, 8, 2, 8, 4, 1);
    WorldEditor editor{f.chunks, &f.sunlight, f.assets.getStorage<Block>()};
    falling::Simulation sim{f.chunks, editor, f.assets.getStorage<Block>()};
    sim.setFractureJoulesPerHardness(1e12);

    falling::Payload payload;
    payload.density = 600;
    payload.cells = {{0, 0, 0, 1}};
    falling::Spawn spawn;
    spawn.position = {5, 8, 5};
    const uint64_t id = sim.spawn(std::move(payload), spawn);
    CHECK(id != 0);
    CHECK(sim.active() == 1);

    for (int step = 0; step < 900 && !sim.settled(id); ++step)
        sim.update(1.0 / 60.0);

    CHECK(sim.settled(id));
    EQUAL(int(blockAt(f, 5, 5, 5)), 1, "the block becomes an ordinary tile");
    EQUAL(int(blockAt(f, 5, 4, 5)), 1, "the floor survives");
    CHECK(sim.payload(id) != nullptr);
    CHECK(sim.impacts(id).empty());
}

// A soft tile breaks where a hard neighbour survives. The fixture sets the
// density and fracture constants explicitly so the threshold is calculable.
TEST(falling_block_damages_only_soft_targets) {
    test::WorldFixture f;
    f.load({0, 0, 0});
    auto& blocks =
        const_cast<DataStorage<Block>&>(f.assets.getStorage<Block>());
    blocks.items[0].properties.hardness = 1;
    blocks.items[1].properties.hardness = 400;
    floorAt(f, 2, 8, 2, 8, 4, 1);
    f.tile(6, 4, 5).block_id = 2;
    WorldEditor editor{f.chunks, &f.sunlight, f.assets.getStorage<Block>()};
    falling::Simulation sim{f.chunks, editor, f.assets.getStorage<Block>()};
    sim.setFractureJoulesPerHardness(50);

    falling::Payload payload;
    payload.density = 600;
    payload.cells = {{0, 0, 0, 1}, {1, 0, 0, 1}};
    falling::Spawn spawn;
    spawn.position = {5, 9, 5};
    spawn.angularVelocity = {0, 0, .4};
    const uint64_t id = sim.spawn(std::move(payload), spawn);
    CHECK(id != 0);
    for (int step = 0; step < 900; ++step) sim.update(1.0 / 60.0);

    bool brokeSoft = false, brokeHard = false;
    for (const auto& impact : sim.impacts(id)) {
        if (impact.cell.x == 5 && impact.cell.y == 4 && impact.cell.z == 5)
            brokeSoft = true;
        if (impact.cell.x == 6 && impact.cell.y == 4 && impact.cell.z == 5)
            brokeHard = true;
        CHECK(impact.energy > 0);
    }
    CHECK(brokeSoft);
    CHECK(!brokeHard);
    CHECK(sim.counters().removed >= 1);
}

TEST(falling_checkpoint_resumes_and_retires) {
    test::WorldFixture f;
    f.load({0, 0, 0});
    floorAt(f, 2, 10, 2, 10, 3, 1);
    const auto& blocks = f.assets.getStorage<Block>();
    WorldEditor editor{f.chunks, &f.sunlight, blocks};
    falling::Simulation sim{f.chunks, editor, blocks};
    sim.setFractureJoulesPerHardness(1e12);
    falling::Payload payload;
    payload.cells = {{0, 0, 0, 1}};
    falling::Spawn motion;
    motion.position = {6, 12, 6};
    const auto id = sim.spawn(std::move(payload), motion);
    CHECK(id);
    for (int i = 0; i < 20; ++i) sim.update(1. / 60.);
    const auto saved = sim.meshPose(id);
    CHECK(saved && saved->position.y < 12 && saved->position.y > 8);
    SectionContainer sections;
    falling_codec::write(sections, {sim.checkpoint(), 95});
    auto record =
        falling_codec::read(SectionContainer::decode(sections.encode()));
    EQUAL(record.playerHealth, 95u, "saved health");
    EQUAL(record.records.size(), size_t(1), "one detached body");
    falling::Simulation restored{f.chunks, editor, blocks};
    restored.setFractureJoulesPerHardness(1e12);
    restored.restore(std::move(record.records));
    CHECK(restored.meshPose(id));
    CHECK((restored.meshPose(id)->position - saved->position).length() < .001);
    for (int i = 0; i < 600 && restored.active(); ++i)
        restored.update(1. / 60.);
    EQUAL(restored.active(), size_t(0), "the restored fall retires");
    CHECK(restored.checkpoint().empty());
    EQUAL(int(blockAt(f, 6, 4, 6)), 1, "restored wood settles into terrain");
}

TEST(falling_mesh_wood_hits_actor_once_without_voxel_damage) {
    test::WorldFixture f;
    f.load({0, 0, 0});
    floorAt(f, 1, 14, 1, 14, 3, 1);
    const auto& blocks = f.assets.getStorage<Block>();
    WorldEditor editor{f.chunks, &f.sunlight, blocks};
    falling::Simulation sim{f.chunks, editor, blocks};
    sim.setFractureJoulesPerHardness(.01);

    falling::Payload payload;
    payload.depositsWood = false;
    payload.species = "trees.spruce";
    auto crown = std::make_shared<TreeSkeleton>();
    TreeSegment trunk;
    trunk.a = {0, 0, 0};
    trunk.b = {0, 6, 0};
    trunk.r0 = .35f;
    trunk.r1 = .25f;
    crown->segments.push_back(trunk);
    crown->foliage.push_back({{0, 6, 0}, {0, 1, 0}, 1});
    payload.crown = std::move(crown);
    falling::Spawn motion;
    motion.position = {5.5, 4, 8.5};
    motion.linearVelocity = {2, 0, 0};
    motion.angularVelocity = {0, 0, -.65};
    const auto id = sim.spawn(std::move(payload), motion);
    CHECK(id);

    SectionContainer sections;
    falling_codec::write(sections, {sim.checkpoint(), 100});
    auto snapshot = falling_codec::read(sections);
    EQUAL(snapshot.records[0].payload.crown->foliage.size(), size_t(1),
          "detached foliage is saved");
    sim.clear();
    sim.restore(std::move(snapshot.records));
    const falling::Actor actors[] = {{10, {8.5, 4., 8.5}, .25, 1.7},
                                     {11, {5.5, 4., 11.5}, .25, 1.7}};
    std::vector<falling::ActorHit> impacts;
    for (int i = 0; i < 720 && sim.active(); ++i) {
        sim.update(1. / 60., actors);
        const auto hits = sim.takeActorHits();
        impacts.insert(impacts.end(), hits.begin(), hits.end());
        if (!hits.empty()) {
            falling_codec::write(sections, {sim.checkpoint(), 95});
            auto saved = falling_codec::read(sections);
            sim.clear();
            sim.restore(std::move(saved.records));
        }
    }
    CHECK(sim.settled(id));
    EQUAL(impacts.size(), size_t(1), "one actor is hit once");
    EQUAL(impacts[0].actor, uint64_t(10), "only the actor in the fall path");
    EQUAL(impacts[0].damage, 5u, "light damage");
    CHECK(sim.terrainChanges().empty());
}

TEST(falling_waits_for_unloaded_impact_slab) {
    test::WorldFixture f;
    f.registerSlab({0, 0, 0});
    f.load({0, 1, 0});
    const auto& blocks = f.assets.getStorage<Block>();
    WorldEditor editor{f.chunks, &f.sunlight, blocks};
    falling::Simulation sim{f.chunks, editor, blocks};
    sim.setFractureJoulesPerHardness(1e12);
    falling::Payload payload;
    payload.cells = {{0, 0, 0, 1}};
    falling::Spawn spawn;
    spawn.position = {5, 18, 5};
    const auto id = sim.spawn(std::move(payload), spawn);
    CHECK(id);
    for (int step = 0; step < 150; ++step) sim.update(1.0 / 60.0);
    CHECK(sim.meshPose(id)->position.y >= 16);
    CHECK(f.chunks.isQueued({0, 0, 0}));

    f.load({0, 0, 0});
    floorAt(f, 2, 8, 2, 8, 14, 1);
    for (int step = 0; step < 300 && sim.active(); ++step)
        sim.update(1.0 / 60.0);
    CHECK(sim.settled(id));
    EQUAL(int(blockAt(f, 5, 15, 5)), 1, "the fall resumes onto the thin slab");
}

TEST(falling_trunk_accepts_one_body_per_source) {
    test::WorldFixture f;
    const auto& blocks = f.assets.getStorage<Block>();
    WorldEditor editor{f.chunks, &f.sunlight, blocks};
    falling::Simulation sim{f.chunks, editor, blocks};
    falling::Payload trunk;
    trunk.cells = {{0, 0, 0, 1}};
    trunk.source = 123;
    trunk.cut = 1;
    trunk.trunk = true;
    auto copy = trunk;
    CHECK(sim.spawn(trunk, {}));
    CHECK(!sim.spawn(copy, {}));
    copy.cut = 2;
    CHECK(!sim.spawn(copy, {}));

    copy.trunk = false;
    CHECK(sim.spawn(copy, {}));
    CHECK(!sim.spawn(copy, {}));
    EQUAL(sim.active(), size_t(2), "one trunk and one independently cut limb");
}

TEST(falling_trunk_spends_fracture_on_first_impact) {
    test::WorldFixture f;
    for (unsigned x = 0; x < 3; ++x) f.load({x, 0, 0});
    floorAt(f, 2, 46, 1, 14, 3, 1);
    floorAt(f, 2, 46, 1, 14, 5, 1);
    const auto& blocks = f.assets.getStorage<Block>();
    WorldEditor editor{f.chunks, &f.sunlight, blocks};
    falling::Simulation sim{f.chunks, editor, blocks};
    sim.setFractureJoulesPerHardness(.01);

    falling::Payload trunk;
    trunk.species = "trees.redwood";
    trunk.source = 123;
    trunk.cut = 1;
    trunk.trunk = true;
    for (int y = 0; y < 32; ++y)
        for (int z = 0; z < 4; ++z)
            for (int x = 0; x < 4; ++x) trunk.cells.push_back({x, y, z, 1});
    falling::Spawn spawn;
    spawn.position = {6, 14, 6};
    spawn.rotation = physics::Quat::axisAngle({0, 0, 1}, -std::numbers::pi / 2);
    const auto id = sim.spawn(std::move(trunk), spawn);
    CHECK(id);
    for (int step = 0; step < 120 && sim.impacts(id).empty(); ++step)
        sim.update(1. / 60.);
    CHECK(!sim.impacts(id).empty());
    CHECK(sim.checkpoint().front().impacted);

    // Reload after the impact, then remove the remaining upper support so
    // the same log has to land a second time several blocks below.
    SectionContainer saved;
    falling_codec::write(saved, {sim.checkpoint(), 100});
    auto records =
        falling_codec::read(SectionContainer::decode(saved.encode()));
    CHECK(records.records.front().impacted);
    EQUAL(records.records.front().payload.cut, uint16_t(1), "cut identity");
    const auto countLower = [&] {
        size_t count = 0;
        for (int x = 2; x <= 46; ++x)
            for (int z = 1; z <= 14; ++z)
                if (blockAt(f, x, 3, z) == 1) ++count;
        return count;
    };
    const auto lowerBefore = countLower();
    std::vector<EditRequest> clear;
    for (int x = 2; x < 47; ++x)
        for (int z = 1; z < 15; ++z)
            clear.push_back({.pos = {x, 5, z}, .mode = EditMode::Remove});
    editor.apply(clear);
    sim.clear();
    sim.restore(std::move(records.records));
    for (int step = 0; step < 180 && sim.active(); ++step) sim.update(1. / 60.);
    CHECK(sim.settled(id));
    CHECK(sim.impacts(id).empty());
    CHECK(!sim.terrainChanges().empty());
    EQUAL(countLower(), lowerBefore, "the second landing spends no fracture");
}

TEST(falling_supported_trunk_retires_while_sliding) {
    test::WorldFixture f;
    f.load({0, 0, 0});
    floorAt(f, 0, 15, 0, 15, 4, 1);
    const auto& blocks = f.assets.getStorage<Block>();
    WorldEditor editor{f.chunks, &f.sunlight, blocks};
    falling::Simulation sim{f.chunks, editor, blocks};
    sim.setFractureJoulesPerHardness(.01);

    falling::Record record;
    record.payload.trunk = true;
    record.payload.id = 23;
    record.payload.cells = {{0, 0, 0, 1}, {0, 1, 0, 1}, {0, 2, 0, 1}};
    record.motion.position = {5, 6, 5};
    record.motion.rotation =
        physics::Quat::axisAngle({0, 0, 1}, -std::numbers::pi / 2);
    record.motion.linearVelocity = {1, 0, 0};
    record.impacted = true;
    record.supportedSteps = 89;
    sim.restore({record});
    for (int step = 0; step < 8 && sim.active(); ++step) sim.update(1. / 60.);
    CHECK(sim.settled(record.payload.id));
    CHECK(sim.impacts(record.payload.id).empty());
    EQUAL(int(blockAt(f, 6, 4, 5)), 1, "the supporting tile survives");
}

TEST(falling_wide_trunk_tips_off_a_horizontal_cut) {
    test::WorldFixture f;
    for (unsigned y = 0; y < 5; ++y)
        for (unsigned x = 0; x < 5; ++x) f.load({x, y, 0});
    floorAt(f, 0, 79, 0, 15, 4, 1);
    for (int y = 5; y < 15; ++y) floorAt(f, 5, 10, 5, 10, y, 1);
    const auto& blocks = f.assets.getStorage<Block>();
    WorldEditor editor{f.chunks, &f.sunlight, blocks};
    falling::Simulation sim{f.chunks, editor, blocks};
    sim.setFractureJoulesPerHardness(1e12);

    falling::Payload trunk;
    trunk.source = 123;
    trunk.species = "trees.redwood";
    trunk.cut = 1;
    trunk.trunk = true;
    for (int y = 0; y < 48; ++y)
        for (int z = -3; z < 3; ++z)
            for (int x = -3; x < 3; ++x) trunk.cells.push_back({x, y, z, 1});
    falling::Spawn spawn;
    spawn.position = {8, 15, 8};
    spawn.tipDirection = physics::Vec3{1, 0, 0};
    spawn.angularVelocity = {0, 0, -.275};
    const auto id = sim.spawn(std::move(trunk), spawn);
    CHECK(id);
    CHECK(sim.meshPose(id)->rotation.rotate({0, 1, 0}).x > .08);

    bool tipped = false;
    for (int step = 0; step < 600 && sim.active(); ++step) {
        sim.update(1. / 60.);
        if (const auto pose = sim.meshPose(id))
            tipped |= pose->rotation.rotate({0, 1, 0}).x > .85;
    }
    CHECK(tipped);
    CHECK(sim.settled(id));
    CHECK(std::ranges::any_of(sim.terrainChanges(), [](TilePos cell) {
        return cell.x > 20 && cell.y < 12;
    }));
    EQUAL(int(blockAt(f, 8, 14, 8)), 1, "the cut stump stays in place");
}

TEST(falling_mesh_tree_remains_visible_after_coming_to_rest) {
    test::WorldFixture f;
    f.load({0, 0, 0});
    floorAt(f, 0, 15, 0, 15, 4, 1);
    const auto& blocks = f.assets.getStorage<Block>();
    WorldEditor editor{f.chunks, &f.sunlight, blocks};
    falling::Simulation sim{f.chunks, editor, blocks};

    auto crown = std::make_shared<TreeSkeleton>();
    TreeSegment trunk;
    trunk.b = {0, 5, 0};
    trunk.r0 = trunk.r1 = .35f;
    crown->segments.push_back(trunk);

    falling::Record record;
    record.payload.id = 23;
    record.payload.species = "trees.spruce";
    record.payload.trunk = true;
    record.payload.depositsWood = false;
    record.payload.crown = std::move(crown);
    record.motion.position = {5, 5.28, 5};
    record.motion.rotation =
        physics::Quat::axisAngle({0, 0, 1}, -std::numbers::pi / 2);
    record.motion.linearVelocity = {1, 0, 0};
    record.supportedSteps = 89;
    sim.restore({record});

    constexpr double step = 1. / 60.;
    CHECK(sim.meshPose(record.payload.id));
    auto previous = *sim.meshPose(record.payload.id);
    int still = 0;
    for (int i = 0; i < 180 && sim.active(); ++i) {
        sim.update(step);
        if (i == 44) CHECK(sim.meshPose(record.payload.id));
        if (const auto pose = sim.meshPose(record.payload.id)) {
            const auto axis = pose->rotation.rotate({0, 1, 0});
            const auto oldAxis = previous.rotation.rotate({0, 1, 0});
            if ((pose->position - previous.position).length() < .001 &&
                (axis - oldAxis).length() < .001)
                ++still;
            else
                still = 0;
            previous = *pose;
        }
    }
    CHECK(still >= 43);
    CHECK(sim.settled(record.payload.id));
    CHECK(sim.terrainChanges().empty());
}

TEST(falling_trunk_does_not_settle_when_it_tips_on_a_stump) {
    for (const double angle : {.75, 1.05}) {
        test::WorldFixture f;
        for (unsigned x = 0; x < 3; ++x)
            for (unsigned y = 0; y < 2; ++y) f.load({x, y, 0});
        floorAt(f, 0, 47, 0, 15, 4, 1);
        for (int y = 5; y < 15; ++y) floorAt(f, 4, 8, 4, 8, y, 1);
        const auto& blocks = f.assets.getStorage<Block>();
        WorldEditor editor{f.chunks, &f.sunlight, blocks};
        falling::Simulation sim{f.chunks, editor, blocks};
        sim.setFractureJoulesPerHardness(1e12);
        falling::Record record;
        record.payload.id = 14;
        record.payload.trunk = true;
        record.payload.species = "trees.redwood";
        for (int y = 0; y < 18; ++y)
            for (int z = 0; z < 2; ++z)
                for (int x = 0; x < 2; ++x)
                    record.payload.cells.push_back({x, y, z, 1});
        record.motion.position = {7, 15 + 2 * std::sin(angle), 6};
        record.motion.rotation = physics::Quat::axisAngle({0, 0, 1}, -angle);
        // An older save can have a nearly expired timer from pivoting at
        // the cut. It must never deposit the trunk on its first tipped frame.
        record.supportedSteps = 89;
        sim.restore({record});
        for (int step = 0; step < 18; ++step) sim.update(1. / 60.);
        CHECK(sim.meshPose(14));
        CHECK(sim.terrainChanges().empty());
        for (int step = 0; step < 600 && sim.active(); ++step)
            sim.update(1. / 60.);
        CHECK(sim.settled(14));
        CHECK(std::ranges::any_of(sim.terrainChanges(), [](TilePos cell) {
            return cell.x > 9 && cell.y < 12;
        }));
    }
}

TEST(falling_settlement_is_budgeted_and_resumes_after_reload) {
    test::WorldFixture f;
    for (unsigned z = 0; z < 2; ++z)
        for (unsigned x = 0; x < 2; ++x)
            for (unsigned y = 0; y < 2; ++y) f.load({x, y, z});
    floorAt(f, 0, 31, 0, 31, 4, 1);
    const auto& blocks = f.assets.getStorage<Block>();
    WorldEditor editor{f.chunks, &f.sunlight, blocks};
    falling::Simulation sim{f.chunks, editor, blocks};
    sim.setFractureJoulesPerHardness(1e12);

    constexpr int Side = 20;
    falling::Payload payload;
    payload.cells.reserve(Side * Side * Side);
    for (int y = 0; y < Side; ++y)
        for (int z = 0; z < Side; ++z)
            for (int x = 0; x < Side; ++x)
                payload.cells.push_back({x, y, z, 2});
    falling::Spawn spawn;
    spawn.position = {2, 40, 2};
    const auto id = sim.spawn(std::move(payload), spawn);
    CHECK(id);

    size_t firstSlice = 0;
    for (int step = 0; step < 1200 && !sim.settled(id); ++step) {
        sim.update(1. / 60.);
        if (sim.terrainChanges().empty()) continue;
        if (!sim.settled(id)) {
            firstSlice = sim.terrainChanges().size();
            break;
        }
    }
    CHECK(firstSlice > 0);
    CHECK(firstSlice < size_t(Side * Side * Side));

    // Save while the remaining cells are still queued; a reload finishes the
    // same deposit instead of dropping the wood.
    SectionContainer sections;
    falling_codec::write(sections, {sim.checkpoint(), 100});
    auto records =
        falling_codec::read(SectionContainer::decode(sections.encode()));
    EQUAL(records.records.size(), size_t(1), "settling wood is saved");
    sim.clear();
    falling::Simulation restored{f.chunks, editor, blocks};
    restored.setFractureJoulesPerHardness(1e12);
    restored.restore(std::move(records.records));
    for (int step = 0; step < 1200 && restored.active(); ++step)
        restored.update(1. / 60.);
    CHECK(restored.settled(id));

    size_t wood = 0;
    for (int y = 0; y <= 30; ++y)
        for (int z = 0; z < 32; ++z)
            for (int x = 0; x < 32; ++x)
                if (blockAt(f, x, y, z) == 2) ++wood;
    EQUAL(wood, size_t(Side * Side * Side), "every cell becomes a tile");
}

TEST(falling_impact_breaks_a_bounded_number_of_cells) {
    test::WorldFixture f;
    f.load({0, 0, 0});
    floorAt(f, 0, 15, 0, 15, 4, 1);
    const auto& blocks = f.assets.getStorage<Block>();
    WorldEditor editor{f.chunks, &f.sunlight, blocks};
    falling::Simulation sim{f.chunks, editor, blocks};
    sim.setFractureJoulesPerHardness(1);

    falling::Payload payload;
    payload.trunk = false;
    payload.cells = {{0, 0, 0, 1}, {1, 0, 0, 1}, {2, 0, 0, 1}, {3, 0, 0, 1},
                     {0, 0, 1, 1}, {1, 0, 1, 1}, {2, 0, 1, 1}, {3, 0, 1, 1},
                     {0, 0, 2, 1}, {1, 0, 2, 1}, {2, 0, 2, 1}, {3, 0, 2, 1}};
    falling::Spawn spawn;
    spawn.position = {6, 12, 6};
    const auto id = sim.spawn(std::move(payload), spawn);
    CHECK(id);
    for (int step = 0; step < 240 && sim.impacts(id).empty(); ++step)
        sim.update(1. / 60.);
    CHECK(!sim.impacts(id).empty());
    // A hard impact breaks the contact cell and a crater around it, bounded
    // by the contact and shock budgets.
    CHECK(sim.impacts(id).size() > 1);
    CHECK(sim.impacts(id).size() <= size_t(8 + 32));
}

TEST(falling_gentle_contact_preserves_the_terrain_strike) {
    test::WorldFixture f;
    f.load({0, 0, 0});
    floorAt(f, 0, 15, 0, 15, 8, 1);
    floorAt(f, 0, 15, 0, 15, 4, 1);
    floorAt(f, 0, 15, 0, 15, 2, 2);
    const auto& blocks = f.assets.getStorage<Block>();
    WorldEditor editor{f.chunks, &f.sunlight, blocks};
    falling::Simulation sim{f.chunks, editor, blocks};

    falling::Payload redwood;
    redwood.trunk = true;
    redwood.species = "trees.redwood";
    for (int y = 0; y < 7; ++y)
        for (int z = 0; z < 2; ++z) redwood.cells.push_back({0, y, z, 1});
    falling::Spawn spawn;
    spawn.position = {4, 10.025, 6};
    spawn.rotation = physics::Quat::axisAngle({0, 0, 1}, -std::numbers::pi / 2);
    spawn.linearVelocity = {0, -.4, 0};
    const auto id = sim.spawn(std::move(redwood), spawn);
    CHECK(id);
    for (int step = 0; step < 5; ++step) sim.update(1. / 60.);
    CHECK(!sim.checkpoint().front().impacted);
    CHECK(sim.impacts(id).empty());
    CHECK(sim.meshPose(id)->position.y < spawn.position.y);

    // The withdrawn shelf represents initial support that the trunk
    // clears while tipping. Its later strike should break actual soil.
    std::vector<EditRequest> clear;
    for (int x = 0; x < 16; ++x)
        for (int z = 0; z < 16; ++z)
            clear.push_back({.pos = {x, 8, z}, .mode = EditMode::Remove});
    editor.apply(clear);
    for (int step = 0; step < 100 && sim.impacts(id).empty(); ++step)
        sim.update(1. / 60.);
    CHECK(!sim.impacts(id).empty());
    bool face = false;
    for (const auto& impact : sim.impacts(id)) {
        if (impact.cell.y != 4) continue;
        face = true;
        CHECK(impact.energy >= 1000);
    }
    CHECK(face);
}
