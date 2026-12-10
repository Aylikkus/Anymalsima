#include <cmath>
#include <memory>
#include <vector>

#include "test.hpp"
#include "world/chunk/chunk_mesher.hpp"
#include "world/chunk/location_manager.hpp"
#include "world/editing/world_editor.hpp"
#include "world/enums.hpp"
#include "world/lighting/block_light_propagator.hpp"
#include "world/lighting/light_sources.hpp"
#include "world/lighting/sunlight_propagator.hpp"
#include "world/save/world_meta.hpp"
#include "world/topology/surface_topology.hpp"
#include "world/voxels/tile_raycast.hpp"
#include "world_fixture.hpp"

// Chunk lookup, meshing, edits, raycasts and near light across the octahedral
// sphere seams (docs/handoff/sphere-world.md, step 5).
namespace {

// One region (128 tiles, 8 chunks per side). Local Y=0 is sea level, matching
// SunlightFixture, so the generated surface sits inside the loaded slabs.
struct SphereSeamFixture : test::SunlightFixture {
    SphereSeamFixture() {
        world.shape = WorldShape::SphereOctahedral;
        world.projectionVersion = SphereOctahedralProjectionVersion;
        world.width = 1;
        world.height = 1;
        world.generatorVersion = WorldMeta::GeneratorVersion;
        region.coord = {0, 0};
    }

    static constexpr int N = 128;
    static constexpr int Chunks = N / Chunk::SIZE_X;

    ChunkCoord chunk(int cx, int cz) const {
        return coord({unsigned(cx), 0, unsigned(cz)});
    }
    Chunk& loadChunk(int cx, int cz) {
        return WorldFixture::load(chunk(cx, cz));
    }
    Tile& canonicalTile(int x, int y, int z) {
        return WorldFixture::tile(x, y + BASE_Y, z);
    }
};

struct SphereBlockLightFixture : SphereSeamFixture {
    LightSourceRegistry registry;
    WorldEditor editor{chunks, &sunlight, assets.getStorage<Block>()};
    BlockLightPropagator blockLight{chunks, assets.getStorage<Block>(), pool,
                                    &registry};

    SphereBlockLightFixture() { blockLight.watch(editor); }
    ~SphereBlockLightFixture() { pool.wait(); }

    void relight() {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(5);
        do {
            chunks.update();
            sunlight.update();
            blockLight.update();
            wait();
            CHECK(std::chrono::steady_clock::now() < deadline);
        } while (!sunlight.isIdle() || !blockLight.isIdle() ||
                 chunks.hasGenerationWork());
    }
};

}  // namespace

TEST(sphere_chunk_lookup_selects_canonical_images) {
    SphereSeamFixture f;
    for (const int cz : {3, 4}) f.loadChunk(7, cz);
    f.loadChunk(0, 3);
    for (const int cz : {0, 7}) f.loadChunk(7, cz);
    for (const int cx : {0, 7}) f.loadChunk(cx, 0);
    f.loadChunk(0, 7);
    const auto lookup = [&](int x, int y, int z) -> Tile& {
        auto* tile = f.chunks.tileAt(x, SphereSeamFixture::BASE_Y + y, z);
        if (!tile) throw std::runtime_error("missing tile");
        return *const_cast<Tile*>(tile);
    };

    // The right side midpoint: (127, 64) and (127, 63) are the two canonical
    // tiles meeting at (N, N/2). The four signed quadrants must resolve to
    // those two tiles with the expected half-turn.
    lookup(127, 8, 64).block_id = 3;
    lookup(127, 8, 63).block_id = 4;
    EQUAL(int(lookup(127, 8, 64).block_id), 3, "identity quadrant");
    EQUAL(int(lookup(128, 8, 64).block_id), 4, "rotated east quadrant");
    EQUAL(int(lookup(127, 8, 63).block_id), 4, "rotated south quadrant");
    EQUAL(int(lookup(128, 8, 63).block_id), 3, "doubly rotated quadrant");

    // The four South-Pole corner sectors are four distinct canonical tiles.
    lookup(127, 8, 127).block_id = 6;
    lookup(127, 8, 0).block_id = 7;
    lookup(0, 8, 127).block_id = 8;
    lookup(0, 8, 0).block_id = 9;
    EQUAL(int(lookup(127, 8, 127).block_id), 6, "corner sector NW");
    EQUAL(int(lookup(128, 8, 127).block_id), 7, "corner sector NE");
    EQUAL(int(lookup(127, 8, 128).block_id), 8, "corner sector SW");
    EQUAL(int(lookup(128, 8, 128).block_id), 9, "corner sector SE");

    // The topology's own canonicalization agrees with every lookup.
    const auto& topology = f.chunks.topology();
    for (const auto [x, z] :
         {std::pair{127, 64}, std::pair{128, 64}, std::pair{-1, 64},
          std::pair{128, 128}, std::pair{-1, -1}}) {
        const TileImage image = topology.canonicalTile(x, z);
        EQUAL(int(lookup(x, 8, z).block_id),
              int(lookup(image.canonical.x, 8, image.canonical.z).block_id),
              "lookup matches the integer topology rule");
    }
}

