#include "world/editing/world_editor.hpp"
#include "world_fixture.hpp"

namespace {
ChunkMesh mesh(const Chunk& chunk, ChunkCoord coord = {}) {
    test::Assets assets;
    ChunkMesher mesher(assets);
    const Tile air;
    return mesher.build(chunk, coord, [&](int, int, int) { return &air; });
}
void expectQuads(const ChunkMesh& result, size_t count) {
    EQUAL(result.vertices.size(), count * 4, "quad vertices");
    EQUAL(result.indices.size(), count * 6, "triangle indices");
    for (auto index : result.indices) CHECK(index < result.vertices.size());
}

float triangleArea(const BlockVertex& a, const BlockVertex& b,
                   const BlockVertex& c) {
    const Vec3 u{b.x - a.x, b.y - a.y, b.z - a.z};
    const Vec3 v{c.x - a.x, c.y - a.y, c.z - a.z};
    const Vec3 cross{u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z,
                     u.x * v.y - u.y * v.x};
    CHECK(cross.x * a.nx + cross.y * a.ny + cross.z * a.nz > 0);
    CHECK(a.nx == b.nx && a.ny == b.ny && a.nz == b.nz);
    CHECK(a.nx == c.nx && a.ny == c.ny && a.nz == c.nz);
    return std::sqrt(cross.x * cross.x + cross.y * cross.y +
                     cross.z * cross.z) *
           .5f;
}

template <typename Include>
float area(const ChunkGeometry& result, Include include) {
    float sum = 0;
    for (size_t i = 0; i < result.indices.size(); i += 3) {
        const auto& a = result.vertices.at(result.indices[i]);
        const auto& b = result.vertices.at(result.indices[i + 1]);
        const auto& c = result.vertices.at(result.indices[i + 2]);
        if (include(a) && include(b) && include(c))
            sum += triangleArea(a, b, c);
    }
    return sum;
}
}  // namespace

TEST(mesh_empty) {
    Chunk chunk;
    expectQuads(mesh(chunk), 0);
}

TEST(mesh_isolated_block) {
    Chunk chunk;
    chunk.tiles[8][8][8].block_id = 1;
    expectQuads(mesh(chunk), 6);
}

TEST(mesh_sea_depth_at_slab_boundary) {
    const test::Assets assets;
    Chunk chunk;
    const Tile air;
    const Tile water{
        .liquid = LiquidType::Water, .liquidLevel = 255, .lightLevel = {}};
    chunk.tiles[7][0][7] = water;
    ChunkMesher mesher(assets);
    const auto result = mesher.build(
        chunk, {0, 2, 0},
        [&](int, int y, int) { return y < 32 ? &water : &air; }, {}, {},
        [](int, int) {
            return std::pair{20, WaterSurface{33, 1, 0, {}, false, 255}};
        });
    size_t tops = 0;
    for (const auto& vertex : result.water.vertices) {
        if (vertex.ny < .99f) continue;
        ++tops;
        const float alpha = float(vertex.tint >> 24) / 255.f;
        CHECK(WaterSurface::depthFromAlpha(alpha) > 10.f);
        EQUAL((vertex.tint >> 16) & 255u, 0u, "ocean ripples");
    }
    EQUAL(tops, size_t(4), "single sea top");
}

TEST(mesh_river_step_edges) {
    const test::Assets assets;
    const Tile air;
    Chunk chunk;
    for (int x : {7, 8}) {
        for (int y = 0; y <= 4; ++y) chunk.tiles[8][y][x].block_id = 1;
        auto& water = chunk.tiles[8][5][x];
        water.liquid = LiquidType::Water;
        water.liquidLevel = x == 7 ? 192 : 96;
        water.waterOrigin = WaterOrigin::Reservoir;
    }
    const auto column = [&](int x, int z) -> std::pair<int, WaterSurface> {
        if (z != 8 || (x != 7 && x != 8)) return {-1, {}};
        return {4, {6, 0, 1, {1, 0}, false, chunk.tiles[8][5][x].liquidLevel}};
    };
    const auto result = ChunkMesher(assets).build(
        chunk, {}, [&](int, int, int) { return &air; }, {}, {}, column);
    size_t highEdge = 0, lowEdge = 0, between = 0;
    const float high = 5 + 192 / 255.f, low = 5 + 96 / 255.f;
    for (const auto& v : result.water.vertices) {
        CHECK(v.y >= 5);
        if (v.x != 8) continue;
        if (v.ny == 1 && v.y == high) ++highEdge;
        if (v.ny == 1 && v.y == low) ++lowEdge;
        if (v.nx == 1 && (v.y == high || v.y == low)) ++between;
    }
    EQUAL(highEdge, 2u, "higher top meets the step face");
    EQUAL(lowEdge, 2u, "lower top meets the step face");
    EQUAL(between, 4u, "one face closes the step");

    const auto side = Chunk::cell(9, 5, 8);
    const Tile bank{.block_id = 1, .lightLevel = {}};
    chunk.setCell(side, bank);
    const auto cube = ChunkMesher(assets).build(
        chunk, {}, [&](int, int, int) { return &air; }, {}, {}, column);
    chunk.setCell(side, bank, TileShape::make(TileShapeProfile::Wall10));
    const auto partial = ChunkMesher(assets).build(
        chunk, {}, [&](int, int, int) { return &air; }, {}, {}, column);
    const auto sideFace = [](const BlockVertex& v) {
        return v.x == 9 && v.nx > .99f && v.z >= 8 && v.z <= 9;
    };
    EQUAL(area(cube.water, sideFace), 0.f, "the cube closes the water face");
    CHECK(std::abs(area(partial.water, sideFace) - .9f * (low - 5)) < 1e-5f);
}

