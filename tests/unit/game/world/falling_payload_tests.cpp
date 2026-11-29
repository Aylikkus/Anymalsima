#include "world/editing/world_editor.hpp"
#include "world/physics/falling_payload.hpp"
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