TEST(sphere_chunk_mesh_rotates_neighbour_cells) {
    const TileShape ramp =
        TileShape::make(TileShapeProfile::Ramp, TileFacing::PosX);
    Chunk neighbour;
    neighbour.tiles[3][4][15].block_id = 1;
    neighbour.setCell(Chunk::cell(15, 4, 3), neighbour.tiles[3][4][15], ramp);
    const auto snapshot = std::make_shared<const Chunk>(neighbour);
    const ChunkMeshSnapshot view{snapshot, nullptr, {}, nullptr};

    const ChunkMesher::Neighbour identity(view, 15, 4, 3);
    // The rotated image queries unwrapped local (0,12) for canonical (15,3).
    const ChunkMesher::Neighbour rotated(view, 0, 4, 12,
                                         SurfaceTurn::Rotate180);
    EQUAL(int(identity.shape.facing()), int(TileFacing::PosX),
          "identity keeps the canonical facing");
    EQUAL(int(rotated.shape.facing()), int(TileFacing::NegX),
          "a Rotate180 image turns the neighbour profile");
    const auto cell = rotated.solidCell();
    CHECK(cell.has_value());
    EQUAL(int(cell->base.shape.facing()), int(TileFacing::NegX),
          "solid cell shape is rotated for the image");
    // The shared boundary is still the geometry's own face, now on the
    // opposite canonical side.
    CHECK(cell->geometry().boundaryOpenings(Face::NegX).size() > 0 ||
          cell->geometry().boundaryOpenings(Face::PosY).size() > 0);
}