TEST(mesh_water_side_joins_partial_blocks_across_chunk_edge) {
    const test::Assets assets;
    const ChunkMesher mesher(assets);
    constexpr int Y = 5, Z = 8;
    constexpr uint8_t Level = 192;
    constexpr float Head = Level / 255.f;
    const Tile air;
    const Tile rock{.block_id = 1, .lightLevel = {}};
    Chunk left, right;
    right.setCell(Chunk::cell(0, Y, Z), rock,
                  TileShape::make(TileShapeProfile::Ramp));
    const auto neighbor = [&](int x, int y, int z) -> ChunkMesher::Neighbour {
        if (x == Chunk::SIZE_X && y == Y && z == Z) return {right, 0, y, z};
        return &air;
    };
    const auto column = [](int, int) -> std::pair<int, WaterSurface> {
        return {-1, {}};
    };
    const auto sideFace = [](const BlockVertex& v) {
        return v.x == Chunk::SIZE_X && v.nx > .99f;
    };
    for (bool slab : {false, true}) {
        const Tile water{.block_id = uint8_t(slab),
                         .liquid = LiquidType::Water,
                         .waterOrigin = WaterOrigin::Local,
                         .liquidLevel = Level,
                         .lightLevel = {}};
        left.setCell(
            Chunk::cell(Chunk::SIZE_X - 1, Y, Z), water,
            slab ? TileShape::make(TileShapeProfile::Slab) : TileShape{});
        const auto result = mesher.build(left, {}, neighbor, {}, {}, column);
        // The adjacent ramp rises along the side. A submerged source slab
        // covers an additional triangle under the exposed water face.
        const float expected = .5f * (Head * Head - (slab ? .25f : 0.f));
        CHECK(std::abs(area(result.water, sideFace) - expected) < 1e-5f);
    }
    constexpr uint8_t Tailwater = 153;
    Tile upper = left.tiles[Z][Y][Chunk::SIZE_X - 1];
    upper.waterOrigin = WaterOrigin::Reservoir;
    left.setCell(Chunk::cell(Chunk::SIZE_X - 1, Y, Z), upper,
                 TileShape::make(TileShapeProfile::Slab));
    auto lower = upper;
    lower.block_id = 0;
    lower.liquidLevel = Tailwater;
    right.setCell(Chunk::cell(0, Y, Z), lower);
    const auto graded = [](int x, int z) -> std::pair<int, WaterSurface> {
        if (z == Z && (x == Chunk::SIZE_X - 1 || x == Chunk::SIZE_X))
            return {Y - 1,
                    {.surfaceY = Y + 1,
                     .reach = 1,
                     .flow = {1, 0},
                     .topFill = x == Chunk::SIZE_X - 1 ? Level : Tailwater,
                     .gradedRiver = true}};
        return {-1, {}};
    };
    const auto result = mesher.build(left, {}, neighbor, {}, {}, graded);
    CHECK(std::abs(area(result.water, sideFace) - (Level - Tailwater) / 255.f) <
          1e-5f);
}

TEST(mesh_waterfall_covers_partial_cliff_face) {
    const test::Assets assets;
    const Tile air;
    const Tile rock{.block_id = 1, .lightLevel = {}};
    const Tile water{.liquid = LiquidType::Water,
                     .waterOrigin = WaterOrigin::Reservoir,
                     .liquidLevel = 255,
                     .lightLevel = {}};
    Chunk chunk;
    chunk.setCell(Chunk::cell(8, 4, 8), rock,
                  TileShape::make(TileShapeProfile::Ramp));
    chunk.setCell(Chunk::cell(8, 5, 8), water);
    chunk.setCell(Chunk::cell(9, 3, 8), water);
    bool wetSlab = false;
    const auto column = [&](int x, int z) -> std::pair<int, WaterSurface> {
        if (z == 8 && x == 8)
            return {4, {.surfaceY = 6, .reach = 1, .flow = {1, 0}}};
        if (z == 8 && x == 9 && wetSlab)
            return {4, {.surfaceY = 5, .reach = 1, .topFill = 192}};
        if (z == 8 && x == 9)
            return {2, {.surfaceY = 4, .reach = 1, .flow = {1, 0}}};
        return {-1, {}};
    };
    const auto fallFace = [](const BlockVertex& v) {
        return v.nx > .99f && v.x >= 9 &&
               v.x <= 9 + 2 * ChunkMesher::SeamOverlap && v.y >= 4 &&
               v.y <= 5 && v.z >= 8 && v.z <= 9;
    };
    const auto build = [&] {
        return ChunkMesher(assets).build(
            chunk, {}, [&](int, int, int) { return &air; }, {}, {}, column);
    };
    CHECK(std::abs(area(build().water, fallFace) - 1.f) < 1e-5f);
    chunk.setCell(Chunk::cell(9, 4, 8), rock,
                  TileShape::make(TileShapeProfile::Slab));
    CHECK(std::abs(area(build().water, fallFace) - .5f) < 1e-5f);
    wetSlab = true;
    auto shallow = water;
    shallow.block_id = rock.block_id;
    shallow.liquidLevel = 192;
    chunk.setCell(Chunk::cell(9, 4, 8), shallow,
                  TileShape::make(TileShapeProfile::Slab));
    CHECK(std::abs(area(build().water, fallFace) - (1 - 192 / 255.f)) < 1e-5f);
}

