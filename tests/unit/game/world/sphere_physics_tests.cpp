#include <cmath>
#include <cstdint>
#include <vector>

#include "physics/physics.hpp"
#include "test.hpp"
#include "world/enums.hpp"
#include "world/grounded_probe.hpp"
#include "world/physics/voxel_collision.hpp"
#include "world/save/world_meta.hpp"
#include "world/topology/surface_topology.hpp"
#include "world_fixture.hpp"

// Player camera, physics and seamless pole travel over the octahedral sphere
// (docs/handoff/sphere-world.md, step 7).
namespace {

// One canonical region: 128 tiles, eight chunks per side. Local Y=0 is sea
// level, so the flat floor sits inside the loaded slabs.
struct SpherePhysicsFixture : test::SunlightFixture {
    SpherePhysicsFixture() {
        world.shape = WorldShape::SphereOctahedral;
        world.projectionVersion = SphereOctahedralProjectionVersion;
        world.width = 1;
        world.height = 1;
        world.generatorVersion = WorldMeta::GeneratorVersion;
        region.coord = {0, 0};
    }

    static constexpr int N = 128;
    static constexpr int Chunks = N / Chunk::SIZE_X;
    static constexpr int FloorY = 4;

    Chunk& loadFloorChunk(int cx, int cz) {
        Chunk& chunk = WorldFixture::load(
            {unsigned(cx), unsigned(BASE_Y / Chunk::SIZE_Y), unsigned(cz)});
        Tile tile{};
        tile.block_id = 1;
        for (int z = 0; z < Chunk::SIZE_Z; ++z)
            for (int x = 0; x < Chunk::SIZE_X; ++x)
                chunk.setCell(Chunk::cell(x, FloorY, z), tile);
        return chunk;
    }

    void loadAll(int minX = 0, int maxX = Chunks - 1, int minZ = 0,
                 int maxZ = Chunks - 1) {
        for (int cz = minZ; cz <= maxZ; ++cz)
            for (int cx = minX; cx <= maxX; ++cx) loadFloorChunk(cx, cz);
    }

    GroundedProbe spawn(float x, float z) {
        const auto probe =
            GroundedProbe::spawn(chunks, {x, float(BASE_Y + FloorY + 2), z});
        CHECK(probe);
        CHECK(probe->grounded());
        return *probe;
    }
};

void walk(GroundedProbe& probe, SpherePhysicsFixture& fixture, Vec2 velocity,
          int frames) {
    for (int i = 0; i < frames; ++i)
        probe.update(fixture.chunks, velocity, .05f);
}

void near(float actual, float expected, float tolerance = .06f) {
    EQUAL(std::abs(actual - expected) < tolerance, true,
          "expected " + std::to_string(expected) + "; got " +
              std::to_string(actual));
}

float floorY(const SpherePhysicsFixture& f) {
    return float(f.BASE_Y + SpherePhysicsFixture::FloorY + 1);
}

}  // namespace