TEST(sphere_chunk_mesh_culls_shared_side_midpoint_face) {
    constexpr int N = 128;
    const SurfaceTopology topology = SurfaceTopology::forSphere(N);
    auto floorDiv = [](int64_t value, int64_t period) {
        int64_t quotient = value / period;
        if (value % period != 0 && ((value % period < 0) != (period < 0)))
            --quotient;
        return quotient;
    };
    test::Assets assets;
    ChunkMesher mesher(assets);
    Chunk center;
    for (int z = 0; z < Chunk::SIZE_Z; ++z)
        for (int y = 0; y < Chunk::SIZE_Y; ++y)
            for (int x = 0; x < Chunk::SIZE_X; ++x)
                center.tiles[z][y][x].block_id = 1;
    Chunk east;
    // Only the canonical east wall of the neighbour. Through the Rotate180
    // image of chunk (8,4) that wall is the face touching chunk (7,4).
    for (int z = 0; z < Chunk::SIZE_Z; ++z)
        for (int y = 0; y < Chunk::SIZE_Y; ++y)
            east.tiles[z][y][Chunk::SIZE_X - 1].block_id = 1;

    const auto build = [&](bool rotatedWall) {
        Chunk neighbour = east;
        if (!rotatedWall)
            for (int z = 0; z < Chunk::SIZE_Z; ++z)
                for (int y = 0; y < Chunk::SIZE_Y; ++y) {
                    neighbour.tiles[z][y][Chunk::SIZE_X - 1].block_id = 0;
                    neighbour.tiles[z][y][0].block_id = 1;
                }
        const auto view = std::make_shared<const Chunk>(neighbour);
        const ChunkMeshSnapshot snapshot{view, nullptr, {}, nullptr};
        const Tile air;
        const ChunkCoord coord{7, 0, 4};
        return mesher.build(center, coord, [&](int x, int y, int z) {
            const int64_t cx = floorDiv(x, Chunk::SIZE_X);
            const int64_t cz = floorDiv(z, Chunk::SIZE_Z);
            const int64_t cy = floorDiv(y, Chunk::SIZE_Y);
            const ChunkImage image = topology.canonicalChunk(cx, cy, cz);
            if (image.canonical.x == 7 && image.canonical.y == 0 &&
                image.canonical.z == 3) {
                const int lx = int(x - cx * Chunk::SIZE_X);
                const int ly = int(y - cy * Chunk::SIZE_Y);
                const int lz = int(z - cz * Chunk::SIZE_Z);
                return ChunkMesher::Neighbour(snapshot, lx, ly, lz, image.turn);
            }
            return ChunkMesher::Neighbour(&air);
        });
    };
    const auto countPosX = [](const ChunkMesh& mesh) {
        int count = 0;
        for (const auto& v : mesh.vertices)
            if (v.nx == 1.f) ++count;
        return count;
    };
    const auto rotated = build(true);
    EQUAL(countPosX(rotated), 0,
          "the rotated canonical wall culls the shared east face");
    const auto identity = build(false);
    EQUAL(countPosX(identity) > 0, true,
          "the same wall on the canonical west side does not cull it");
}

TEST(sphere_chunk_raycast_and_edit_cross_side_midpoint) {
    SphereSeamFixture f;
    for (const int cz : {3, 4}) f.loadChunk(7, cz);
    WorldEditor editor{f.chunks, &f.sunlight, f.assets.getStorage<Block>()};

    const int localY = 8;
    const int worldY = SphereSeamFixture::BASE_Y + localY;
    // Only the rotated quadrant at unwrapped (128, 64) is solid.
    f.canonicalTile(127, localY, 63).block_id = 1;
    f.chunks.markModified({7, unsigned(SphereSeamFixture::BASE_Y / 16), 3});

    // Travel in the caller's unwrapped chart from x=126 into x=128.
    const auto hit =
        castTileRay(f.chunks, 126.5, worldY + .5, 64.5, 1, 0, 0, 8);
    CHECK(hit.has_value());
    if (hit) {
        EQUAL(hit->tx, 127, "canonical hit x");
        EQUAL(hit->tz, 63, "canonical hit z");
        EQUAL(hit->normal.x, -1.f, "unwrapped normal faces the ray");
        EQUAL(hit->placementOffset.z, 1,
              "placement cell is the identity image");
        EQUAL(hit->position.x, 128.f, "hit position stays unwrapped");
    }

    // The placement offset resolves to the canonical identity quadrant.
    const TilePos unwrappedTarget{127, worldY, 64};
    EQUAL(int(editor.placeBlock(unwrappedTarget, 2)), int(EditStatus::Applied),
          "place at the identity image");
    EQUAL(int(f.tile(127, localY, 64).block_id), 2,
          "edited canonical identity tile");
}