TEST(mesh_excavated_river_drop_joins_across_slabs) {
    const test::Assets assets;
    const ChunkMesher mesher(assets);
    const Tile air;
    const Tile solid{.block_id = 1, .lightLevel = {}};
    const Tile river{.liquid = LiquidType::Water,
                     .waterOrigin = WaterOrigin::Reservoir,
                     .liquidLevel = 255,
                     .lightLevel = {}};
    const Tile pool{.liquid = LiquidType::Water,
                    .waterOrigin = WaterOrigin::Local,
                    .liquidLevel = 64,
                    .lightLevel = {}};
    constexpr int X = 8, Z = 8, Bottom = Chunk::SIZE_Y - 2;
    constexpr int Lip = Chunk::SIZE_Y + 1;
    const auto tile = [&](int x, int y, int z) -> const Tile& {
        if (z == Z && x == X && y == Lip) return river;
        if (z == Z && x >= X && x <= X + 1) {
            if (y == Bottom) return pool;
            if (y < Bottom) return solid;
        }
        return air;
    };
    const auto column = [&](int x, int z) -> std::pair<int, WaterSurface> {
        if (x == X && z == Z)
            return {Lip - 1, {.surfaceY = Lip + 1, .reach = 1, .flow = {1, 0}}};
        return {-1, {}};
    };
    for (unsigned slab : {0u, 1u}) {
        Chunk chunk;
        const int y0 = slab * Chunk::SIZE_Y;
        for (int y = 0; y < Chunk::SIZE_Y; ++y)
            for (int x : {X, X + 1}) chunk.tiles[Z][y][x] = tile(x, y + y0, Z);
        const auto neighbor = [&](int x, int y, int z) {
            return &tile(x, y, z);
        };
        const auto connected = mesher.build(
            chunk, {0, slab, 0}, neighbor, {}, {}, column, nullptr, nullptr,
            [&](int x, int y, int z) {
                if (x == X && z == Z && y >= Bottom && y < Lip)
                    return ChunkMesher::DropSample{1.f, Lip, Bottom};
                return ChunkMesher::DropSample{};
            });
        const auto dry =
            mesher.build(chunk, {0, slab, 0}, neighbor, {}, {}, column);
        float lowest = 100, highest = -100, poolHeight = -1;
        for (const auto& v : connected.water.vertices) {
            const float y = y0 + v.y;
            if (v.nx > .99f && v.x == X + 1 && v.layer == -3) {
                CHECK(std::abs(v.tx - (Lip + 1 - y)) < 1e-4f);
                lowest = std::min(lowest, y);
                highest = std::max(highest, y);
            }
            if (v.ny > .99f && v.x == X + 2) poolHeight = y;
        }
        if (slab == 0) {
            CHECK(std::abs(lowest - (Bottom + 64.f / 255)) < 1e-4f);
            EQUAL(highest, float(Chunk::SIZE_Y), "drop reaches the slab above");
            CHECK(std::abs(poolHeight - lowest) < 1e-4f);
        } else {
            EQUAL(lowest, float(Chunk::SIZE_Y), "drop meets the slab below");
            EQUAL(highest, float(Lip + 1), "drop joins the river");
        }
        CHECK(std::ranges::none_of(dry.water.vertices, [&](const auto& v) {
            const float y = y0 + v.y;
            return v.layer == -3 && y < Lip && y > Bottom + 1;
        }));
    }
}

TEST(mesh_water_top_clips_to_rotated_ramp) {
    Chunk chunk;
    const Tile wetRamp{.block_id = 1,
                       .liquid = LiquidType::Water,
                       .liquidLevel = 128,
                       .lightLevel = {}};
    for (int turn = 0; turn < 4; ++turn) {
        chunk.setCell(Chunk::cell(15, 3, 2), wetRamp,
                      TileShape::make(TileShapeProfile::Ramp).rotated(turn));
        const auto result = mesh(chunk);
        float surface = 0;
        for (size_t i = 0; i < result.water.indices.size(); i += 3) {
            const auto& a = result.water.vertices[result.water.indices[i]];
            if (a.ny < .999f) continue;
            const auto& b = result.water.vertices[result.water.indices[i + 1]];
            const auto& c = result.water.vertices[result.water.indices[i + 2]];
            CHECK(a.layer == -2.f && b.layer == -2.f && c.layer == -2.f);
            surface += triangleArea(a, b, c);
            CHECK(std::abs(a.y - (3 + 128.f / 255)) < .0001f);
        }
        CHECK(std::abs(surface - 128.f / 255) < .0001f);

        // Submerging the ramp must leave only the actual free surface.
        chunk.tiles[2][3][15].liquidLevel = 255;
        chunk.tiles[2][4][15] = Tile{
            .liquid = LiquidType::Water, .liquidLevel = 255, .lightLevel = {}};
        const auto flooded = mesh(chunk);
        CHECK(area(flooded.water, [](const auto& v) {
                  return std::abs(v.ny) > .99f && v.y == 4;
              }) == 0);
        CHECK(area(flooded.water,
                   [](const auto& v) { return v.ny > .99f && v.y == 5; }) == 1);
        chunk.tiles[2][4][15] = {};
    }
}