TEST(sphere_physics_crosses_side_midpoints_and_corner) {
    SpherePhysicsFixture f;
    f.loadAll();
    const float y = floorY(f);
    const auto crosses = [&](float x, float z, Vec2 velocity) {
        GroundedProbe probe = f.spawn(x, z);
        const int frames = 45;
        for (int i = 0; i < frames; ++i) {
            probe.update(f.chunks, velocity, .05f);
            CHECK(probe.grounded());
            near(probe.feet().y, y);
        }
        return probe;
    };

    // Right, left, south and north side midpoints. The feet stay in one
    // continuous signed chart; canonical data is shared across each seam.
    auto east = crosses(124.5f, 64.5f, {4, 0});
    CHECK(east.feet().x > 128.f);
    auto west = crosses(3.5f, 64.5f, {-4, 0});
    CHECK(west.feet().x < 0.f);
    auto south = crosses(64.5f, 124.5f, {0, 4});
    CHECK(south.feet().z > 128.f);
    auto north = crosses(64.5f, 3.5f, {0, -4});
    CHECK(north.feet().z < 0.f);

    // Diagonal through the South-Pole corner: four canonical corner tiles
    // meet at one unwrapped grid vertex.
    GroundedProbe corner = f.spawn(122.5f, 122.5f);
    const Vec2 diagonal{2.8284271f, 2.8284271f};
    for (int i = 0; i < 50; ++i) {
        corner.update(f.chunks, diagonal, .05f);
        CHECK(corner.grounded());
        near(corner.feet().y, y);
    }
    CHECK(corner.feet().x > 128.f);
    CHECK(corner.feet().z > 128.f);

    // Every signed image has exactly one residency entry. Re-refreshing the
    // same window must not duplicate bodies, while a side midpoint still
    // contributes its two oriented images.
    physics::World world;
    VoxelCollision collision(f.chunks);
    collision.refresh(world, {128.f, y + .5f, 64.f}, 2);
    const size_t slabs = collision.slabCount();
    const uint32_t bodies = world.bodyCount();
    CHECK(slabs > 0);
    CHECK(bodies > 0);
    collision.refresh(world, {128.f, y + .5f, 64.f}, 2);
    EQUAL(collision.slabCount(), slabs, "one slab per signed image");
    EQUAL(world.bodyCount(), bodies, "no same-image body duplication");
    CHECK(collision.readyAt({127.5f, y + .5f, 64.5f}));
    CHECK(collision.readyAt({128.5f, y + .5f, 64.5f}));
    // A contact in the rotated image resolves back to the canonical tile
    // through the signed slab's inverse turn.
    const auto hit = world.castRay({128.5f, y + 8.f, 64.5f}, {0, -1, 0}, 20);
    CHECK(hit.has_value());
    const auto cell = collision.cellAt(hit->userData, hit->point);
    CHECK(cell.valid);
    EQUAL(cell.pos.x, 127, "rotated contact canonical tile X");
    EQUAL(cell.pos.z, 63, "rotated contact canonical tile Z");
}

TEST(sphere_physics_north_to_south_route_keeps_support_and_returns) {
    SpherePhysicsFixture f;
    // Start at the atlas centre (the North Pole) and walk diagonally through
    // the South-Pole corner into the next rotated copy.
    f.loadAll(3, 7, 3, 7);
    // The four South-Pole corner sectors are distinct canonical chunks.
    f.loadFloorChunk(7, 0);
    f.loadFloorChunk(0, 7);
    f.loadFloorChunk(0, 0);

    const float y = floorY(f);
    GroundedProbe probe = f.spawn(63.5f, 63.5f);
    const Vec2 forward{2.8284271f, 2.8284271f};
    const Vec2 backward{-2.8284271f, -2.8284271f};
    int frames = 0;
    while (frames < 800 && (probe.feet().x < 133.f || probe.feet().z < 133.f)) {
        probe.update(f.chunks, forward, .05f);
        ++frames;
        CHECK(probe.grounded());
        near(probe.feet().y, y, .08f);
    }
    CHECK(frames < 800);
    CHECK(probe.feet().x > 128.f && probe.feet().z > 128.f);

    for (int i = 0; i < frames; ++i) {
        probe.update(f.chunks, backward, .05f);
        CHECK(probe.grounded());
        near(probe.feet().y, y, .08f);
    }
    near(probe.feet().x, 63.5f, .1f);
    near(probe.feet().z, 63.5f, .1f);
    const auto& topology = f.chunks.topology();
    const TileImage start = topology.canonicalTile(63, 63);
    const TileImage finish =
        topology.canonicalTile(int64_t(std::floor(probe.feet().x)),
                               int64_t(std::floor(probe.feet().z)));
    EQUAL(finish.canonical.x, start.canonical.x, "returned canonical tile X");
    EQUAL(finish.canonical.z, start.canonical.z, "returned canonical tile Z");
    EQUAL(int(finish.turn), int(start.turn), "returned image frame");
}

TEST(sphere_physics_off_axis_north_pole_crossing) {
    SpherePhysicsFixture f;
    f.loadAll(3, 5, 3, 5);
    const float y = floorY(f);
    // A line through the exact atlas-centre vertex with unequal X/Z speed.
    GroundedProbe probe = f.spawn(61.5f, 59.5f);
    const Vec2 velocity{2.5f, 4.5f};
    for (int i = 0; i < 60; ++i) {
        probe.update(f.chunks, velocity, .05f);
        CHECK(probe.grounded());
        near(probe.feet().y, y, .08f);
    }
    CHECK(probe.feet().x > 66.f);
    CHECK(probe.feet().z > 68.f);
}