TEST(sphere_chunk_sunlight_crosses_side_midpoint) {
    SphereSeamFixture f;
    for (unsigned y = 0; y < 2; ++y) {
        // The two canonical chunks meeting at the right side midpoint.
        test::fill(f.load({7, y, 0}), 1);
        test::fill(f.load({7, y, 7}), 1);
    }
    const int source = 126;
    const auto carve = [&](int x, int y, int z) {
        const TileImage image = f.chunks.topology().canonicalTile(x, z);
        f.canonicalTile(image.canonical.x, y, image.canonical.z).block_id = 0;
    };
    for (int y = 20; y < 32; ++y) carve(source, y, 8);
    for (int x = source; x <= source + 17; ++x) carve(x, 20, 8);
    f.light();
    for (int distance = 0; distance <= 17; ++distance)
        f.expectSun(source + distance, 20, 8, std::max(0, 15 - distance));
}

TEST(sphere_chunk_block_light_crosses_side_midpoint) {
    SphereBlockLightFixture f;
    for (unsigned y = 0; y < 2; ++y) {
        f.load({7, y, 0});
        f.load({7, y, 7});
        const unsigned slab = unsigned(SphereSeamFixture::BASE_Y / 16) + y;
        f.blockLight.markChunkChanged({7, slab, 0});
        f.blockLight.markChunkChanged({7, slab, 7});
    }
    const int y = SphereSeamFixture::BASE_Y + 20;
    // A lamp just inside the identity quadrant at the right side midpoint.
    // Its rotated image is adjacent to canonical chunk (7, 7).
    EQUAL(int(f.editor.setBlock({126, y, 8}, 4)), int(EditStatus::Applied),
          "place the lamp");
    f.relight();
    const auto lamp = [](int distance) {
        return int(std::lround(15 * (1 - distance / 15.0)));
    };
    EQUAL(int(f.tile(126, 20, 8).lightLevel.artificial_light), 0,
          "the lamp cell is opaque");
    EQUAL(int(f.tile(127, 20, 8).lightLevel.artificial_light), lamp(1),
          "light inside the identity quadrant");
    EQUAL(int(f.tile(128, 20, 8).lightLevel.artificial_light), lamp(2),
          "light crosses the rotated side-midpoint image");
    EQUAL(int(f.tile(129, 20, 8).lightLevel.artificial_light), lamp(3),
          "light continues in the rotated image");
}

TEST(sphere_chunk_work_queue_uses_nearest_image_distance) {
    CameraWorkQueue queue;
    queue.setTopology(SurfaceTopology::forSphere(256));
    queue.insert({15, 0, 15});
    queue.insert({0, 0, 0});
    const Vec3 focus{16 * 16 + 8.f, 8.f, 8.f};
    const auto order = queue.ordered(focus, false);
    EQUAL(order.size(), size_t(2), "both canonical chunks are queued");
    CHECK((order.front() == ChunkCoord{15, 0, 15}));
    // The seam image of (15,15) is the signed chunk containing the focus.
    const ChunkImage image = queue.imageOf({15, 0, 15}, focus);
    EQUAL(image.unwrapped.x, 16, "nearest signed image x");
    EQUAL(image.unwrapped.z, 0, "nearest signed image z");
    EQUAL(int(image.turn), int(SurfaceTurn::Rotate180), "image turn");
}

TEST(sphere_topology_region_rings_and_nearest_images) {
    const SurfaceTopology topology = SurfaceTopology::forSphere(256);
    const auto images = topology.regionImages(-1, -1, 1, 1);
    EQUAL(images.size(), size_t(9), "signed 3x3 region ring");
    int canonical = 0;
    for (const auto& image : images) {
        CHECK(image.canonicalX >= 0 && image.canonicalX < topology.regionsX());
        CHECK(image.canonicalZ >= 0 && image.canonicalZ < topology.regionsZ());
        if (image.canonicalX == 0 && image.canonicalZ == 0) ++canonical;
    }
    CHECK(canonical >= 1);

    const RegionImage origin{0, 0, 0, 0, SurfaceTurn::Identity};
    const RegionImage nearest = topology.nearestRegionImage(origin, -1, -1);
    CHECK(nearest.unwrappedX <= 0 && nearest.unwrappedZ <= 0);
}