TEST(mesh_graded_river_joins_across_chunk_edge) {
    const test::Assets assets;
    const ChunkMesher mesher(assets);
    const Tile air;
    const Tile solid{.block_id = 1, .lightLevel = {}};
    const Tile water{.liquid = LiquidType::Water,
                     .waterOrigin = WaterOrigin::Reservoir,
                     .liquidLevel = 128,
                     .lightLevel = {}};
    const auto column = [](int x, int z) -> std::pair<int, WaterSurface> {
        if (z != 8 || x < 14 || x > 17) return {-1, {}};
        const int surface = x < 16 ? 7 : 6;
        return {surface - 2,
                {.surfaceY = surface,
                 .reach = 1,
                 .flow = {1, 0},
                 .topFill = 128,
                 .gradedRiver = true}};
    };
    const auto sample = [&](int x, int z) { return column(x, z).second; };
    const auto high = sample(15, 8), low = sample(16, 8);
    const auto left = high.riverCorners(15, 8, sample);
    const auto right = low.riverCorners(16, 8, sample);
    EQUAL(left[0], high.height(), "the upstream terrace stays level");
    EQUAL(right[1], low.height(), "the downstream terrace stays level");
    EQUAL(left[1], right[0], "the descent shares its boundary");
    CHECK(left[0] > left[1] && right[0] > right[1]);
    const auto detached = [&](int x, int z) {
        auto water = sample(x, z);
        if (x >= 16) water.reach = 2;
        return water;
    };
    const auto flat = high.riverCorners(15, 8, detached);
    for (float y : flat) CHECK(std::abs(y - high.height()) < .0001f);

    for (unsigned cx : {0u, 1u}) {
        Chunk chunk;
        for (int x = cx ? 16 : 14; x < (cx ? 18 : 16); ++x)
            chunk.tiles[8][column(x, 8).second.topTile()][x % 16] = water;
        const auto mesh = mesher.build(
            chunk, {cx, 0, 0},
            [&](int x, int y, int z) {
                const auto [bed, wet] = column(x, z);
                if (y <= bed) return &solid;
                return wet.fills(y, bed) ? &water : &air;
            },
            {}, {}, column);
        const float face = cx ? 0 : 16;
        size_t slopedEdge = 0, internalSides = 0;
        for (const auto& vertex : mesh.water.vertices) {
            if (vertex.x != face) continue;
            if (vertex.ny > 0) {
                CHECK(vertex.nx > 0);
                CHECK(std::abs(vertex.y - (5.5f + 128 / 255.f)) < .0001f);
                ++slopedEdge;
            } else if (std::abs(vertex.nx) > .99f) {
                ++internalSides;
            }
        }
        CHECK(slopedEdge > 0);
        EQUAL(internalSides, 0u, "a shared ramp edge has no vertical riser");
    }
}

TEST(mesh_liquid_ramps_follow_transfers_and_preserve_volume) {
    const test::Assets assets;
    const ChunkMesher mesher(assets);
    const Tile air;
    for (const auto kind : {LiquidType::Water, LiquidType::Lava}) {
        Chunk chunk;
        constexpr int y = 5;
        constexpr float head = 128 / 255.f;
        auto& liquid = chunk.tiles[8][y][8];
        liquid.liquid = kind;
        liquid.liquidLevel = 128;
        liquid.waterOrigin = WaterOrigin::Local;
        ChunkMesher::LiquidMotions motions;
        auto& motion = motions[Chunk::cell(8, y, 8)];
        motion.kind = kind;
        for (float direction : {1.f, -1.f, 0.f}) {
            motion.outgoing = {direction, 0};
            const auto result = mesher.build(
                chunk, {}, [&](int, int, int) { return &air; }, {}, {}, {},
                nullptr, &motions);
            float volume = 0, left = 0, right = 0;
            for (size_t i = 0; i < result.water.indices.size(); i += 3) {
                const auto& a = result.water.vertices[result.water.indices[i]];
                const auto& b =
                    result.water.vertices[result.water.indices[i + 1]];
                const auto& c =
                    result.water.vertices[result.water.indices[i + 2]];
                CHECK(a.y <= y + 1);
                if (a.ny <= 0) continue;
                const float area = std::abs((b.x - a.x) * (c.z - a.z) -
                                            (b.z - a.z) * (c.x - a.x)) *
                                   .5f;
                volume += area * ((a.y + b.y + c.y) / 3 - y);
                for (const auto& v : {a, b, c}) {
                    if (v.x == 8) left = v.y;
                    if (v.x == 9) right = v.y;
                }
            }
            CHECK(std::abs(volume - head) < .0001f);
            if (direction)
                CHECK((left - right) * direction > .1f);
            else
                CHECK(left == right);
        }
        chunk.tiles[8][y][9] = liquid;
        motion.incoming = {1, 0};
        motion.outgoing = {0, 1};
        const auto turn = mesher.build(
            chunk, {}, [&](int, int, int) { return &air; }, {}, {}, {}, nullptr,
            &motions);
        bool sloped = false;
        for (const auto& v : turn.water.vertices) {
            if (v.ny <= 0) continue;
            if (v.x == 9) CHECK(std::abs(v.y - (y + head)) < .0001f);
            if (v.x < 9 && v.nz > .01f) sloped = true;
        }
        CHECK(sloped);

        chunk.tiles[8][y][9] = {};
        auto overSlab = liquid;
        overSlab.block_id = 1;
        overSlab.liquidLevel = 192;
        chunk.setCell(Chunk::cell(8, y, 8), overSlab,
                      TileShape::make(TileShapeProfile::Slab));
        const auto shallow = mesher.build(
            chunk, {}, [&](int, int, int) { return &air; }, {}, {}, {}, nullptr,
            &motions);
        sloped = false;
        for (const auto& v : shallow.water.vertices) {
            if (v.ny <= 0) continue;
            CHECK(v.y > y + .5f && v.y <= y + 1);
            sloped |= v.nz > .01f;
        }
        CHECK(sloped);
    }
}