TEST(sphere_physics_rebase_preserves_canonical_cell_and_turn) {
    SpherePhysicsFixture f;
    f.loadAll(6, 7, 3, 5);
    const float y = floorY(f);
    GroundedProbe probe = f.spawn(126.5f, 64.5f);
    walk(probe, f, {4, 0}, 31);
    const auto& topology = f.chunks.topology();
    CHECK(probe.feet().x > 128.f);
    const TilePos before =
        topology
            .canonicalTile(int64_t(std::floor(probe.feet().x)),
                           int64_t(std::floor(probe.feet().z)))
            .canonical;
    float yaw = .3f;
    const bool moved = probe.rebase(f.chunks, yaw);
    CHECK(moved);
    // A Rotate180 image adds pi to the chart-relative yaw.
    const float expected =
        float(topology.yawToCanonical(.3, SurfaceTurn::Rotate180));
    near(yaw, expected, 1e-4f);
    const TilePos after =
        topology
            .canonicalTile(int64_t(std::floor(probe.feet().x)),
                           int64_t(std::floor(probe.feet().z)))
            .canonical;
    EQUAL(after.x, before.x, "rebase keeps the canonical cell X");
    EQUAL(after.z, before.z, "rebase keeps the canonical cell Z");
    // The rebased frame is canonical and supported by the rebuilt bodies.
    CHECK(probe.feet().x >= 0.f &&
          probe.feet().x <= float(SpherePhysicsFixture::N));
    CHECK(probe.feet().z >= 0.f &&
          probe.feet().z <= float(SpherePhysicsFixture::N));
    probe.update(f.chunks, {}, .05f);
    CHECK(probe.grounded());
    near(probe.feet().y, y);
}

TEST(sphere_physics_camera_pose_round_trips_through_canonical_frame) {
    const SurfaceTopology topology = SurfaceTopology::forSphere(128);
    const double x = 129.6, z = 63.4;
    const float yaw = .7f;
    const SurfaceTransform image =
        topology.blockTransform(int64_t(std::floor(x)), int64_t(std::floor(z)));
    const UnwrappedSurfacePoint canonical = image.inverse().point(x, z);
    const float savedYaw = float(topology.yawToCanonical(yaw, image.turn));

    WorldMeta meta;
    meta.shape = WorldShape::SphereOctahedral;
    meta.projectionVersion = SphereOctahedralProjectionVersion;
    meta.width = 1;
    meta.height = 1;
    meta.camera = WorldMeta::CameraState{
        {canonical.x, 20.0, canonical.z}, savedYaw, -.4f, 10.f};
    const Json encoded = meta.serialize();
    WorldMeta restored;
    restored.deserialize(encoded);
    CHECK(restored.camera.has_value());
    near(float(restored.camera->position.x), float(canonical.x), 1e-4f);
    near(float(restored.camera->position.z), float(canonical.z), 1e-4f);
    near(restored.camera->yaw, savedYaw, 1e-6f);

    // The saved canonical pose and yaw are the same physical point and view
    // direction when mapped back into the unwrapped chart.
    const UnwrappedSurfacePoint back =
        image.point(restored.camera->position.x, restored.camera->position.z);
    near(float(back.x), float(x), 1e-4f);
    near(float(back.z), float(z), 1e-4f);
    const auto canonicalTile =
        topology.canonicalTile(int64_t(std::floor(x)), int64_t(std::floor(z)));
    const auto restoredTile = topology.canonicalTile(
        int64_t(std::floor(canonical.x)), int64_t(std::floor(canonical.z)));
    EQUAL(restoredTile.canonical.x, canonicalTile.canonical.x,
          "saved pose keeps the canonical cell X");
    EQUAL(restoredTile.canonical.z, canonicalTile.canonical.z,
          "saved pose keeps the canonical cell Z");
}