TEST(mesh_liquid_shared_motion_and_pool_edges) {
    const test::Assets assets;
    const ChunkMesher mesher(assets);
    const Tile air;
    const auto halo = [&](int, int, int) { return &air; };
    Chunk chunk;
    Tile water{.liquid = LiquidType::Water,
               .waterOrigin = WaterOrigin::Local,
               .liquidLevel = 128,
               .lightLevel = {}};
    for (int x = 6; x <= 8; ++x)
        for (int z = 6; z <= 8; ++z) chunk.tiles[z][4][x] = water;
    ChunkMesher::LiquidMotions motions;
    motions[Chunk::cell(7, 4, 7)] = {LiquidType::Water, {}, {1, 0}};
    const auto film =
        mesher.build(chunk, {}, halo, {}, {}, {}, nullptr, &motions);
    for (const auto& v : film.water.vertices) {
        CHECK(v.x == std::floor(v.x) && v.z == std::floor(v.z));
        CHECK(std::abs(v.y - (4 + 128 / 255.f)) < 1e-5f);
    }
    for (bool local : {true, false}) {
        Chunk mouth;
        water.waterOrigin = WaterOrigin::Reservoir;
        mouth.tiles[5][4][5] = water;
        auto& receiver = mouth.tiles[5][4][6];
        receiver = water;
        receiver.waterOrigin =
            local ? WaterOrigin::Local : WaterOrigin::Reservoir;
        receiver.liquidLevel = 223;
        const auto column = [&](int x, int z) -> std::pair<int, WaterSurface> {
            if (z == 5 && x == 5)
                return {3,
                        {.surfaceY = 5,
                         .reach = 1,
                         .flow = {1, 0},
                         .topFill = 128,
                         .gradedRiver = true}};
            if (z == 5 && x == 6)
                return {3,
                        {.surfaceY = 5,
                         .body = local ? 0u : 3u,
                         .edited = local,
                         .topFill = 223}};
            return {-1, {}};
        };
        const auto result = mesher.build(mouth, {}, halo, {}, {}, column);
        int shared = 0;
        for (const auto& v : result.water.vertices) {
            if (v.x != 6) continue;
            CHECK(v.nx == 0 || v.ny > 0);
            if (v.ny <= 0) continue;
            CHECK(std::abs(v.y - (4 + 223 / 255.f)) < 1e-5f);
            if (v.layer == LiquidLayer::River) CHECK(v.u == 0 && v.v == 0);
            ++shared;
        }
        CHECK(shared >= 4);
    }

    // A full local inlet carries its current over the lip even without
    // a river column. Foam belongs only to the edge touching the drop.
    Chunk spill;
    water.waterOrigin = WaterOrigin::Local;
    spill.tiles[7][4][8] = water;
    motions[Chunk::cell(7, 6, 7)] = {LiquidType::Water, {1, 0}, {}};
    const auto sheet =
        mesher.build(spill, {}, halo, {}, {}, {}, nullptr, &motions,
                     [](int x, int y, int z) {
                         if (x == 7 && z == 7 && y >= 4 && y <= 6)
                             return ChunkMesher::DropSample{1, 7, 4};
                         return ChunkMesher::DropSample{};
                     });
    bool inlet = false, foam = false;
    for (const auto& v : sheet.water.vertices) {
        if (v.ny <= 0) continue;
        if (v.y == 7) {
            CHECK(v.layer == LiquidLayer::Current && v.u == 1);
            inlet = true;
        } else {
            CHECK(((v.tint & 255) == 0) == (v.x == 8));
            foam |= v.x == 8;
        }
    }
    CHECK(inlet && foam);

    Chunk fall;
    auto& lower = fall.tiles[5][4][5];
    lower.liquid = LiquidType::Lava;
    lower.liquidLevel = 16;
    fall.tiles[5][5][5] = lower;
    motions[Chunk::cell(5, 4, 5)] = {LiquidType::Lava, {}, {}, true};
    motions[Chunk::cell(5, 5, 5)] = {LiquidType::Lava, {}, {-3, 0}};
    const auto moving =
        mesher.build(fall, {}, halo, {}, {}, {}, nullptr, &motions);
    bool bridge = false, ramp = false;
    for (const auto& v : moving.water.vertices) {
        if (v.layer != LiquidLayer::LavaFlow) continue;
        bridge |= v.ny == 0 && v.y == 5 && v.u == 0;
        ramp |= v.ny > 0 && v.u == -1;
    }
    CHECK(bridge && ramp);
    // No interior cap or gap once the short-lived transfer expires.
    const auto settled = mesher.build(fall, {}, halo);
    bool joined = false;
    for (const auto& v : settled.water.vertices) {
        if (v.ny > 0) CHECK(v.y > 5);
        if (v.ny == 0 && v.y == 5) joined = true;
        CHECK(v.layer == LiquidLayer::LavaFlow);
    }
    CHECK(joined);

    Chunk steps;
    steps.tiles[5][5][5] = lower;
    steps.tiles[5][4][5].block_id = 1;
    steps.tiles[5][4][4] = lower;
    const auto front = [](const auto& v) {
        return v.nx < -.99f && std::abs(v.x - 4.82f) < .001f;
    };
    for (const auto* events :
         {&motions, static_cast<ChunkMesher::LiquidMotions*>(nullptr)}) {
        const auto ledge =
            mesher.build(steps, {}, halo, {}, {}, {}, nullptr, events);
        CHECK(std::abs(area(ledge.water, front) - 1.f) < .001f);
        for (int sign : {-1, 1}) {
            const float side = area(ledge.water, [sign](const auto& v) {
                return sign * v.nz > .99f && v.x >= 4.81f && v.x <= 5;
            });
            CHECK(std::abs(side - .18f) < .001f);
        }
        for (const auto& v : ledge.water.vertices)
            CHECK(v.layer == LiquidLayer::LavaFlow);
    }
    const auto emptyLip = mesher.build(steps, {}, halo);
    steps.tiles[5][5][4] = lower;
    steps.tiles[5][5][4].liquidLevel = 1;
    const auto wetLip = mesher.build(steps, {}, halo);
    CHECK(emptyLip.water.indices == wetLip.water.indices);
    CHECK(emptyLip.water.vertices.size() == wetLip.water.vertices.size());
    for (size_t i = 0; i < emptyLip.water.vertices.size(); ++i) {
        const auto& a = emptyLip.water.vertices[i];
        const auto& b = wetLip.water.vertices[i];
        CHECK(a.x == b.x && a.y == b.y && a.z == b.z && a.layer == b.layer);
    }
    steps.tiles[5][5][4] = {};
    steps.tiles[5][5][4].block_id = 1;
    CHECK(area(mesher.build(steps, {}, halo).water, front) == 0);
    // A deeper channel has a full air cell between the lip and pool.
    steps.tiles[5][5][4] = {};
    steps.tiles[5][4][4] = {};
    steps.tiles[5][3][4] = lower;
    steps.tiles[5][3][5].block_id = 1;
    const auto deep = mesher.build(steps, {}, halo);
    CHECK(std::abs(area(deep.water, front) - 2.f) < .001f);
    for (const auto& v : deep.water.vertices) {
        if (v.ny > .99f && v.y > 5) CHECK(v.u == -1 && v.v == 0);
        if (front(v)) CHECK(v.layer == LiquidLayer::LavaFlow);
    }
    steps.tiles[5][4][4] = lower;
    const auto inFlight = mesher.build(steps, {}, halo);
    CHECK(inFlight.water.indices == deep.water.indices);
    CHECK(std::abs(area(inFlight.water, front) - 2.f) < .001f);
    steps.tiles[5][4][4] = {};
    steps.tiles[5][4][4].block_id = 1;
    CHECK(area(mesher.build(steps, {}, halo).water, front) == 0);
    steps.tiles[5][4][4] =
        Tile{.liquid = LiquidType::Water, .liquidLevel = 255, .lightLevel = {}};
    CHECK(area(mesher.build(steps, {}, halo).water, front) == 0);

    Chunk border;
    border.tiles[5][1][15] = lower;
    border.tiles[5][0][15].block_id = 1;
    const auto across =
        mesher.build(border, {0, 1, 0}, [&](int x, int y, int z) {
            return x == 16 && y == 15 && z == 5 ? &lower : &air;
        });
    CHECK(std::abs(area(across.water,
                        [](const auto& v) {
                            return v.nx > .99f &&
                                   std::abs(v.x - 16.18f) < .001f;
                        }) -
                   2.f) < .001f);
    CHECK(moving.waterTops.empty() && moving.lakeSurface.mixed);
}

TEST(mesh_greedy_prism) {
    Chunk chunk;
    chunk.tiles[8][8][8].block_id = 1;
    chunk.tiles[8][8][9].block_id = 1;
    auto result = mesh(chunk);
    expectQuads(result, 6);
    float area = 0;
    for (size_t i = 0; i < result.vertices.size(); i += 4) {
        const auto& a = result.vertices[i];
        const auto& b = result.vertices[i + 1];
        const auto& d = result.vertices[i + 3];
        const float ux = b.x - a.x, uy = b.y - a.y, uz = b.z - a.z;
        const float vx = d.x - a.x, vy = d.y - a.y, vz = d.z - a.z;
        const float cx = uy * vz - uz * vy;
        const float cy = uz * vx - ux * vz;
        const float cz = ux * vy - uy * vx;
        area += std::sqrt(cx * cx + cy * cy + cz * cz);
    }
    // 10 exposed unit faces, each grown by the seam overlap on every side.
    CHECK(area > 10.0f && area < 10.1f);
}

TEST(mesh_chunk_seam) {
    test::Assets assets;
    ChunkMesher mesher(assets);
    Chunk chunk;
    chunk.tiles[7][6][15].block_id = 1;
    Tile air, solid;
    solid.block_id = 1;
    bool sawNeighbour = false;
    const auto result =
        mesher.build(chunk, {2, 3, 4}, [&](int x, int y, int z) {
            if (x == 48 && y == 54 && z == 71) {
                sawNeighbour = true;
                return &solid;
            }
            return &air;
        });
    CHECK(sawNeighbour);
    expectQuads(result, 5);
    // Positions are chunk-local (chunk {2,3,4} starts at 32,48,64).
    constexpr float e = ChunkMesher::SeamOverlap * 1.01f;
    for (const auto& vertex : result.vertices) {
        CHECK(vertex.x >= 15 - e && vertex.x <= 16 + e);
        CHECK(vertex.y >= 6 - e && vertex.y <= 7 + e);
        CHECK(vertex.z >= 7 - e && vertex.z <= 8 + e);
    }
}

TEST(mesh_material_light) {
    Chunk chunk;
    chunk.tiles[8][8][8].block_id = 1;
    chunk.tiles[8][8][8].lightLevel.sun_exposure = 3;
    const auto result = mesh(chunk);
    expectQuads(result, 6);
    for (const auto& vertex : result.vertices) {
        EQUAL(vertex.layer, 7.0f, "material array layer");
        // Light comes from the GPU light volume, never from vertex tint.
        EQUAL(vertex.tint, 0xFFFFFFFFu, "neutral tint");
    }
}

TEST(mesh_merges_across_light) {
    Chunk chunk;
    chunk.tiles[8][8][8].block_id = 1;
    chunk.tiles[8][8][9].block_id = 1;
    chunk.tiles[8][8][8].lightLevel.sun_exposure = 15;
    chunk.tiles[8][8][9].lightLevel.sun_exposure = 2;
    // Different light levels no longer split greedy quads.
    expectQuads(mesh(chunk), 6);
}

TEST(mesh_winding) {
    Chunk chunk;
    chunk.tiles[8][8][8].block_id = 1;
    const auto result = mesh(chunk);
    expectQuads(result, 6);
    for (size_t i = 0; i < result.indices.size(); i += 3) {
        const auto& a = result.vertices[result.indices[i]];
        const auto& b = result.vertices[result.indices[i + 1]];
        const auto& c = result.vertices[result.indices[i + 2]];
        const float ux = b.x - a.x, uy = b.y - a.y, uz = b.z - a.z;
        const float vx = c.x - a.x, vy = c.y - a.y, vz = c.z - a.z;
        const float dot = (uy * vz - uz * vy) * a.nx +
                          (uz * vx - ux * vz) * a.ny +
                          (ux * vy - uy * vx) * a.nz;
        CHECK(dot > 0);
    }
}

TEST(mesh_shape_surfaces) {
    const Tile solid{.block_id = 1, .lightLevel = {}};
    const auto everything = [](const BlockVertex&) { return true; };
    for (uint8_t profile = 1; profile <= 24; ++profile) {
        float referenceArea = 0;
        for (uint8_t rotation = 0; rotation < 4; ++rotation) {
            const auto shape = TileShape::make(TileShapeProfile(profile),
                                               TileFacing(rotation));
            Chunk chunk;
            chunk.setCell(Chunk::cell(8, 8, 8), solid, shape);
            const auto result = mesh(chunk);
            const float total = area(result, everything);
            const auto surface = tile_geometry::surface(shape);
            size_t triangles = 0;
            for (unsigned i = 0; i < surface.count; ++i)
                triangles += surface.faces[i].count - 2;
            EQUAL(result.indices.size(), triangles * 3, "exterior triangles");
            if (rotation == 0) referenceArea = total;
            CHECK(std::abs(total - referenceArea) < 1e-5f);
            if (profile >= 12 && profile <= 23) {
                std::vector<Vec3> topNormals;
                for (const auto& v : result.vertices)
                    if (v.ny > 0) {
                        const Vec3 n{v.nx, v.ny, v.nz};
                        if (std::find(topNormals.begin(), topNormals.end(),
                                      n) == topNormals.end())
                            topNormals.push_back(n);
                    }
                EQUAL(topNormals.size(), 2u, "junction facet normals");
            }
        }
    }
}

TEST(mesh_partial_rim_depth) {
    Chunk chunk;
    const Tile solid{.block_id = 1, .lightLevel = {}};
    chunk.setCell(Chunk::cell(8, 8, 8), solid,
                  TileShape::make(TileShapeProfile::Slab));
    const auto result = mesh(chunk);
    float top = 10, bottom = -1;
    for (const auto& v : result.vertices) {
        if (v.ny != 0) continue;
        CHECK(v.tz == 0 || v.tz == 1);
        top = std::min(top, v.ty);
        bottom = std::max(bottom, v.ty);
    }
    CHECK(top == 0);
    CHECK(bottom == .5f);
}

TEST(mesh_shape_chunk_interfaces) {
    test::Assets assets;
    ChunkMesher mesher(assets);
    const Tile air{}, solid{.block_id = 1, .lightLevel = {}};
    const auto axisOf = [](const BlockVertex& v, int axis) {
        return axis == 0 ? v.x : axis == 1 ? v.y : v.z;
    };
    const auto check = [&](int axis, TileShape lowShape, TileShape highShape,
                           float lowArea, float highArea) {
        Chunk low, high;
        int lo[] = {7, 7, 7}, hi[] = {7, 7, 7};
        lo[axis] = 15;
        hi[axis] = 0;
        low.setCell(Chunk::cell(lo[0], lo[1], lo[2]), solid, lowShape);
        high.setCell(Chunk::cell(hi[0], hi[1], hi[2]), solid, highShape);
        const ChunkCoord highCoord{unsigned(axis == 0), unsigned(axis == 1),
                                   unsigned(axis == 2)};
        const auto neighbor = [&](int x, int y,
                                  int z) -> ChunkMesher::Neighbour {
            const int world[] = {x, y, z};
            for (int i = 0; i < 3; ++i)
                if (i != axis && world[i] != lo[i]) return &air;
            if (world[axis] == 15)
                return {&low.tiles[lo[2]][lo[1]][lo[0]], lowShape};
            if (world[axis] == 16)
                return {&high.tiles[hi[2]][hi[1]][hi[0]], highShape};
            return &air;
        };
        const auto left = mesher.build(low, {}, neighbor);
        const auto right = mesher.build(high, highCoord, neighbor);
        const auto atSeam = [&](float boundary) {
            return [&, boundary](const BlockVertex& v) {
                return axisOf(v, axis) == boundary;
            };
        };
        CHECK(std::abs(area(left, atSeam(16)) - lowArea) < 1e-5f);
        CHECK(std::abs(area(right, atSeam(0)) - highArea) < 1e-5f);
    };
    const auto slab = TileShape::make(TileShapeProfile::Slab);
    const auto ramp = TileShape::make(TileShapeProfile::Ramp);
    const auto corner = TileShape::make(TileShapeProfile::OuterCorner);
    const auto wall = TileShape::make(TileShapeProfile::Wall10);
    const auto thick = TileShape::make(TileShapeProfile::Wall75);
    check(0, {}, slab, .5f, 0);
    check(0, slab, {}, 0, .5f);
    check(2, {}, slab, .5f, 0);
    check(2, slab, {}, 0, .5f);
    check(0, ramp, ramp.rotated(2), .25f, .25f);
    check(0, ramp, ramp, 0, 0);
    check(0, corner, ramp, 0, 0);
    check(0, wall, wall.rotated(2), .1f, .1f);
    check(0, thick, thick.rotated(2), .25f, .25f);
    check(1, {}, wall, .9f, 0);
    check(1, wall, {}, 0, .9f);
    check(1, {}, slab, 0, 0);
    // The cube above a slab has no occluder and keeps a greedy quad.
    check(1, slab, {}, 0, std::pow(1 + 2 * ChunkMesher::SeamOverlap, 2));
}

TEST(mesh_skips_hidden_chunks) {
    test::WorldFixture f;
    const ChunkCoord center{4, 4, 4};
    const ChunkCoord around[] = {center,    {5, 4, 4}, {3, 4, 4}, {4, 5, 4},
                                 {4, 3, 4}, {4, 4, 5}, {4, 4, 3}};
    for (const auto& coord : around) test::fill(f.load(coord), 1);
    for (int i = 0; i < 3; ++i) {
        f.chunks.update();
        f.wait();
    }
    // Solid and covered on all six faces: finished without a worker job.
    f.chunks.markDirty(center, true);
    f.chunks.update();
    EQUAL(f.chunks.meshInFlight(), size_t(0), "hidden chunk skips meshing");
    // A partial tile in the neighbour's touching layer also opens the boundary.
    WorldEditor editor(f.chunks, &f.sunlight, f.assets.getStorage<Block>());
    const TilePos neighbor{80, 72, 72};
    const auto wall = TileShape::make(TileShapeProfile::Wall10);
    CHECK(editor.setBlock(neighbor, 1, wall) == EditStatus::Applied);
    f.chunks.update();
    CHECK(f.chunks.meshInFlight(center));

    // Leave that job uncollected, then rotate the same material at the border.
    // The job retains its old shape snapshot and a new topology revision
    // queues.
    CHECK(editor.setBlock(neighbor, 1, wall.rotated(1)) == EditStatus::Applied);
    f.wait();
    f.chunks.update();
    CHECK(f.chunks.meshInFlight(center));
    f.wait();
    f.chunks.update();
    CHECK(!f.chunks.meshInFlight(center));

    const TilePos interior{72, 72, 72};
    CHECK(editor.setBlock(neighbor, 1) == EditStatus::Applied);
    CHECK(editor.setBlock(interior, 1, wall) == EditStatus::Applied);
    f.chunks.update();
    CHECK(f.chunks.meshInFlight(center));
    f.chunks.unregister(center);
    f.wait();
    f.chunks.update();
    CHECK(!f.chunks.isRegistered(center) && !f.chunks.meshInFlight(center));
}

TEST(mesh_local_positions_overlap) {
    // An L of blocks: on the +Z plane a 3-wide quad meets a 1-wide quad in
    // a T-junction at (1, 1).
    Chunk chunk;
    for (int x = 0; x < 3; ++x) chunk.tiles[5][0][x].block_id = 1;
    chunk.tiles[5][1][0].block_id = 1;
    const auto result = mesh(chunk, {40, 30, 20});
    constexpr float e = ChunkMesher::SeamOverlap;
    for (const auto& v : result.vertices) {
        CHECK(v.x >= -e * 1.01f && v.x <= 16 + e * 1.01f);
        CHECK(v.y >= -e * 1.01f && v.y <= 16 + e * 1.01f);
        CHECK(v.z >= -e * 1.01f && v.z <= 16 + e * 1.01f);
    }
    float lowerTop = -1, upperBottom = 99, lowerLeft = 99;
    for (size_t i = 0; i < result.vertices.size(); i += 4) {
        if (result.vertices[i].nz < .5f) continue;  // +Z faces only
        float minY = 99, maxY = -99, minX = 99, maxX = -99;
        for (size_t k = i; k < i + 4; ++k) {
            minY = std::min(minY, result.vertices[k].y);
            maxY = std::max(maxY, result.vertices[k].y);
            minX = std::min(minX, result.vertices[k].x);
            maxX = std::max(maxX, result.vertices[k].x);
        }
        if (maxX > 2) {  // the 3-wide quad
            lowerTop = maxY;
            lowerLeft = minX;
        } else {
            upperBottom = minY;
        }
    }
    // The quads overlap across the shared edge instead of just touching.
    CHECK(lowerTop > 1 && upperBottom < 1 && lowerTop > upperBottom);
    CHECK(lowerLeft < 0);
}
