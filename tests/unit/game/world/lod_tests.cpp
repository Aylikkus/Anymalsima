#include <bit>
#include <chrono>
#include <limits>
#include <map>
#include <set>

#include "render/renderer_api.hpp"
#include "selector_fixture.hpp"
#include "test.hpp"
#include "test_assets.hpp"
#include "world/chunk/chunk_manager.hpp"
#include "world/chunk/chunk_mesher.hpp"
#include "world/climate/world_calendar.hpp"
#include "world/generation/location_generator.hpp"
#include "world/hydrology/surface_ice.hpp"
#include "world/lod/cave_lod.hpp"
#include "world/lod/cave_mesh.hpp"
#include "world/lod/detail_coverage.hpp"
#include "world/lod/lod_cover.hpp"
#include "world/preview/preview_symbols.hpp"
#include "world/save/chunk_codec.hpp"
#include "world/save/world_meta.hpp"
#include "world/topology/surface_topology.hpp"

namespace {
World worldForLod(int width = 6, int depth = 6, int height = 430) {
    World world{};
    world.width = width;
    world.height = depth;
    world.genSettings.width = width;
    world.genSettings.height = depth;
    world.genSettings.height_seed = 1234;
    world.genSettings.feature_seed = 5678;
    world.regions.resize(width * depth);
    for (int z = 0; z < depth; ++z)
        for (int x = 0; x < width; ++x) {
            auto& r = world.regions[z * width + x];
            r = test::regionAt(height);
            r.coord = {unsigned(x), unsigned(z)};
            r.land = LandType::HILLS;
        }
    test::bindSelector(world);
    return world;
}
std::atomic_bool running{false};
bool close(float a, float b, float tolerance = .0001f) {
    return std::abs(a - b) <= tolerance;
}
using Edge = std::array<int, 3>;
std::map<Edge, int> boundary(const TerrainLod::Mesh& mesh, int axis,
                             float value) {
    std::map<Edge, int> result;
    for (const auto& v : mesh.vertices) {
        if (v.layer != -1 || !close(axis == 0 ? v.x : v.z, value)) continue;
        result[{int(v.x * 2), int(v.y * 2), int(v.z * 2)}] = 1;
    }
    return result;
}
}  // namespace
TEST(lod_surface_matches_chunks) {
    test::Assets assets;
    auto world = worldForLod();
    world.regions[2 * 6 + 2].addOperation(TerrainOp::Ridge);
    for (auto& r : world.regions) r.vegetation = VegetationType::GRASS;
    Soil soil{};
    soil.id = 1;
    soil.name = "lod_soil";
    soil.block_name = "block2";
    soil.topsoil_block_name = "block3";
    soil.depth_m = {4, 4};
    soil.placement = {SoilPlacement{}};
    assets.setData<Soil>({soil});
    SurfaceSampler sampler(world, assets);
    LocationGenerator generator;
    LayersGenerator geology(world.genSettings, &assets);
    for (unsigned rz : {1u, 2u})
        for (unsigned rx : {1u, 2u}) {
            const auto& r = world.regions[rz * 6 + rx];
            const auto neighborhood =
                TerrainNeighborhood::capture(world, {rx, rz}, assets);
            TerrainSampler terrain(neighborhood);
            const auto layers = geology.get(r);
            const unsigned cx = rx * 8 + 7, cz = rz * 8 + 7;
            const auto columns = terrain.columns(cx, cz);
            for (unsigned cy : {23u, 24u, 25u, 26u}) {
                Chunk chunk{};
                generator.generateChunk(chunk, {cx, cy, cz},
                                        {rx * 8, 0, rz * 8}, r, layers, {},
                                        &columns);
                for (int z = 0; z < 16; ++z)
                    for (int x = 0; x < 16; ++x) {
                        const auto c = sampler.column(cx * 16 + x, cz * 16 + z);
                        EQUAL(c.surfaceY, columns.columns[z * 16 + x].surface_y,
                              "surface");
                        for (int y = 0; y < 16; ++y) {
                            const auto& t = chunk.tiles[z][y][x];
                            const int wy = cy * 16 + y;
                            const bool wet = c.water.fills(wy, c.surfaceY);
                            CHECK((t.liquid == LiquidType::Water) == wet);
                            if (wet)
                                EQUAL(int(t.liquidLevel), 255, "full cell");
                            if (wy <= c.surfaceY)
                                EQUAL(sampler.materialAt(cx * 16 + x, wy,
                                                         cz * 16 + z),
                                      assets.getMaterialAlbedoLayer(
                                          assets.getStorage<Block>()
                                              .get(t.block_id)
                                              .material),
                                      "material at depth");
                            if (wy == c.surfaceY)
                                EQUAL(c.material,
                                      sampler.materialAt(cx * 16 + x, wy,
                                                         cz * 16 + z),
                                      "exposed material");
                        }
                    }
            }
        }
    // A boundary-height surface occupies the slab below the boundary.
    // Air classification and the unloaded query use the same interval.
    ChunkColumnInputs raised;
    for (auto& c : raised.columns) {
        c.surface_y = 380;
        c.water = {400};
    }
    CHECK(!generator.isAirChunk({0, 24, 0}, raised));
    CHECK(generator.isAirChunk({0, 25, 0}, raised));
    Chunk water{};
    const auto& region = world.regions.front();
    generator.generateChunk(water, {0, 24, 0}, {0, 0, 0}, region,
                            geology.get(region), {}, &raised);
    const auto& cell = water.tiles[0][15][0];
    CHECK(cell.liquid == LiquidType::Water);
    for (float eye : {399.99f, 400.f, 400.01f}) {
        const Tile air{};
        const bool loaded =
            WaterSurface{}.submerged(eye, -1, eye < 400.f ? &cell : &air);
        const bool unloaded = raised.columns.front().water.submerged(eye, 380);
        CHECK(loaded == unloaded);
        CHECK(loaded == (eye < 400.f));
    }
}
TEST(lod_cliff_cap_has_underside) {
    test::Assets assets;
    auto world = worldForLod();
    world.generatorVersion = WorldMeta::CliffFootSoilVersion;
    world.regions[1 * 6 + 1].addOperation(TerrainOp::Ridge);
    for (auto& region : world.regions)
        region.vegetation = VegetationType::GRASS;
    Soil soil{};
    soil.id = 1;
    soil.name = "cliff_soil";
    soil.block_name = "block2";
    soil.topsoil_block_name = "block3";
    soil.depth_m = {6, 6};
    soil.placement = {SoilPlacement{}};
    assets.setData<Soil>({soil});
    const auto topsoil = assets.getMaterialAlbedoLayer("block3");
    auto legacyWorld = worldForLod();
    legacyWorld.generatorVersion = WorldMeta::CliffArrowVersion;
    for (size_t i = 0; i < world.regions.size(); ++i)
        legacyWorld.regions[i] = world.regions[i];
    SurfaceSampler legacy(legacyWorld, assets);
    SurfaceSampler sampler(world, assets);
    const auto findFront = [&](int step) {
        const int half = step / 2;
        for (int z = step; z < 384 - step; z += step)
            for (int x = step; x < 384 - step; x += step) {
                const auto c = sampler.column(x + half, z + half);
                if (c.roofUnderY - c.floorY < 24) continue;
                const int nx = x + half + step, nz = z + half;
                const auto foot = sampler.column(nx, nz);
                if (foot.surfaceY + 8 >= c.roofUnderY ||
                    foot.material != topsoil ||
                    sampler.materialAt(x + half, c.floorY, nz) != topsoil)
                    continue;
                if (step == 1 && legacy.column(nx, nz).material == topsoil)
                    continue;
                return Vec2i{x, z};
            }
        throw std::runtime_error("Missing front edge of the cliff roof");
    };
    for (int spacing : {1, 2, 16, TerrainLod::RootSpacing}) {
        const int step = spacing == 1 ? 1 : 4;
        const auto [x, z] = findFront(step);
        const int size = TerrainLod::Cells * spacing;
        const TerrainLod::Patch patch{x / size * size, z / size * size,
                                      spacing};
        const auto mesh =
            TerrainLod::build(patch, sampler, running, 16, false, false, false);
        const auto c = sampler.column(x + step / 2, z + step / 2);
        const float gap = c.roofUnderY - 5;
        if (spacing == 1) {
            // This neighboring ground used to read the tall roof edge as
            // an eroded hillside. Point and chunk generation must agree.
            const int nx = x + 1;
            const auto data = TerrainNeighborhood::capture(
                world, {unsigned(nx / 128), unsigned(z / 128)}, assets);
            TerrainSampler terrain(data);
            const auto batch =
                terrain.columns(nx / Chunk::SIZE_X, z / Chunk::SIZE_Z);
            const auto& ground =
                batch.columns[z % Chunk::SIZE_Z * Chunk::SIZE_X +
                              nx % Chunk::SIZE_X];
            CHECK(!ground.overhang());
            CHECK(ground.soil.count > 0);
            EQUAL(int(ground.soil.layers[0].block_id), 3, "soil at cliff foot");
        }
        bool floor = false, underside = false, top = false, wall = false;
        for (size_t i = 0; i < mesh.indices.size(); i += 3) {
            const auto& a = mesh.vertices[mesh.indices[i]];
            const auto& b = mesh.vertices[mesh.indices[i + 1]];
            const auto& d = mesh.vertices[mesh.indices[i + 2]];
            const bool inside = std::min({a.x, b.x, d.x}) == x &&
                                std::max({a.x, b.x, d.x}) == x + step &&
                                std::min({a.z, b.z, d.z}) == z &&
                                std::max({a.z, b.z, d.z}) == z + step;
            if (inside) {
                floor |=
                    a.ny > .9f && a.y == c.floorY + 1 && a.layer == topsoil;
                underside |= a.ny < -.9f && a.y == c.roofUnderY;
                top |= a.ny > .9f && a.y == c.surfaceY + 1;
            }
            if (a.x != x + step || b.x != x + step || d.x != x + step ||
                std::min({a.z, b.z, d.z}) >= z + step ||
                std::max({a.z, b.z, d.z}) <= z)
                continue;
            const float bottom = std::min({a.y, b.y, d.y});
            const float high = std::max({a.y, b.y, d.y});
            CHECK(bottom >= gap || high <= gap);
            wall |=
                a.nx > .9f && bottom >= c.roofUnderY && high == c.surfaceY + 1;
        }
        CHECK(floor);
        CHECK(underside);
        CHECK(top);
        CHECK(wall);
    }
}

TEST(lod_natural_shape_geometry) {
    test::Assets assets;
    auto world = worldForLod();
    world.generatorVersion = WorldMeta::GeneratorVersion;
    SurfaceSampler sampler(world, assets);
    int foundX = -1, foundZ = -1;
    for (int z = 256; z < 288 && foundX < 0; ++z)
        for (int x = 256; x < 288; ++x) {
            if (sampler.column(x, z).groundShape.code()) {
                foundX = x;
                foundZ = z;
                break;
            }
        }
    CHECK(foundX >= 0);
    const auto column = sampler.column(foundX, foundZ);
    const TerrainLod::Patch patch{256, 256, 1};
    const auto mesh = TerrainLod::build(patch, sampler, running);
    const float middle =
        TerrainLod::meshHeight(patch, sampler, foundX + .5f, foundZ + .5f);
    const auto height =
        tile_geometry::supportHeight(column.groundShape, .5f, .5f);
    CHECK(height);
    CHECK(close(middle, column.surfaceY + *height));
    // A natural ramp has a sloped top surface and both actual endpoints in
    // the stepped patch; the old cube top would have one flat quad instead.
    bool low = false, high = false, sloped = false;
    for (const auto& v : mesh.vertices) {
        if (v.x < foundX - .0001f || v.x > foundX + 1.0001f ||
            v.z < foundZ - .0001f || v.z > foundZ + 1.0001f ||
            v.layer != column.material)
            continue;
        low |= close(v.y, float(column.surfaceY));
        high |= close(v.y, float(column.surfaceY + 1));
        sloped |= v.ny > .01f && v.ny < .99f;
    }
    CHECK(low && high && sloped);
}

TEST(lod_shape_cube_gap_closed) {
    // A same-level cube neighbour of a sloped shaped cell has no wall in the
    // stepped cube path; the shaped cell must draw the exposed part of the
    // cube's face or the sky shows through from above.
    test::Assets assets;
    auto world = worldForLod();
    auto edits = std::make_shared<EditMap>();
    auto edit = std::make_shared<ColumnEdit>();
    edit->waterY.fill(-1);
    for (int z = 0; z < 16; ++z)
        for (int x = 0; x < 16; ++x) {
            const int i = ColumnEdit::index(x, z);
            edit->groundY[i] = 400;
            edit->groundBlock[i] = 1;
        }
    constexpr int RampX = 8, RampZ = 8;
    edit->groundShape[ColumnEdit::index(RampX, RampZ)] =
        TileShape::make(TileShapeProfile::DiagonalRamp);
    edit->finish();
    (*edits)[editKey(17, 17)] = std::move(edit);
    SurfaceSampler sampler(world, assets, nullptr, edits);
    const TerrainLod::Patch patch{17 * 16, 17 * 16, 1};
    const auto mesh = TerrainLod::build(patch, sampler, running);
    // The ramp's +X edge rises from y=400.5 to 401; the cube beside it is at
    // y=401. A vertical quad on x=281 must close the upper half.
    constexpr int edge = 17 * 16 + RampX + 1;
    const auto cubeWall = [](const BlockVertex& vertex) {
        return vertex.nx < -.99f && std::abs(vertex.x - edge) < .001f &&
               vertex.z >= float(17 * 16 + RampZ) - .001f &&
               vertex.z <= float(17 * 16 + RampZ + 1) + .001f &&
               vertex.y > 400.99f;
    };
    CHECK(std::ranges::any_of(mesh.vertices, cubeWall));

    // At a patch boundary the cube owns its wall. The ramp's patch must
    // leave that wall to the cube's patch or both will cover the same plane.
    const auto ramp = TerrainLod::build({edge - TerrainLod::Cells, patch.z, 1},
                                        sampler, running);
    const auto cube = TerrainLod::build({edge, patch.z, 1}, sampler, running);
    CHECK(!std::ranges::any_of(ramp.vertices, cubeWall));
    CHECK(std::ranges::any_of(cube.vertices, cubeWall));
}

TEST(lod_geology_order_independent) {
    test::Assets assets;
    auto world = worldForLod();
    LayersGenerator first(world.genSettings, &assets),
        second(world.genSettings, &assets);
    auto rock = assets.getStorage<Rock>().items[0];
    rock.id = 2;
    rock.name = "second_rock";
    rock.block_name = "block2";
    rock.body_size_m = {5, 25};
    auto original = assets.getStorage<Rock>().items[0];
    original.body_size_m = {5, 25};
    assets.setData<Rock>({original, rock});
    const auto expected = first.get(world.regions[14]);
    for (auto it = world.regions.rbegin(); it != world.regions.rend(); ++it)
        second.get(*it);
    const auto actual = second.get(world.regions[14]);
    EQUAL(expected.size(), actual.size(), "layer count");
    for (size_t i = 0; i < actual.size(); ++i) {
        EQUAL(expected[i].block_id, actual[i].block_id, "rock");
        EQUAL(expected[i].thickness_m, actual[i].thickness_m, "thickness");
        EQUAL(expected[i].depth_from_surface_m, actual[i].depth_from_surface_m,
              "depth");
    }
}
TEST(lod_stepped_surface_and_bands) {
    test::Assets assets;
    auto world = worldForLod();
    SurfaceSampler sampler(world, assets);
    const TerrainLod::Patch patch{256, 256, 1};
    const auto mesh = TerrainLod::build(patch, sampler, running);
    CHECK(!mesh.indices.empty());
    EQUAL(mesh.bands.size(), size_t(4), "chunk bands");
    for (int z = 256; z < 288; ++z)
        for (int x = 256; x < 288; ++x) {
            const int height = sampler.height(x, z) + 1;
            bool found = false;
            for (const auto& v : mesh.vertices)
                if (v.x == x && v.z == z && v.y == height && v.ny == 1 &&
                    v.layer >= 0) {
                    found = true;
                    break;
                }
            CHECK(found);
            const auto& band =
                mesh.bands[(z - 256) / 16 * 2 + (x - 256) / 16].ground;
            CHECK(band.minY <= (height - 1) / 16);
            CHECK(band.maxY >= (height - 1) / 16);
        }
    CHECK(mesh.bytes() < TerrainLod::UploadBudget);
}
TEST(lod_polar_snow_surface) {
    test::Assets assets;
    auto world = worldForLod(16, 16);
    world.generatorVersion = WorldMeta::PolarPackVersion;
    for (auto& region : world.regions) {
        region.temperature_c = -42;
        region.humidity = .9f;
    }
    SurfaceSampler sampler(world, assets);
    auto exterior = std::make_shared<snow::polar::SurfaceSnapshot>();
    exterior->block = 3;
    const int x = 0, z = 16;
    const int ground = sampler.height(x, z);
    const float top = ground + 8.25f;
    auto packEdits = std::make_shared<snow::PackTops>();
    (*packEdits)[{x, z}] = std::lround(double(top) * snow::UnitsPerCubicMetre);
    exterior->fixture = TilePos{x, ground + 1, z};
    (*packEdits)[{x + 1, z}] = 0;  // shaft fully cleared through the pack
    exterior->edits[{0, 1}] = std::move(packEdits);
    sampler.setSnow(exterior);
    EQUAL(sampler.height(x, z), ground, "raw ground stays available");
    EQUAL(sampler.exteriorHeight(x - sampler.width(), z), top, "wrap");
    EQUAL(sampler.packTop(x + 1, z), 0.f, "removed run masks fixture stock");
    CHECK(sampler.exteriorHeight(x - 1, z) > sampler.height(x - 1, z) + 1);
    EQUAL(TerrainLod::meshHeight({0, 0, 1}, sampler, .5f, z + .5f), top,
          "stepped cap includes fractional surface");
    const auto mesh = TerrainLod::build({0, 0, 1}, sampler, running);
    const auto material = sampler.column(x, z).material;
    EQUAL(sampler.column(x, z).rockMaterial, material,
          "steep smooth LOD faces retain the snow material");
    const auto bare = sampler.column(x + 1, z);
    CHECK(bare.rockMaterial != material);
    CHECK(std::ranges::any_of(mesh.vertices, [&](const auto& vertex) {
        return vertex.x == x && vertex.z == z && vertex.y == top &&
               vertex.ny == 1 && vertex.layer == material;
    }));
    // The worker's per-point LOD sampling agrees with the generation
    // batch on both sides of a chunk boundary.
    auto natural = std::make_shared<snow::polar::SurfaceSnapshot>();
    natural->block = 3;
    sampler.setSnow(natural);
    snow::polar::Baselines baseline(world);
    const auto neighborhood =
        TerrainNeighborhood::capture(world, {0, 0}, assets);
    TerrainSampler terrain(neighborhood);
    size_t packed = 0;
    for (unsigned cx : {0u, 1u}) {
        const auto columns = terrain.columns(cx, 0);
        for (int lz = 0; lz < Chunk::SIZE_Z; ++lz)
            for (int lx = 0; lx < Chunk::SIZE_X; ++lx) {
                const int tx = int(cx) * Chunk::SIZE_X + lx;
                const auto& column = columns.columns[lz * Chunk::SIZE_X + lx];
                if (!column.generatedWet && column.slope < 1)
                    EQUAL(terrain.snowSlope(tx, lz), column.snowSlope,
                          "identical grade on both paths");
                const auto pack = baseline.at(tx, lz, column);
                packed += bool(pack);
                const auto expected =
                    pack ? float(double(snow::projectedPackTop(*pack)) /
                                 snow::UnitsPerCubicMetre)
                         : 0.f;
                EQUAL(sampler.packTop(tx, lz), expected, "chunk and LOD stock");
            }
    }
    CHECK(packed != 0);
    sampler.setSnow(exterior);
    const auto bands = TerrainLod::sampleBands(0, 1, sampler);
    CHECK(bands.ground.minY <= ground / Chunk::SIZE_Y);
    CHECK(bands.ground.maxY >= int(top) / Chunk::SIZE_Y);
}

TEST(lod_ice_grave_refines_clipped_polar_root) {
    using namespace TerrainLod;
    test::Assets assets;
    auto world = worldForLod(16, 17, 690);
    world.generatorVersion = WorldMeta::IceGraveVersion;
    for (int x = 0; x < world.width; ++x) {
        world.regions[x].addOperation(TerrainOp::PolarCap);
        auto& southern = world.regions[(world.height - 1) * world.width + x];
        southern.addOperation(TerrainOp::PolarCap);
        southern.land_height_m += 20 * (x % 3);
    }
    SurfaceSampler sampler(world, assets);
    auto snow = std::make_shared<snow::polar::SurfaceSnapshot>();
    snow->block = 3;
    sampler.setSnow(snow);
    const int depth = sampler.depth();
    const auto selected =
        select(sampler.width(), depth, {288.f, 710.f, float(depth - 8)}, 720,
               {}, false, 2.f, 128.f, std::nullopt, 256.f, 0, depth);
    const auto contains = [](const Patch& p, int x, int z) {
        return p.x <= x && x < p.x + p.size() && p.z <= z &&
               z < p.z + p.zExtent();
    };
    for (const auto& p : selected) CHECK(p.z + p.zExtent() <= depth);
    const auto near = std::ranges::find_if(
        selected, [&](const Patch& p) { return contains(p, 288, depth - 1); });
    CHECK(near != selected.end());
    EQUAL(near->spacing, 1, "southern snow uses tile-resolution detail");
    CHECK(std::ranges::any_of(selected, [&](const Patch& p) {
        return contains(p, 288, 0) && p.spacing == 1;
    }));
    const Patch root{0, depth - 128, RootSpacing, 128};
    for (auto p = *near; p.spacing < RootSpacing;) {
        const auto ancestor = parent(p, depth);
        const auto parts = children(ancestor);
        CHECK(std::ranges::find(parts, p) != parts.end());
        p = ancestor;
        if (p.spacing == RootSpacing) CHECK(p == root);
    }

    const int x = near->x, z = near->z;
    const auto mesh = build(*near, sampler, running, 16, false, false, true);
    CHECK(!mesh.vertices.empty());
    for (int dz : {4, 12, 24}) {
        const float top = sampler.height(x + 4, z + dz) + 1 + 16;
        EQUAL(sampler.packTop(x + 4, z + dz), top, "fixed depth above relief");
        CHECK(std::ranges::any_of(mesh.vertices, [&](const auto& vertex) {
            return vertex.x == x + 4 && vertex.z == z + dz && vertex.y == top &&
                   vertex.ny == 1;
        }));
    }
    CHECK(!snow::polar::seasonChanges(world, x, z, x + 31, z + 31, 0, 180));
}

TEST(lod_seasonal_ice_hides_water_and_retains_snow) {
    test::Assets assets;
    auto world = worldForLod(6, 6, SEA_LEVEL_Y - 40);
    SurfaceSampler sampler(world, assets);
    constexpr int x = 64, z = 0;
    const auto water = sampler.waterAt(x, z);
    CHECK(water.wet());
    auto open = std::make_shared<snow::polar::SurfaceSnapshot>();
    open->initialPacks = false;
    open->iceBlock = 1;
    open->block = 3;
    sampler.setSnow(open);
    CHECK(sampler.waterAt(x, z).wet());

    const snow::ChunkColumn column{x / Chunk::SIZE_X, z / Chunk::SIZE_Z};
    auto lids = std::make_shared<snow::PackTops>();
    (*lids)[{x, z}] =
        std::lround(double(water.height()) * snow::UnitsPerCubicMetre);
    auto cold = std::make_shared<snow::polar::SurfaceSnapshot>(*open);
    cold->ice[column] = lids;
    sampler.setSnow(cold);
    CHECK(!sampler.waterAt(x, z).wet());
    EQUAL(sampler.exteriorHeight(x, z), water.height(), "fractional lid");
    const auto ice = sampler.column(x, z).material;

    auto snow = std::make_shared<snow::PackTops>();
    const float cap = water.height() + .125f;
    (*snow)[{x, z}] = std::lround(double(cap) * snow::UnitsPerCubicMetre);
    auto snowy = std::make_shared<snow::polar::SurfaceSnapshot>(*cold);
    snowy->loose[column] = snow;
    sampler.setSnow(snowy);
    EQUAL(sampler.exteriorHeight(x, z), cap, "snow atop fractional ice");
    CHECK(sampler.column(x, z).material != ice);
    sampler.setSnow(open);
    CHECK(sampler.waterAt(x, z).wet());
    CHECK(sampler.exteriorHeight(x, z) < water.height());
}

TEST(lod_excavation_at_world_bottom) {
    test::Assets assets;
    auto world = worldForLod();
    auto edit = std::make_shared<ColumnEdit>();
    edit->groundY.fill(430);
    edit->waterY.fill(-1);
    edit->groundY[ColumnEdit::index(1, 2)] = -1;
    auto edits = std::make_shared<EditMap>();
    edits->emplace(editKey(0, 0), edit);
    SurfaceSampler shaft(world, assets, nullptr, edits);
    const auto bands = TerrainLod::sampleBands(0, 0, shaft);
    EQUAL(bands.ground.minY, 0, "shaft walls reach the bottom slab");
    edit = std::make_shared<ColumnEdit>(*edit);
    edit->groundY[ColumnEdit::index(2, 2)] = 0;
    edits = std::make_shared<EditMap>();
    edits->emplace(editKey(0, 0), edit);
    SurfaceSampler sampler(world, assets, nullptr, edits);
    for (int x : {1, 2}) {
        const auto column = sampler.column(x, 2);
        EQUAL(column.surfaceY, x - 2, "edited ground at world bottom");
        EQUAL(column.snowTop, 0.f, "no snow in the shaft");
        EQUAL(sampler.surfaceMaterials(x, 2).first, column.material,
              "smooth and stepped material agree");
    }
    const auto mesh = TerrainLod::build({0, 0, 1}, sampler, running);
    CHECK(!mesh.indices.empty());
    bool floor = false;
    for (const auto& vertex : mesh.vertices) {
        if (vertex.ny < .99f) continue;
        CHECK(vertex.y > 0);
        floor |= vertex.y == 1;
    }
    CHECK(floor);
}

TEST(lod_partial_water_uses_volume_to_head) {
    test::Assets assets;
    auto world = worldForLod();
    constexpr int x = 1, z = 2, y = 430;
    auto edit = std::make_shared<ColumnEdit>();
    edit->groundY.fill(y);
    edit->waterY.fill(ColumnEdit::GeneratedWater);
    const int index = ColumnEdit::index(x, z);
    edit->groundBlock[index] = 1;
    edit->groundShape[index] = TileShape::make(TileShapeProfile::Ramp);
    auto edits = std::make_shared<EditMap>();
    edits->emplace(editKey(0, 0), edit);
    world.reservoirs = std::make_shared<Reservoirs>(nullptr);
    world.reservoirs->creditLocal({x, y, z}, 32, ReservoirExchange::Input);

    SurfaceSampler modern(world, assets, nullptr, edits);
    const auto water = modern.waterAt(x, z);
    CHECK(water.wet());
    EQUAL(water.topTile(), y, "wet ramp cell");
    CHECK(std::abs(water.topFill / 255.f - .5f) < .01f);
    const auto patch = TerrainLod::build({0, 0, 1}, modern, running);
    CHECK(!patch.water.indices.empty());
    float width = 0;
    for (const auto& vertex : patch.water.vertices)
        if (vertex.ny > .999f) width = std::max(width, vertex.z - z);
    CHECK(std::abs(width - water.topFill / 255.f) < .01f);
    world.reservoirs->setPartialCellWater(false);
    SurfaceSampler legacy(world, assets, nullptr, edits);
    CHECK(!legacy.waterAt(x, z).wet());
}

TEST(lod_feature_ice_cap_matches_region_and_wrap) {
    test::Assets assets;
    auto world = worldForLod(6, 6, SEA_LEVEL_Y - 40);
    for (auto& region : world.regions) region.temperature_c = 30;
    world.regions.front().addOperation(TerrainOp::Sheet);
    auto& coast = world.regions[1];
    coast.land_height_m = SEA_LEVEL_Y;
    SurfaceSampler sampler(world, assets);
    const auto water = sampler.waterAt(64, 32);
    CHECK(water.wet());
    int shoreX = -1, shoreZ = -1;
    for (int z = 0; z < 128 && shoreX < 0; ++z)
        for (int x = 128; x < 144 && shoreX < 0; ++x)
            if (sampler.waterAt(x, z).wet()) {
                shoreX = x;
                shoreZ = z;
            }
    CHECK(shoreX >= 128);
    const auto shoreWater = sampler.waterAt(shoreX, shoreZ);
    surface_ice::Regional regional(world);
    CHECK(regional.update(0));
    auto surface = std::make_shared<snow::polar::SurfaceSnapshot>();
    surface->initialPacks = false;
    surface->iceBlock = 1;
    surface->block = 3;
    surface->iceFeature =
        std::make_shared<const std::vector<uint8_t>>(regional.features());
    sampler.setSnow(surface);
    const float sheetTop = float(water.topTile() + 2);
    for (int x : {32, 64, 103, sampler.width() + 64})
        EQUAL(sampler.exteriorHeight(x, 0), sheetTop, "generated sheet cap");
    CHECK(sampler.waterAt(-64, 0).wet());
    const auto solidSheet = TerrainLod::build({32, 0, 2}, sampler, running);
    CHECK(!solidSheet.vertices.empty());
    CHECK(solidSheet.water.indices.empty());
    CHECK(std::ranges::any_of(solidSheet.vertices, [&](const auto& vertex) {
        return vertex.ny > .999f && vertex.y == sheetTop;
    }));

    CHECK(!coast.hasOperation(TerrainOp::Sheet));
    CHECK(!sampler.waterAt(shoreX, shoreZ).wet());
    const unsigned shoreCap = unsigned(shoreWater.topTile() + 1);
    EQUAL(sampler.exteriorHeight(shoreX, shoreZ), float(shoreCap + 1),
          "snow-covered ice extends into the coastal region");
    const auto terrain = TerrainNeighborhood::capture(world, {1, 0}, assets);
    const auto columns = TerrainSampler(terrain).columns(
        shoreX / Chunk::SIZE_X, shoreZ / Chunk::SIZE_Z);
    Chunk generated;
    LocationGenerator{}.generateChunk(
        generated,
        {unsigned(shoreX) / Chunk::SIZE_X, shoreCap / Chunk::SIZE_Y,
         unsigned(shoreZ) / Chunk::SIZE_Z},
        {}, coast, LayersGenerator(world.genSettings, &assets).get(coast), {},
        &columns, 1, 3);
    EQUAL(generated
              .tiles[shoreZ % Chunk::SIZE_Z][shoreCap % Chunk::SIZE_Y]
                    [shoreX % Chunk::SIZE_X]
              .block_id,
          uint8_t(3), "near shoreline has the same snow cap");
    const unsigned cap = unsigned(water.topTile() + 1);

    auto edits = std::make_shared<EditMap>();
    auto cleared = std::make_shared<ColumnEdit>();
    cleared->groundY.fill(int16_t(sampler.height(64, 0)));
    cleared->waterY.fill(ColumnEdit::GeneratedWater);
    cleared->removed = {{uint16_t(cap / Chunk::SIZE_Y),
                         {Chunk::cell(0, cap % Chunk::SIZE_Y, 0)}}};
    edits->emplace(editKey(4, 0), cleared);
    sampler.setEdits(edits);
    EQUAL(sampler.exteriorHeight(64, 0), float(cap), "snow cleared");
    CHECK(!sampler.waterAt(64, 0).wet());

    auto opening = std::make_shared<ColumnEdit>(*cleared);
    const int iceY = water.topTile();
    if (unsigned(iceY) / Chunk::SIZE_Y != cap / Chunk::SIZE_Y)
        opening->removed.insert(opening->removed.begin(),
                                {uint16_t(iceY / Chunk::SIZE_Y), {}});
    opening->removed.front().second.insert(
        opening->removed.front().second.begin(),
        Chunk::cell(0, iceY % Chunk::SIZE_Y, 0));
    auto opened = std::make_shared<EditMap>();
    opened->emplace(editKey(4, 0), opening);
    sampler.setEdits(opened);
    CHECK(sampler.waterAt(64, 0).wet());
}

TEST(lod_feature_ice_margin_curves_and_matches_generation) {
    test::Assets assets;
    auto world = worldForLod(6, 6, SEA_LEVEL_Y - 40);
    for (auto& region : world.regions) region.temperature_c = 25;
    world.regions[0].addOperation(TerrainOp::ThinIce);
    surface_ice::Regional ice(world);
    CHECK(ice.update(0));
    auto snow = std::make_shared<snow::polar::SurfaceSnapshot>();
    snow->block = 3;
    snow->initialPacks = false;
    snow->iceBlock = 1;
    snow->iceFeature =
        std::make_shared<const std::vector<uint8_t>>(ice.features());
    SurfaceSampler sampler(world, assets);
    sampler.setSnow(snow);

    std::set<int> margins;
    for (int z = 16; z < 112; z += 4) {
        int first = 24;
        for (int x = -24; x < 24; ++x) {
            const int wx = sampler.wrapX(x);
            const auto terrain = TerrainNeighborhood::capture(
                world, {unsigned(wx / 128), unsigned(z / 128)}, assets);
            const bool covered =
                TerrainSampler(terrain).featureIceDepth(wx, z) > 0;
            EQUAL(sampler.iceTop(x, z) > 0, covered, "LOD and chunk footprint");
            EQUAL(ice.featureAt(x, z), covered, "runtime footprint matches");
            if (covered) first = std::min(first, x);
        }
        margins.insert(first);
    }
    CHECK(margins.size() > 3);
}

TEST(lod_sphere_feature_ice_matches_chunks) {
    test::Assets assets;
    auto world = worldForLod(6, 6, SEA_LEVEL_Y - 40);
    world.setShape(WorldShape::SphereOctahedral);
    for (auto& region : world.regions) {
        region.temperature_c = 25;
        region.addOperation(TerrainOp::ThinIce);
    }
    surface_ice::Regional regional(world);
    CHECK(regional.update(0));
    auto snow = std::make_shared<snow::polar::SurfaceSnapshot>();
    snow->block = 3;
    snow->initialPacks = false;
    snow->iceBlock = 1;
    snow->iceFeature =
        std::make_shared<const std::vector<uint8_t>>(regional.features());
    // The regional ledger now carries the permanent feature ice for a sphere,
    // so LOD and chunks share the same footprint.
    SurfaceSampler sampler(world, assets);

    // Find a generated ocean column before the cover hides its water.
    const int n = world.width * WorldWrap::RegionSize;
    WaterSurface water;
    int foundX = -1, foundZ = -1;
    for (int z = 0; z < n && foundX < 0; z += 8)
        for (int x = 0; x < n && foundX < 0; x += 8)
            if (const auto candidate = sampler.waterAt(x, z); candidate.wet()) {
                water = candidate;
                foundX = x;
                foundZ = z;
            }
    CHECK(foundX >= 0);
    CHECK(regional.featureAt(foundX, foundZ));
    sampler.setSnow(snow);
    const auto terrain =
        TerrainNeighborhood::capture(world,
                                     {unsigned(foundX / WorldWrap::RegionSize),
                                      unsigned(foundZ / WorldWrap::RegionSize)},
                                     assets);
    CHECK(TerrainSampler(terrain).featureIceDepth(foundX, foundZ, true) > 0);
    // The generated ice lid and its one-tile snow cap appear before the
    // chunk loads, with water hidden under them.
    EQUAL(sampler.iceTop(foundX, foundZ), float(water.topTile() + 1),
          "ice lid");
    EQUAL(sampler.exteriorHeight(foundX, foundZ), float(water.topTile() + 2),
          "ice plus snow cap");
    CHECK(!sampler.waterAt(foundX, foundZ).wet());
    EQUAL(sampler.column(foundX, foundZ).material,
          assets.getMaterialAlbedoLayer(
              assets.getStorage<Block>().get(3).material),
          "snow cover material");
}

TEST(surface_ice_sphere_features_match_generation) {
    test::Assets assets;
    auto world = worldForLod(4, 4, SEA_LEVEL_Y - 40);
    world.setShape(WorldShape::SphereOctahedral);
    for (auto& region : world.regions) {
        region.temperature_c = 25;
        region.land_height_m = SEA_LEVEL_Y - 40;
    }
    // A sheet at the atlas corner; canonical (0, 3) is its west neighbour
    // across the seam and must pick up the thin coastal shelf.
    world.regions[0].addOperation(TerrainOp::Sheet);
    world.regions[3 * 4 + 0].land_height_m = SEA_LEVEL_Y + 10;
    surface_ice::Regional regional(world);
    CHECK(regional.update(0));
    const auto& features = regional.features();
    EQUAL(features[0], uint8_t(16), "sheet region has permanent ice");
    EQUAL(features[3 * 4 + 0], uint8_t(1),
          "sheet shelf crosses the atlas seam");

    // The blended ledger must agree with the per-chunk permanent ice rule.
    std::vector<std::unique_ptr<TerrainNeighborhood>> halos;
    std::vector<std::unique_ptr<TerrainSampler>> chunkSamplers;
    for (int rz = 0; rz < 4; ++rz)
        for (int rx = 0; rx < 4; ++rx) {
            halos.push_back(std::make_unique<TerrainNeighborhood>(
                TerrainNeighborhood::capture(
                    world, {unsigned(rx), unsigned(rz)}, assets)));
            chunkSamplers.push_back(
                std::make_unique<TerrainSampler>(*halos.back()));
        }
    const int n = world.width * WorldWrap::RegionSize;
    for (int z = 0; z < n; ++z)
        for (int x = 0; x < n; ++x) {
            const auto& chunk = *chunkSamplers[(z / WorldWrap::RegionSize) * 4 +
                                               x / WorldWrap::RegionSize];
            EQUAL(regional.featureAt(x, z),
                  chunk.featureIceDepth(x, z, true) > 0,
                  "sphere feature ledger matches the chunk rule");
        }
}

TEST(surface_ice_sphere_cold_columns_without_region_flags) {
    test::Assets assets;
    auto world = worldForLod(6, 6, SEA_LEVEL_Y - 40);
    world.setShape(WorldShape::SphereOctahedral);
    world.generatorVersion = WorldMeta::SphereSurfaceCoverVersion;
    world.min_temp_c = -22.f;
    world.max_temp_c = -18.f;
    for (auto& region : world.regions) region.temperature_c = -20.f;
    surface_ice::Regional ice(world);
    CHECK(ice.update(0));
    const int n = world.width * WorldWrap::RegionSize;
    int wetPoles = 0;
    for (const auto [x, z] :
         {std::pair{0, 0}, std::pair{n - 1, 0}, std::pair{0, n - 1},
          std::pair{n - 1, n - 1}, std::pair{n / 2, n / 2}}) {
        const auto halo =
            TerrainNeighborhood::capture(world,
                                         {unsigned(x / WorldWrap::RegionSize),
                                          unsigned(z / WorldWrap::RegionSize)},
                                         assets);
        TerrainSampler terrain(halo);
        for (bool sea : {true, false}) {
            EQUAL(terrain.featureIceDepth(x, z, sea), 16, "chunk ice sheet");
            EQUAL(ice.featureDepthAt(x, z, sea), 16, "regional ice sheet");
            EQUAL(ice.featureDepthAt(x, z - 2 * n, sea), 16,
                  "ice sheet is stable in an atlas image");
        }
        const auto columns =
            terrain.columns(x / Chunk::SIZE_X, z / Chunk::SIZE_Z);
        const auto& column =
            columns.columns[(z % Chunk::SIZE_Z) * Chunk::SIZE_X +
                            x % Chunk::SIZE_X];
        if (column.water.wet()) {
            EQUAL(column.iceDepth, 16, "generated polar water has ice");
            ++wetPoles;
        }
    }
    CHECK(wetPoles > 0);
}

TEST(lod_legacy_shelf_migrates_without_overwriting_edits) {
    test::Assets assets;
    std::vector<Block> blocks = assets.getStorage<Block>().items;
    blocks[1].name = "blocks.ice";
    blocks[2].name = "blocks.snow";
    assets.setData(std::move(blocks));
    auto world = worldForLod(6, 6, SEA_LEVEL_Y - 40);
    world.generatorVersion = WorldMeta::FeatureIceVersion;
    auto& region = world.regions.front();
    region.addOperation(TerrainOp::ThinIce);
    LocationGenerator generator;
    ThreadPool pool(1);
    ChunkManager chunks(generator, pool, nullptr, world, &assets);
    const auto terrain = TerrainNeighborhood::capture(world, {0, 0}, assets);
    TerrainSampler sampler(terrain);

    unsigned cx = 0, cz = 0;
    std::vector<Vec2i> exposed;
    ChunkColumnInputs legacy;
    for (unsigned z = 0; z < 8 && exposed.size() < 2; ++z)
        for (unsigned x : {0u, 7u}) {
            auto columns = sampler.columns(x, z);
            exposed.clear();
            for (int i = 0; i < int(columns.columns.size()); ++i) {
                auto& column = columns.columns[i];
                if (column.water.wet() && column.legacyIceDepth &&
                    !column.iceDepth)
                    exposed.emplace_back(i % Chunk::SIZE_X, i / Chunk::SIZE_X);
                column.iceDepth = column.legacyIceDepth;
            }
            if (exposed.size() >= 2) {
                cx = x;
                cz = z;
                legacy = std::move(columns);
                break;
            }
        }
    CHECK(exposed.size() >= 2);
    const unsigned cy = SEA_LEVEL_Y / Chunk::SIZE_Y;
    const int iceY = SEA_LEVEL_Y % Chunk::SIZE_Y;
    const int snowY = (SEA_LEVEL_Y + 1) % Chunk::SIZE_Y;
    CHECK(snowY > iceY);
    const ChunkCoord coord{cx, cy, cz};
    Chunk stored;
    generator.generateChunk(
        stored, coord, {}, region,
        LayersGenerator(world.genSettings, &assets).get(region), {}, &legacy, 2,
        3);
    const auto bare = exposed.front(), edited = exposed.back();
    CHECK(stored.tiles[bare.y][iceY][bare.x].block_id == 2);
    CHECK(stored.tiles[bare.y][snowY][bare.x].block_id == 3);
    stored.markRootEdited(Chunk::cell(edited.x, iceY, edited.y));
    chunks.registerChunk(
        coord, {}, &region,
        std::make_shared<const Bytes>(chunk_codec::encode(stored)));
    chunks.request(coord);
    for (int pass = 0; !chunks.isReady(coord); ++pass) {
        CHECK(pass < 16);
        chunks.update();
        CHECK(pool.wait_for(std::chrono::seconds(3)));
    }
    const auto& loaded = *chunks.getChunk(coord);
    CHECK(loaded.tiles[bare.y][iceY][bare.x].isLiquid());
    CHECK(loaded.tiles[bare.y][snowY][bare.x].isAir());
    EQUAL(loaded.tiles[edited.y][iceY][edited.x].block_id, 2,
          "explicitly edited ice persists");
}

TEST(lod_smooth_skirts_cover_edges) {
    test::Assets assets;
    auto world = worldForLod();
    SurfaceSampler sampler(world, assets);
    const TerrainLod::Patch coarse{256, 256, 4}, fine{384, 256, 2};
    const auto a = TerrainLod::build(coarse, sampler, running);
    const auto b = TerrainLod::build(fine, sampler, running);
    CHECK(!a.vertices.empty());
    CHECK(!b.vertices.empty());
    // Each patch's skirt along the shared edge reaches below both surfaces,
    // so any T-junction gap between them is closed.
    const auto lowest = [](const TerrainLod::Mesh& mesh, float normalX,
                           float z0, float z1) {
        float result = std::numeric_limits<float>::infinity();
        for (const auto& v : mesh.vertices)
            if (v.v == 1 && v.layer == -1 && v.nx == normalX &&
                close(v.x, 384) && v.z >= z0 && v.z <= z1)
                result = std::min(result, v.y);
        return result;
    };
    // The fine patch spans z 256..320 of the coarse edge.
    for (int z = 256; z < 320; ++z) {
        const float surface =
            std::min(TerrainLod::meshHeight(coarse, sampler, 384, z + .5f),
                     TerrainLod::meshHeight(fine, sampler, 384, z + .5f));
        const float coarseStart = z / 4 * 4, fineStart = z / 2 * 2;
        CHECK(lowest(a, 1, coarseStart, coarseStart + 4) < surface);
        CHECK(lowest(b, -1, fineStart, fineStart + 2) < surface);
    }
    CHECK(a.bytes() < TerrainLod::UploadBudget);
}
TEST(lod_stepped_boundary_walls) {
    test::Assets assets;
    auto world = worldForLod();
    world.regions[2 * 6 + 2].land_height_m = 500;
    world.regions[2 * 6 + 2].addOperation(TerrainOp::Ridge);
    SurfaceSampler generated(world, assets);
    auto edits = std::make_shared<EditMap>();
    for (int cz : {16, 17}) {
        auto edit = std::make_shared<ColumnEdit>();
        edit->waterY.fill(-1);
        for (int z = 0; z < 16; ++z)
            for (int x = 0; x < 16; ++x) {
                const int i = ColumnEdit::index(x, z);
                edit->groundY[i] = generated.height(320 + x, cz * 16 + z);
                if (x == 0) {
                    --edit->groundY[i];
                    edit->groundBlock[i] = 2;  // distinct from generated rock
                }
            }
        edits->emplace(editKey(20, cz), std::move(edit));
    }
    SurfaceSampler sampler(world, assets, nullptr, edits);
    const TerrainLod::Patch stepped{320, 256, 1};
    const auto mesh = TerrainLod::build(stepped, sampler, running);
    // Every boundary column has a side wall reaching below the lower of its
    // own top and the outside column, whatever the neighbour's resolution.
    for (int z = 256; z < 288; ++z) {
        const auto column = sampler.column(320, z);
        const int top = column.surfaceY + 1;
        const int outside = sampler.height(319, z) + 1;
        const float bottom =
            std::max(0, std::min(top, outside) - TerrainLod::SteppedSkirt);
        bool foundBottom = false, foundSurface = false;
        CHECK(column.material != sampler.materialAt(320, top - 2, z));
        for (const auto& v : mesh.vertices)
            if (v.v == 2 && v.nx == -1 && v.x == 320 && v.z >= z &&
                v.z <= z + 1 && v.u == top) {
                if (close(v.y, bottom) &&
                    v.layer == sampler.materialAt(320, int(bottom), z))
                    foundBottom = true;
                if (close(v.y, top - 2) && v.layer == column.material)
                    foundSurface = true;
            }
        CHECK(foundBottom);
        CHECK(foundSurface);
    }
}
TEST(lod_water_and_bounds) {
    test::Assets assets;
    auto world = worldForLod(2, 2, 350);
    SurfaceSampler sampler(world, assets);
    TerrainLod::Patch patch{0, 0, 8};
    const auto mesh = TerrainLod::build(patch, sampler, running);
    bool water = false, floor = false;
    for (const auto& v : mesh.vertices) {
        CHECK(v.x >= 0 && v.x <= 256 && v.z >= 0 && v.z <= 256);
        CHECK(v.layer != -2);
        if (v.y == 0) floor = true;
    }
    for (const auto& v : mesh.water.vertices) {
        water = true;
        CHECK(v.layer == -2);
        CHECK((v.tint & 0x00ff0000u) == 0);  // sea wave flag
        CHECK(v.y == SEA_LEVEL_Y + 1);
        CHECK(v.ny > 0);
    }
    CHECK(water);
    CHECK(floor);
    CHECK(mesh.bytes() < TerrainLod::UploadBudget);
    EQUAL(sampler.column(20, 20).water.surfaceY, SEA_LEVEL_Y + 1, "ocean");
    CHECK(mesh.water.bounds.minY == SEA_LEVEL_Y + 1);
    CHECK(mesh.water.bounds.maxY == SEA_LEVEL_Y + 1);

    // A dry strip below sea level and a rising bank straddle a chunk
    // boundary. Coarse water must honor both the footprint and its terrain.
    auto edits = std::make_shared<EditMap>();
    for (int cx : {0, 1}) {
        auto edit = std::make_shared<ColumnEdit>();
        for (int z = 0; z < 16; ++z)
            for (int x = 0; x < 16; ++x) {
                const int tx = cx * 16 + x;
                const int i = ColumnEdit::index(x, z);
                edit->groundY[i] = tx >= 22 ? 402 : 350;
                edit->waterY[i] = (tx >= 14 && tx < 18) || tx >= 22 ? -1 : 385;
                edit->groundBlock[i] = 1;
            }
        (*edits)[editKey(cx, 0)] = edit;
    }
    sampler.setEdits(edits);
    for (int spacing : {1, 2, 4, 8, 16, 64}) {
        const TerrainLod::Patch shore{0, 0, spacing};
        const auto shoreMesh = TerrainLod::build(shore, sampler, running, 4);
        CHECK(!shoreMesh.water.vertices.empty());
        for (size_t i = 0; i < shoreMesh.water.indices.size(); i += 3) {
            const auto& a =
                shoreMesh.water.vertices[shoreMesh.water.indices[i]];
            const auto& b =
                shoreMesh.water.vertices[shoreMesh.water.indices[i + 1]];
            const auto& c =
                shoreMesh.water.vertices[shoreMesh.water.indices[i + 2]];
            const float x = (a.x + b.x + c.x) / 3.f,
                        z = (a.z + b.z + c.z) / 3.f;
            if (a.ny == 0) {
                const int wetX = int(x - .25f * a.nx);
                const int wetZ = int(z - .25f * a.nz);
                const int dryX = int(x + .25f * a.nx);
                const int dryZ = int(z + .25f * a.nz);
                EQUAL(std::max({a.y, b.y, c.y}),
                      sampler.waterAt(wetX, wetZ).height(),
                      "wall starts at the higher water surface");
                EQUAL(std::min({a.y, b.y, c.y}),
                      float(sampler.height(dryX, dryZ) + 1),
                      "wall closes the exposed drop to dry ground");
                continue;
            }
            EQUAL(a.y, float(sampler.waterAt(int(x), int(z)).surfaceY),
                  "water triangle lies in the sampled footprint");
            CHECK(TerrainLod::meshHeight(shore, sampler, x, z) <= a.y + .001f);
        }
    }
    std::atomic_bool cancel{true};
    CHECK(TerrainLod::build(patch, sampler, cancel).vertices.empty());
}
TEST(lod_selection_coverage_balance) {
    const auto layout =
        TerrainLod::select(64000, 38400, {32000, 450, 19200}, 1080,
                           [](const auto& p) { return p.spacing * .1f; });
    CHECK(!layout.empty());
    std::array<bool, 129 * 129> seen{};
    for (const auto& p : layout) {
        for (int z = 0; z < 129; ++z)
            for (int x = 0; x < 129; ++x) {
                const int wx = 32000 + (x - 64) * 64,
                          wz = 19200 + (z - 64) * 64;
                if (wx >= p.x && wx < p.x + p.size() && wz >= p.z &&
                    wz < p.z + p.size()) {
                    CHECK(!seen[z * 129 + x]);
                    seen[z * 129 + x] = true;
                }
            }
        if (p.x <= 32000 && p.x + p.size() > 32000 && p.z <= 19200 &&
            p.z + p.size() > 19200)
            EQUAL(p.spacing, 1, "near camera is exact");
    }
    for (int z = 0; z < 129; ++z)
        for (int x = 0; x < 129; ++x)
            if (std::hypot((x - 64) * 64, (z - 64) * 64) < 4096)
                CHECK(seen[z * 129 + x]);
    // 2:1 balance: edge-adjacent patches differ by at most one level.
    for (const auto& a : layout)
        for (const auto& b : layout) {
            const bool alongX = a.x + a.size() == b.x && a.z < b.z + b.size() &&
                                b.z < a.z + a.size();
            const bool alongZ = a.z + a.size() == b.z && a.x < b.x + b.size() &&
                                b.x < a.x + a.size();
            if (alongX || alongZ)
                CHECK(a.spacing <= b.spacing * 2 && b.spacing <= a.spacing * 2);
        }
    const auto corner =
        TerrainLod::select(256, 384, {0, 450, 0}, 720, {}, true);
    CHECK(!corner.empty());
    for (const auto& p : corner) CHECK(p.x >= 0 && p.z >= 0);
}
TEST(lod_build_prioritizes_nearby_sibling_groups) {
    using namespace TerrainLod;
    const int period = WorldGenSettings::MaxRegions * WorldWrap::RegionSize;
    const Vec3d focus{4, 425, 4};
    const auto priority = [&](const Patch& p) {
        return buildPriority(p, focus, 192, period, period, period);
    };

    const Patch localRoot{0, 0, RootSpacing};
    const Patch localLeaf{0, 0, 1};
    const Patch sibling{32, 32, 1};
    const Patch acrossSeam{period - Cells, period - Cells, 1};
    const Patch distantRoot{8192, 0, RootSpacing};
    const Patch distantLeaf{8192, 0, 2};
    CHECK(priority(localRoot) < priority(localLeaf));
    EQUAL(priority(localLeaf).distance, priority(sibling).distance,
          "siblings share the priority distance of their parent");
    CHECK(priority(localLeaf) < priority(sibling));
    CHECK(priority(sibling) < priority(distantRoot));
    CHECK(priority(acrossSeam) < priority(distantRoot));
    CHECK(priority(distantRoot) < priority(distantLeaf));

    const auto outside = select(period, period, focus, 720, {}, true, 1.f,
                                192.f, focus, 6144.f, period, period);
    CHECK(std::ranges::find(outside, distantRoot) == outside.end());
    CHECK(std::ranges::find(outside, Patch{period - 2048, 0, RootSpacing}) !=
          outside.end());
}

TEST(lod_sphere_selection_covers_signed_seam_images) {
    using namespace TerrainLod;
    constexpr int period = 8192;
    const SurfaceTopology topology = SurfaceTopology::forSphere(period);
    const Vec3d eye{8, 450, 3000};
    const auto layout = select(period, period, eye, 720, {}, false, 2.f, 0.f,
                               eye, 2048.f, period, period, nullptr, true);
    CHECK(!layout.empty());
    // A window crossing the western seam and the reflected Z band must be
    // covered by the selected canonical patches' signed images. Canonicalizing
    // only X would leave the reflected half empty.
    for (int sz = 2800; sz <= 3200; sz += 64) {
        for (int sx = -192; sx <= 192; sx += 64) {
            const bool covered =
                std::ranges::any_of(layout, [&](const Patch& p) {
                    return !topology
                                .patchImages(p.x, p.z, p.size(), sx - 0.5,
                                             sz - 0.5, sx + 0.5, sz + 0.5)
                                .empty();
                });
            CHECK(covered);
        }
    }
    // Every result is canonical and unique.
    std::set<Patch> canonical;
    for (const auto& p : layout) {
        CHECK(p.x >= 0 && p.z >= 0 && p.x < period && p.z < period);
        CHECK(canonical.insert(p).second);
    }
    // 2:1 balance must hold in the signed chart too. The selection grid uses
    // floor-division cells; truncation toward zero would merge negative
    // cells across Z=0 and miss neighbours on the far side of the seam.
    std::vector<Patch> images;
    for (const auto& p : layout)
        for (const auto& image : topology.patchImages(
                 p.x, p.z, p.size(), eye.x - 2048.f - p.size(),
                 eye.z - 2048.f - p.size(), eye.x + 2048.f + p.size(),
                 eye.z + 2048.f + p.size()))
            images.push_back(
                {int(image.unwrappedX), int(image.unwrappedZ), p.spacing, 0});
    for (const auto& a : images)
        for (const auto& b : images) {
            if (a.x == b.x && a.z == b.z) continue;  // same signed image
            const bool xAdj =
                (a.x + a.size() == b.x || b.x + b.size() == a.x) &&
                a.z < b.z + b.size() && b.z < a.z + a.size();
            const bool zAdj =
                (a.z + a.size() == b.z || b.z + b.size() == a.z) &&
                a.x < b.x + b.size() && b.x < a.x + a.size();
            if (xAdj || zAdj)
                CHECK(a.spacing <= b.spacing * 2 && b.spacing <= a.spacing * 2);
        }
}
TEST(lod_sphere_selection_is_invariant_across_a_seam_rebase) {
    using namespace TerrainLod;
    constexpr int period = 8192;
    const SurfaceTopology topology = SurfaceTopology::forSphere(period);
    // The eye just east of the western seam, inside the rotated block. A
    // rebase moves it to the reflected canonical point with a 180-degree
    // chart turn; the selected canonical layout must not change.
    const Vec3d before{period + 120.0, 450.0, 3000.0};
    const auto image = topology.blockTransform(int64_t(std::floor(before.x)),
                                               int64_t(std::floor(before.z)));
    CHECK(image.turn == SurfaceTurn::Rotate180);
    const auto canonical = image.inverse().point(before.x, before.z);
    const Vec3d after{canonical.x, before.y, canonical.z};
    const auto selectAt = [&](const Vec3d& eye) {
        // A high-relief area on just one side. The manager stores measured
        // mesh errors by canonical patch, never by the signed draw image.
        const auto error = [](const Patch& patch) {
            CHECK(patch.x >= 0 && patch.x + patch.size() <= period);
            CHECK(patch.z >= 0 && patch.z + patch.zExtent() <= period);
            return patch.z < period / 2 ? 0.1f : patch.spacing * 1.5f;
        };
        return select(period, period, eye, 720, error, false, 2.f, 256.f, eye,
                      2048.f, period, period, nullptr, true);
    };
    const auto first = selectAt(before);
    const auto second = selectAt(after);
    CHECK(!first.empty());
    EQUAL(first.size(), second.size(), "same canonical patch count");
    CHECK(std::ranges::equal(first, second));
}

TEST(lod_detail_coverage_sphere_admits_reflected_column) {
    const SurfaceTopology topology = SurfaceTopology::forSphere(64 * 16);
    const std::array bands{TerrainLod::SurfaceBand{0, 53, 0, 0}};
    const auto ready = [](ChunkCoord) { return true; };
    TerrainLod::DetailCoverage coverage(4);
    // Canonical column (0,53) draws at signed (0,53) and, through the rotated
    // block west of the seam, at (-1,10). The latter is two chunks from the
    // focus (1,10).
    coverage.update({1, 0, 10}, bands, ready, ready, topology.chunksX(), true,
                    nullptr, topology.chunksZ(), &topology);
    CHECK(coverage.contains(0, 53));
    // The independent-axis wrap metric would reject it.
    TerrainLod::DetailCoverage torus(4);
    torus.update({1, 0, 10}, bands, ready, ready, topology.chunksX(), true,
                 nullptr, topology.chunksZ());
    CHECK(!torus.contains(0, 53));
}
TEST(lod_selection_retains_detail_near_the_boundary) {
    using namespace TerrainLod;
    const auto layout = [](float x, const std::set<Patch>* history = nullptr) {
        return select(4096, 4096, {x, 450, 1024}, 720, {}, false, 2.f, 128.f,
                      std::nullopt, ViewDistance, 0, 0, history);
    };
    const auto spacingAt = [](const auto& patches) {
        for (const auto& p : patches)
            if (p.x <= 1184 && 1184 < p.x + p.size() && p.z <= 1040 &&
                1040 < p.z + p.zExtent())
                return p.spacing;
        return 0;
    };
    const auto original = layout(1025);
    std::set<Patch> split;
    for (auto p : original)
        while (p.spacing < RootSpacing) {
            p = parent(p);
            split.insert(p);
        }
    EQUAL(spacingAt(original), 1, "enter exact detail");
    EQUAL(spacingAt(layout(1023)), 2, "outside the admission radius");
    EQUAL(spacingAt(layout(1023, &split)), 1, "keep detail during a reversal");
    EQUAL(spacingAt(layout(987, &split)), 2, "coarsen beyond the exit band");
}
TEST(lod_cover_fallback) {
    using TerrainLod::Patch;
    const Patch root{0, 0, 4};
    const auto parts = TerrainLod::children(root);
    std::set<Patch> drawable;
    int width = 128;
    const auto choose = [&](const std::set<Patch>& split,
                            bool expectFullCoverage = true) {
        const auto inView = [&](const Patch& p) { return p.x < width; };
        const auto isDrawable = [&](const Patch& p) {
            return drawable.contains(p);
        };
        const auto below = [&](const Patch& p) {
            return std::any_of(drawable.begin(), drawable.end(), [&](auto& q) {
                return q.spacing < p.spacing && q.x >= p.x && q.z >= p.z &&
                       q.x < p.x + p.size() && q.z < p.z + p.size();
            });
        };
        const TerrainLod::Cover cover(split, inView, isDrawable, below);
        std::vector<Patch> out;
        cover.select(root, out);
        // Every in-view tile of the root is covered exactly once.
        for (int z = 0; z < root.size(); z += 8)
            for (int x = 0; x < std::min(width, root.size()); x += 8) {
                int owners = 0;
                for (const auto& p : out)
                    owners += x >= p.x && x < p.x + p.size() && z >= p.z &&
                              z < p.z + p.size();
                CHECK(owners <= 1);
                if (expectFullCoverage && !out.empty())
                    EQUAL(owners, 1, "single coverage");
            }
        return out;
    };
    const std::set<Patch> splitRoot{root};
    // Only the coarse root has arrived: it stays until all children exist.
    drawable = {root, parts[0], parts[1], parts[2]};
    CHECK(choose(splitRoot) == std::vector{root});
    const TerrainLod::Cover prospective(
        splitRoot, [](const Patch&) { return true; },
        [&](const Patch& p) { return drawable.contains(p) || p == parts[3]; },
        [](const Patch&) { return false; });
    CHECK(prospective.coveredByDescendants(root));
    // A transaction cannot also evict a sibling supporting the replacement.
    drawable.erase(parts[2]);
    CHECK(!prospective.coveredByDescendants(root));
    drawable.insert(parts[2]);
    drawable.insert(parts[3]);
    EQUAL(choose(splitRoot).size(), size_t(4), "children replace root");
    // Zooming out: the desired root is missing, finer leftovers stay.
    drawable = {parts[0], parts[1], parts[2], parts[3]};
    EQUAL(choose({}).size(), size_t(4), "leftovers cover a loading root");
    drawable.insert(root);
    CHECK(choose({}) == std::vector{root});
    // Travel can bring a partially cached root back into view.
    drawable = {parts[0], parts[3]};
    CHECK(choose(splitRoot, false) == std::vector({parts[0], parts[3]}));
    // Nothing cached yet: nothing drawn (startup).
    drawable.clear();
    CHECK(choose(splitRoot).empty());
    // Children outside the world or view never block a replacement.
    width = 64;
    drawable = {root, parts[0], parts[2]};
    EQUAL(choose(splitRoot).size(), size_t(2), "out-of-view child skipped");
}
TEST(lod_loaded_water_mesh) {
    test::Assets assets;
    Chunk chunk{};
    test::fill(chunk);
    chunk.tiles[2][3][1].liquid = LiquidType::Water;
    chunk.tiles[2][3][1].liquidLevel = 255;
    chunk.tiles[2][3][1].lightLevel.sun_exposure = 15;
    ChunkMesher mesher(assets);
    Tile air{};
    const auto mesh =
        mesher.build(chunk, {0, 0, 0}, [&](int, int, int) { return &air; });
    EQUAL(mesh.water.indices.size(), size_t(6), "one water surface");
    for (const auto& v : mesh.water.vertices) {
        CHECK(v.layer == -2);
        CHECK(v.y == 4);
        CHECK(v.ny == 1);
    }

    // Two finite cells with different fills meet at one continuous edge.
    for (int x : {1, 2}) {
        auto& cell = chunk.tiles[2][3][x];
        cell.liquid = LiquidType::Water;
        cell.waterOrigin = WaterOrigin::Local;
        cell.liquidLevel = x == 1 ? 20 : 80;
    }
    const auto film = mesher.build(
        chunk, {}, [&](int, int, int) { return &air; }, {}, {},
        [&](int x, int z) -> std::pair<int, WaterSurface> {
            if (z == 2 && (x == 1 || x == 2))
                return {2,
                        {4, 0, 0, {}, true, chunk.tiles[2][3][x].liquidLevel}};
            return {2, {}};
        });
    static_assert(Vec2{}.x == 0 && Vec2{}.y == 0);
    int shared = 0;
    for (const auto& v : film.water.vertices) {
        if (v.ny == 1) CHECK(v.layer == -2);
        if (v.x != 2 || v.ny != 1) continue;
        CHECK(std::abs(v.y - (3 + 50.f / 255)) < .00001f);
        ++shared;
    }
    EQUAL(shared, 4, "both tops use the same two corner heights");
    for (const auto& v : film.water.vertices) CHECK(v.x != 2 || v.nx == 0);
    chunk.tiles[2][3][2] = Tile{};
    chunk.tiles[2][3][1] = Tile{};
    chunk.tiles[2][15][1] =
        Tile{.liquid = LiquidType::Water, .liquidLevel = 255, .lightLevel = {}};
    const auto unknown = [](int, int, int) -> const Tile* { return nullptr; };
    CHECK(mesher.build(chunk, {0, 24, 0}, unknown).water.indices.empty());
    const auto boundary =
        mesher.build(chunk, {0, 24, 0}, unknown, {}, [&](int x, int y, int z) {
            EQUAL(x, 1, "halo x");
            EQUAL(y, 400, "halo y is in the slab above");
            EQUAL(z, 2, "halo z");
            return &air;
        });
    EQUAL(boundary.water.indices.size(), size_t(6), "water top from halo");
    for (const auto& v : boundary.water.vertices) {
        EQUAL(v.y, 16.f, "boundary height");
        CHECK(v.x >= 1.f && v.x <= 2.f && v.z >= 2.f && v.z <= 3.f);
    }
    const Tile solid{.block_id = 1, .lightLevel = {}};
    const auto occluded = mesher.build(
        chunk, {0, 24, 0}, [&](int, int, int) { return &solid; }, {},
        [&](int, int, int) { return &air; });
    CHECK(occluded.water.indices.empty());
    const Tile partial{
        .liquid = LiquidType::Water, .liquidLevel = 64, .lightLevel = {}};
    CHECK(WaterSurface{}.submerged(399.2f, -1, &partial));
    CHECK(!WaterSurface{}.submerged(399.3f, -1, &partial));
    // Inside a generated lake the higher cell owns the exposed strip, even
    // when it is full and both columns have the same integer surface level.
    Chunk lake{};
    lake.tiles[2][3][1] = Tile{.liquid = LiquidType::Water, .liquidLevel = 255};
    lake.tiles[2][3][2] = Tile{.liquid = LiquidType::Water, .liquidLevel = 220};
    const auto stepped = mesher.build(
        lake, {}, [&](int, int, int) { return &air; }, {}, {},
        [](int, int) { return std::pair{2, WaterSurface{4, 1}}; });
    std::vector<float> edge;
    for (const auto& v : stepped.water.vertices)
        if (v.nx == 1 && v.x == 2) edge.push_back(v.y);
    EQUAL(edge.size(), 4u, "one face between the two levels");
    EQUAL(*std::min_element(edge.begin(), edge.end()), 3 + 220 / 255.f,
          "strip starts at the lower water level");
    EQUAL(*std::max_element(edge.begin(), edge.end()), 4.f,
          "strip ends at the upper water level");
}

TEST(lod_detail_survives_refresh) {
    TerrainLod::DetailCoverage coverage(TerrainLod::Qualities[0].chunkRadius);
    const std::array bands{TerrainLod::SurfaceBand{7, 7, 26, 28}};
    bool current = true, drawable = true;
    auto latest = [&](ChunkCoord) { return current; };
    auto uploaded = [&](ChunkCoord) { return drawable; };
    coverage.update({7, 28, 7}, bands, latest, uploaded);
    CHECK(coverage.contains(7, 7));
    const auto version = coverage.version();
    // Cross x=128 while the distant frontier has no exact patches and a
    // sunlight remesh is pending. The same uploaded chunks stay visible.
    current = false;
    coverage.update({8, 28, 7}, {}, latest, uploaded);
    CHECK(coverage.contains(7, 7));
    EQUAL(coverage.version(), version, "LOD refresh does not reset detail");
    coverage.update({8, 28, 7}, bands, latest, uploaded);
    CHECK(coverage.contains(7, 7));
    drawable = false;
    coverage.update({8, 28, 7}, bands, latest, uploaded);
    CHECK(!coverage.contains(7, 7));
    // A replacement at the same coordinate has no uploaded mesh yet.
    coverage.update({8, 28, 7}, bands, latest, uploaded);
    CHECK(!coverage.contains(7, 7));
    current = drawable = true;
    coverage.update({8, 28, 7}, bands, latest, uploaded);
    CHECK(coverage.contains(7, 7));

    // A resampled surface can extend lower after an edit. Keep the visible
    // band while waiting for the lower slab's mesh, then adopt the new band.
    const std::array lowered{TerrainLod::SurfaceBand{7, 7, 25, 28}};
    current = false;
    coverage.update({8, 28, 7}, lowered, latest, uploaded, 0, true);
    CHECK(coverage.columns().at({7, 7}) == bands.front());
    current = true;
    coverage.update({8, 28, 7}, lowered, latest, uploaded, 0, true);
    CHECK(coverage.columns().at({7, 7}) == lowered.front());

    // A cliff extends beyond the mesh radius. Only the ready floor slabs
    // replace the proxy, leaving the canopy of rock above them intact.
    const TerrainLod::SurfaceBand cliff{7, 7, 26, 46};
    const auto floor = cliff.clipToSlabs(25, 31);
    CHECK(floor.partial && floor.containsSlab(26) && !floor.containsSlab(32));
    CHECK(cliff.clipToSlabs(40, 47).containsSlab(46));
    CHECK(cliff.clipToSlabs(25, 47) == cliff);
    TerrainLod::DetailCoverage near(4);
    near.update({7, 28, 7}, std::array{floor}, latest, uploaded);
    CHECK(near.columns().at({7, 7}) == floor);
}
TEST(lod_detail_waits_for_streamed_snow) {
    TerrainLod::DetailCoverage detail(4);
    const ChunkCoord focus{2, 12, 2};
    const std::array candidates{TerrainLod::SurfaceBand{2, 2, 11, 12}};
    const auto uploaded = [](ChunkCoord) { return true; };
    snow::ChunkColumns pending{{2, 2}};
    detail.update(focus, candidates, uploaded, uploaded, 0, true, &pending);
    CHECK(!detail.contains(2, 2));
    pending.clear();
    detail.update(focus, candidates, uploaded, uploaded, 0, true, &pending);
    CHECK(detail.contains(2, 2));
    pending.emplace(2, 2);
    const std::array taller{TerrainLod::SurfaceBand{2, 2, 11, 13}};
    detail.update(focus, taller, uploaded, uploaded, 0, true, &pending);
    EQUAL(detail.columns().at({2, 2}).maxY, 12, "keep prior drawable band");
    pending.clear();
    detail.update(focus, taller, uploaded, uploaded, 0, true, &pending);
    EQUAL(detail.columns().at({2, 2}).maxY, 13,
          "handover includes current cap");
}

TEST(lod_detail_hysteresis) {
    constexpr std::array radii{4, 6, 8};
    for (size_t i = 0; i < radii.size(); ++i) {
        const int radius = TerrainLod::Qualities[i].chunkRadius;
        EQUAL(radius, radii[i], "voxel radius for terrain preset");
        TerrainLod::DetailCoverage coverage(radius);
        const std::array bands{TerrainLod::SurfaceBand{20, 7, 26, 28}};
        const auto ready = [](ChunkCoord) { return true; };
        const unsigned enter = unsigned(20 + radius - 2);
        coverage.update({enter, 28, 7}, bands, ready, ready);
        CHECK(coverage.contains(20, 7));
        coverage.update({enter + 1, 28, 7}, bands, ready, ready);
        CHECK(coverage.contains(20, 7));
        // Walk beyond the detailed chunk box while the old mesh still
        // exists. Distant terrain must be visible when looking back.
        coverage.update({enter + 2, 28, 7}, bands, ready, ready);
        CHECK(!coverage.contains(20, 7));
        coverage.update({enter + 3, 28, 7}, bands, ready, ready);
        CHECK(!coverage.contains(20, 7));
        coverage.update({enter + 1, 28, 7}, bands, ready, ready);
        CHECK(!coverage.contains(20, 7));
        coverage.update({enter, 28, 7}, bands, ready, ready);
        CHECK(coverage.contains(20, 7));

        // Moving above the old surface band has the same handoff.
        coverage.update({enter, unsigned(26 + radius), 7}, bands, ready, ready);
        CHECK(!coverage.contains(20, 7));
    }
}

TEST(lod_detail_low_handoff_wraps) {
    TerrainLod::DetailCoverage coverage(TerrainLod::Qualities[0].chunkRadius);
    const std::array bands{TerrainLod::SurfaceBand{63, 7, 26, 28}};
    const auto ready = [](ChunkCoord) { return true; };
    coverage.update({1, 28, 7}, bands, ready, ready, 64);
    CHECK(coverage.contains(63, 7));
    coverage.update({2, 28, 7}, bands, ready, ready, 64);
    CHECK(coverage.contains(63, 7));
    // Beyond the retained ring across the wrapping seam.
    coverage.update({3, 28, 7}, bands, ready, ready, 64);
    CHECK(!coverage.contains(63, 7));

    // The water slab can be ready with the ocean floor outside the draw band.
    // Pending uploads, light failure, and eviction leave the proxy visible.
    test::Assets assets;
    auto world = worldForLod(8, 1, 350);
    SurfaceSampler sampler(world, assets);
    const auto bandsAtSeam = TerrainLod::sampleBands(63, 7, sampler);
    CHECK(bandsAtSeam.water);
    const std::array waterBands{*bandsAtSeam.water};
    const ChunkCoord slab{63, unsigned(waterBands[0].minY), 7};
    TerrainLod::DetailCoverage water(4), ground(4);
    bool current = false, mesh = false, light = false;
    auto drawable = [&](ChunkCoord) { return mesh && light; };
    const auto frame = [&](unsigned x, bool detail) {
        const ChunkCoord camera{x, slab.y, 7};
        ground.update(
            camera, std::span(&bandsAtSeam.ground, 1),
            [](ChunkCoord) { return false; }, drawable, 64);
        water.update(
            camera, waterBands,
            [&](ChunkCoord c) { return current && drawable(c); }, drawable, 64);
        CHECK(!ground.contains(63, 7));
        const bool detailed = water.contains(63, 7);
        const bool proxy = !detailed;
        EQUAL(int(proxy) + int(detailed && drawable(slab)), 1,
              "one drawable owner");
        CHECK(detailed == detail);
    };
    frame(1, false);
    mesh = current = true;
    frame(1, false);
    light = true;
    frame(1, true);
    current = false;
    frame(2, true);
    light = false;
    frame(2, false);
    light = true;
    current = true;
    frame(1, true);
    mesh = false;
    frame(1, false);
    CHECK(TerrainLod::shareEdge({992, 96, 1}, {0, 96, 1}, 1024));
    CHECK(!TerrainLod::shareEdge({992, 96, 1}, {0, 96, 1}, 0));
    const auto west =
        TerrainLod::build({960, 64, 2}, sampler, running, 4, true);
    const auto east = TerrainLod::build({0, 64, 2}, sampler, running, 4, true);
    const auto edgeHeights = [](const auto& mesh, float x) {
        std::map<float, float> result;
        for (const auto& v : mesh.water.vertices)
            if (v.x == x) result[v.z] = v.y;
        return result;
    };
    const auto westEdge = edgeHeights(west, 1024.f);
    CHECK(!westEdge.empty());
    CHECK(westEdge == edgeHeights(east, 0.f));
}

TEST(lod_local_water_keeps_drawable_detail_during_remesh) {
    constexpr ChunkCoord River{7, 25, 7}, Canal{7, 24, 7};
    test::Assets assets;
    Chunk chunk{};
    auto& local = chunk.tiles[2][3][1];
    local.liquid = LiquidType::Water;
    local.liquidLevel = 64;
    local.waterOrigin = WaterOrigin::Local;
    const Tile air{};
    const auto columns = [](int, int) {
        return std::pair{int(Canal.y) * 16 + 2,
                         WaterSurface{int(Canal.y) * 16 + 4}};
    };
    ChunkMesher mesher(assets);
    const auto build = [&] {
        return mesher.build(
            chunk, Canal, [&](int, int, int) { return &air; }, {}, {}, columns);
    };
    const auto partial = build();
    EQUAL(partial.waterTops[2 * 16 + 1], 3.f + 64.f / 255.f,
          "voxel surface keeps its fractional height");
    local.liquidLevel = 255;
    const auto full = build();
    CHECK(std::any_of(full.water.vertices.begin(), full.water.vertices.end(),
                      [](const auto& v) { return v.ny == 0; }));

    TerrainLod::DetailCoverage coverage(4);
    auto drawable = [](ChunkCoord) { return true; };
    const std::array riverBands{TerrainLod::SurfaceBand{7, 7, 25, 25}};
    coverage.update(River, riverBands, drawable, drawable, 0, true);
    TerrainLod::DetailCoverage::Columns bands{{{7, 7}, riverBands[0]}};
    TerrainLod::DetailCoverage::includeSlab(bands, Canal);
    const std::array withCanal{bands.begin()->second};
    coverage.update(
        River, withCanal, [&](ChunkCoord c) { return c == River; }, drawable, 0,
        true);
    EQUAL(coverage.columns().at({7, 7}).minY, 25,
          "keep river detail while canal upload is pending");
    coverage.update(River, {}, drawable, drawable, 0, true);
    CHECK(coverage.contains(7, 7));
    coverage.update(River, withCanal, drawable, drawable, 0, true);
    EQUAL(coverage.columns().at({7, 7}).minY, 24,
          "the fractional canal acquires detail below the proxy band");

    bands.clear();
    TerrainLod::DetailCoverage::includeSlab(bands, Canal);
    TerrainLod::DetailCoverage noProxy(4);
    const std::array localOnly{bands.begin()->second};
    noProxy.update(River, localOnly, drawable, drawable, 0, true);
    CHECK(noProxy.contains(7, 7));

    ChunkHandle handle;
    handle.meshTopologyRevision = 3;
    handle.meshRevision = 7;
    CHECK(handle.canPublishMesh(6));
    CHECK(!handle.canPublishMesh(2));
    handle.uploaded = true;
    handle.uploadedRevision = 6;
    CHECK(!handle.canPublishMesh(6));
    CHECK(handle.canPublishMesh(7));
    handle.meshTopologyRevision = handle.meshRevision = 8;
    CHECK(!handle.canPublishMesh(7));
}

TEST(lod_mesh_height_matches_triangles) {
    test::Assets assets;
    auto world = worldForLod();
    world.regions[2 * 6 + 2].land_height_m = 500;
    world.regions[2 * 6 + 2].addOperation(TerrainOp::Ridge);
    SurfaceSampler sampler(world, assets);
    for (int spacing : {2, 4, 8}) {
        const TerrainLod::Patch patch{256, 256, spacing};
        const auto mesh = TerrainLod::build(patch, sampler, running);
        int checked = 0;
        for (size_t i = 0; i < mesh.indices.size(); i += 3) {
            const auto a = mesh.vertices[mesh.indices[i]],
                       b = mesh.vertices[mesh.indices[i + 1]],
                       c = mesh.vertices[mesh.indices[i + 2]];
            if (a.layer != -1 || b.layer != -1 || c.layer != -1 ||
                a.ny <= .01f || b.ny <= .01f || c.ny <= .01f)
                continue;
            const float x = (a.x + b.x + c.x) / 3, z = (a.z + b.z + c.z) / 3;
            CHECK(close(TerrainLod::meshHeight(patch, sampler, x, z),
                        (a.y + b.y + c.y) / 3, .002f));
            ++checked;
        }
        CHECK(checked > 1000);
    }
}
TEST(lod_sphere_upper_alias_samples_reflected_column) {
    test::Assets assets;
    auto world = worldForLod(6, 6);
    world.setShape(WorldShape::SphereOctahedral);
    SurfaceSampler sampler(world, assets);
    const int n = world.width * WorldWrap::RegionSize;
    for (const int z : {0, 1, 100, 383, n - 2, n - 1}) {
        CHECK(close(sampler.exteriorHeight(n, z),
                    sampler.exteriorHeight(n - 1, n - 1 - z)));
    }
    for (const int x : {0, 1, 100, 383, n - 2, n - 1}) {
        CHECK(close(sampler.exteriorHeight(x, n),
                    sampler.exteriorHeight(n - 1 - x, n - 1)));
    }
    // The double corner alias folds to the opposite atlas corner.
    CHECK(close(sampler.exteriorHeight(n, n), sampler.exteriorHeight(0, 0)));
}
TEST(lod_sphere_joins_cover_edges_and_corners) {
    test::Assets assets;
    auto world = worldForLod(6, 6);
    world.setShape(WorldShape::SphereOctahedral);
    SurfaceSampler sampler(world, assets);
    const SurfaceTopology topology = world.topology();
    const int n = topology.tilesX();
    const int chunks = topology.chunksX();
    std::vector<TerrainLod::Patch> canonicalPatches;
    for (int z = 0; z < n; z += 256)
        for (int x = 0; x < n; x += 256) canonicalPatches.push_back({x, z, 8});
    for (const int cz : {0, chunks / 2, chunks - 1})
        for (const int cx : {0, chunks / 2, chunks - 1}) {
            std::set<TerrainLod::DetailCoverage::Key> detailed;
            for (int dz = -1; dz <= 1; ++dz)
                for (int dx = -1; dx <= 1; ++dx) {
                    const auto image =
                        topology.canonicalChunk(cx + dx, 0, cz + dz);
                    detailed.insert(
                        {int(image.canonical.x), int(image.canonical.z)});
                }
            const auto centre = topology.nearestChunkImage(
                {unsigned(cx), 0, unsigned(cz)}, 0, 0);
            const int x0 = (centre.unwrapped.x - 8) * 16;
            const int z0 = (centre.unwrapped.z - 8) * 16;
            const int x1 = x0 + 16 * 16, z1 = z0 + 16 * 16;
            std::vector<TerrainLod::Patch> layout;
            for (const auto& p : canonicalPatches)
                for (const auto& image :
                     topology.patchImages(p.x, p.z, p.size(), x0, z0, x1, z1))
                    layout.push_back({int(image.unwrappedX),
                                      int(image.unwrappedZ), p.spacing, 0});
            std::vector<TerrainLod::SurfaceBand> columns;
            for (const auto& image :
                 topology.chunkImages(x0 / 16, z0 / 16, x1 / 16, z1 / 16)) {
                if (!detailed.contains(
                        {int(image.canonical.x), int(image.canonical.z)}))
                    continue;
                columns.push_back(
                    {image.unwrapped.x, image.unwrapped.z, 0, 40});
            }
            const auto mesh = TerrainLod::joinDetails(
                layout, columns, sampler,
                [&](int x, int z) {
                    const auto image = topology.canonicalChunk(x, 0, z);
                    return detailed.contains(
                        {int(image.canonical.x), int(image.canonical.z)});
                },
                n, n, {x0, z0}, &topology);
            CHECK(!mesh.vertices.empty());
        }
}
TEST(lod_detail_sphere_joins_use_canonical_columns) {
    test::Assets assets;
    auto world = worldForLod(6, 6);
    world.setShape(WorldShape::SphereOctahedral);
    const SurfaceTopology topology = world.topology();
    // Signed layout and column images just west of the atlas seam. The LOD
    // patch and the detailed column are passed in chart coordinates; the join
    // must map them back through the joint parity rule for sampling. Use a
    // height seed whose seam patch is not a flat deep-ocean floor.
    const TerrainLod::Patch patch{-256, 0, 8};
    const std::array layout{patch};
    const std::array columns{TerrainLod::SurfaceBand{-1, 0, 0, 40}};
    const auto detailed = [](int x, int z) { return x == -1 && z == 0; };
    TerrainLod::Mesh mesh;
    for (int seed = 1234; seed < 1300 && mesh.vertices.empty(); ++seed) {
        world.genSettings.height_seed = seed;
        SurfaceSampler sampler(world, assets);
        mesh = TerrainLod::joinDetails(layout, columns, sampler, detailed,
                                       topology.tilesX(), topology.tilesZ(),
                                       {0, 0}, &topology);
    }
    CHECK(!mesh.vertices.empty());
    for (const auto& v : mesh.vertices) {
        CHECK(std::isfinite(v.x));
        CHECK(std::isfinite(v.y));
        CHECK(std::isfinite(v.z));
    }
}
TEST(lod_detail_coarse_joins) {
    test::Assets assets;
    auto world = worldForLod();
    world.regions[2 * 6 + 2].land_height_m = 500;
    world.regions[2 * 6 + 2].addOperation(TerrainOp::Ridge);
    SurfaceSampler sampler(world, assets);
    const TerrainLod::Patch patch{256, 256, 8};
    const std::array layout{patch};
    const std::array columns{TerrainLod::SurfaceBand{17, 17, 26, 31},
                             TerrainLod::SurfaceBand{18, 17, 26, 31}};
    const auto detailed = [](int x, int z) {
        return (x == 17 || x == 18) && z == 17;
    };
    const auto mesh =
        TerrainLod::joinDetails(layout, columns, sampler, detailed);
    CHECK(!mesh.vertices.empty());
    CHECK(mesh.bytes() <= TerrainLod::UploadBudget);
    for (size_t i = 0; i < mesh.vertices.size(); i += 4) {
        const auto& a = mesh.vertices[i];
        const auto& b = mesh.vertices[i + 1];
        const auto& c = mesh.vertices[i + 2];
        const auto& d = mesh.vertices[i + 3];
        // No internal wall between adjacent detailed columns.
        CHECK(!(a.x == 288 && b.x == 288));
        CHECK(close(d.y, TerrainLod::meshHeight(patch, sampler, d.x, d.z)));
        CHECK(close(c.y, TerrainLod::meshHeight(patch, sampler, c.x, c.z)));
        CHECK(a.y == b.y);
    }
}
namespace {
// Lowers every tile of chunk columns [x0, x1] x [z0, z1] by `depth`.
std::shared_ptr<const EditMap> loweredEdits(SurfaceSampler& generated, int x0,
                                            int x1, int z0, int z1, int depth) {
    auto map = std::make_shared<EditMap>();
    for (int cz = z0; cz <= z1; ++cz)
        for (int cx = x0; cx <= x1; ++cx) {
            auto edit = std::make_shared<ColumnEdit>();
            for (int z = 0; z < 16; ++z)
                for (int x = 0; x < 16; ++x) {
                    const int i = ColumnEdit::index(x, z);
                    edit->groundY[i] = int16_t(
                        generated.height(cx * 16 + x, cz * 16 + z) - depth);
                    edit->groundBlock[i] = 1;
                    edit->waterY[i] = -1;
                }
            edit->finish();
            (*map)[editKey(cx, cz)] = std::move(edit);
        }
    return map;
}
}  // namespace
TEST(lod_edits_lower_ground) {
    test::Assets assets;
    auto world = worldForLod();
    SurfaceSampler plain(world, assets);
    const auto edits = loweredEdits(plain, 17, 17, 17, 17, 10);
    SurfaceSampler sampler(world, assets, nullptr, edits);
    for (int z = 272; z < 288; ++z)
        for (int x = 272; x < 288; ++x) {
            EQUAL(sampler.height(x, z), plain.height(x, z) - 10, "height");
            EQUAL(sampler.column(x, z).surfaceY,
                  plain.column(x, z).surfaceY - 10, "column");
            // Pit walls keep the generated strata.
            EQUAL(sampler.materialAt(x, 400, z), plain.materialAt(x, 400, z),
                  "strata");
        }
    EQUAL(sampler.height(271, 280), plain.height(271, 280), "outside");
    // Stepped patch: tops follow the pit and a side wall reaches its floor.
    const auto mesh =
        TerrainLod::build(TerrainLod::Patch{256, 256, 1}, sampler, running);
    for (int z = 272; z < 288; ++z)
        for (int x = 272; x < 288; ++x) {
            const float top = sampler.height(x, z) + 1;
            CHECK(std::any_of(
                mesh.vertices.begin(), mesh.vertices.end(), [&](auto& v) {
                    return v.x == x && v.z == z && v.y == top && v.ny == 1;
                }));
        }
    const float floor = sampler.height(272, 280) + 1;
    CHECK(std::any_of(mesh.vertices.begin(), mesh.vertices.end(), [&](auto& v) {
        return v.x == 272 && v.y == floor && v.nx != 0;
    }));
    // Smooth patch over a large lowered area sits lower.
    const auto wide = loweredEdits(plain, 16, 31, 16, 31, 20);
    SurfaceSampler lowered(world, assets, nullptr, wide);
    const TerrainLod::Patch smooth{256, 256, 8};
    const auto average = [&](SurfaceSampler& s) {
        const auto m = TerrainLod::build(smooth, s, running);
        double sum = 0;
        int count = 0;
        for (const auto& v : m.vertices)
            if (v.layer == -1 && v.ny > .01f) {
                sum += v.y;
                ++count;
            }
        CHECK(count > 0);
        return sum / count;
    };
    CHECK(average(lowered) < average(plain) - 15);
    EQUAL(lowered.structureTop(300, 300), -1, "no structure");
}

TEST(lod_camera_keeps_precision_at_far_world_corner) {
    // At x = 250000 a float has a spacing of 1/64 tile (1.56 cm). The camera
    // must keep double precision so patch-local transforms change smoothly
    // with a millimetre of movement instead of snapping once per float step.
    Camera camera;
    camera.position = {250000.0, 400.0, 250000.0};
    camera.distance = 0;
    camera.pitch = 0;
    const auto before = relativeTransform(camera, 250000.25, 0, 250000.25);
    camera.position.x += 0.001;
    camera.position.z += 0.001;
    const auto after = relativeTransform(camera, 250000.25, 0, 250000.25);
    CHECK(std::abs((after[12] - before[12]) + 0.001f) < 1e-5f);
    CHECK(std::abs((after[14] - before[14]) + 0.001f) < 1e-5f);
    // A float eye would round both positions to the same 1/64-tile value.
    CHECK(after[12] != before[12]);
    CHECK(after[14] != before[14]);
}

TEST(cavern_natural_ramps) {
    test::Assets assets;
    constexpr int dx[]{0, 1, 0, -1}, dz[]{1, 0, -1, 0};
    for (bool sphere : {false, true}) {
        auto world = worldForLod(8, 8);
        if (sphere) world.setShape(WorldShape::SphereOctahedral);
        world.generatorVersion = WorldMeta::GeneratorVersion;
        world.genSettings.seed = 4242;
        world.ensureCaverns();
        SurfaceSampler surface(world, assets);
        bool seam = false, proxy = false;
        for (unsigned rz = 0; rz < 8 && !seam; ++rz)
            for (unsigned rx = 0; rx < 8 && !seam; ++rx) {
                auto plan = world.caverns->planner().regionPlan(rx, rz);
                if (plan.nodes.empty()) continue;
                const auto terrain =
                    TerrainNeighborhood::capture(world, {rx, rz}, assets);
                TerrainSampler sampler(terrain);
                for (const auto& node : plan.nodes) {
                    const unsigned cx = unsigned(node.x) / 16,
                                   cz = unsigned(node.z) / 16;
                    const auto columns = sampler.columns(cx, cz);
                    for (int z = 0; z < 16; ++z)
                        for (int x = 0; x < 16; ++x) {
                            const auto& c = columns.columns[z * 16 + x];
                            if (!c.air) continue;
                            for (auto room : *c.air) {
                                const int y = room.minY - 1;
                                const auto shape = c.terrainShape(y);
                                if (y >= c.surface_y || !shape.code()) continue;
                                CHECK(room.height() >= 2);
                                CHECK(!c.carved(y - 1));
                                if (shape.profile() != TileShapeProfile::Ramp)
                                    continue;
                                const int d = int(shape.facing());
                                const int lx = x - dx[d], lz = z - dz[d];
                                const auto low = world.caverns->column(
                                    int(cx) * 16 + lx, int(cz) * 16 + lz);
                                CHECK(low.supportsFeet(y));
                                const bool across =
                                    lx < 0 || lx >= 16 || lz < 0 || lz >= 16;
                                if (proxy && !across) continue;
                                Chunk chunk{};
                                ChunkCoord coord{cx, unsigned(y) / 16, cz};
                                LocationGenerator{}.generateChunk(
                                    chunk, coord, {rx * 8, 0, rz * 8},
                                    world.regions[rz * 8 + rx],
                                    {{RegionLayerType::Soil, 1, 1024, 0, 0, 0}},
                                    {}, &columns);
                                const auto cell = Chunk::cell(x, y % 16, z);
                                CHECK(chunk.shapeAt(cell) == shape);
                                CHECK(chunk.tiles[z][y % 16][x].isSolid());
                                CHECK(close(*tile_geometry::supportHeight(
                                                shape, .5f, .5f),
                                            .5f));
                                if (!proxy) {
                                    for (int spacing : {2, 4}) {
                                        ChunkMesh mesh;
                                        caves::appendWalls(mesh, coord, world,
                                                           surface, nullptr,
                                                           spacing, {});
                                        CHECK(std::ranges::any_of(
                                            mesh.vertices, [](auto v) {
                                                return v.ny > 0 && v.ny < 1;
                                            }));
                                    }
                                    proxy = true;
                                }
                                if (across) seam = true;
                            }
                        }
                    if (seam) break;
                }
            }
        CHECK(proxy && seam);
    }
}

TEST(cavern_atlas_openings) {
    auto world = worldForLod(16, 16);
    for (auto& r : world.regions)
        if ((r.coord.x + r.coord.y) % 2) r.land_height_m += 72;
    world.generatorVersion = WorldMeta::GeneratorVersion;
    world.genSettings.seed = 4242;
    auto catalog = world.featureContext->catalog;
    CHECK(catalog->entrances.size() == 3);
    auto marks = preview_symbols::collectFeatureSymbols(world, catalog.get());
    world.ensureCaverns();
    test::Assets assets;
    SurfaceSampler surface(world, assets);
    std::set<std::string> styles;
    for (const auto& mark : marks) {
        if (!mark.featureKey.starts_with("base:cave_")) continue;
        styles.insert(mark.featureKey);
        CHECK(mark.topDown.image && mark.side.image == mark.topDown.image);
        int x = int(mark.x), z = int(mark.z);
        auto air = world.caverns->column(x, z);
        CHECK(air.containsAir(surface.height(x, z)));
        auto plan = world.caverns->planner().regionPlan(x / 128, z / 128);
        CHECK(std::ranges::any_of(plan.nodes, [&](const auto& node) {
            return node.id == mark.owner &&
                   world.caverns->entranceFeature(node) ==
                       int(*catalog->findFeature(mark.featureKey));
        }));
    }
    CHECK(styles.size() == 3);
    auto invalid =
        Json::parse(catalog->snapshot.at(catalog->entrances.front().first));
    invalid["cave_entrance"]["weight"] = 0;
    bool rejected = false;
    try {
        features::parse("invalid.json", invalid.dump());
    } catch (const std::exception&) {
        rejected = true;
    }
    CHECK(rejected);
}

TEST(cavern_mesh_stacked_light_and_seal) {
    test::Assets assets;
    for (bool sphere : {false, true}) {
        auto world = worldForLod(8, 8);
        world.generatorVersion = WorldMeta::CavernVersion;
        if (sphere) world.setShape(WorldShape::SphereOctahedral);
        world.caverns = std::make_shared<caves::Fields>(world);
        // Two excavations in the protected bottom slab cannot accidentally
        // intersect procedural tunnels. The same lamp reaches both by
        // Euclidean distance, but only the lower room by open paths.
        auto build = [&](bool shaft, bool lamp, int spacing) {
            auto edit = std::make_shared<ColumnEdit>();
            edit->groundY.fill(430);
            edit->waterY.fill(-1);
            if (shaft) edit->groundY[ColumnEdit::index(4, 8)] = 1;
            auto& holes =
                edit->removed.emplace_back(0, std::vector<uint16_t>{}).second;
            for (int z = 5; z < 11; z++)
                for (int y : {2, 3, 4, 10, 11, 12})
                    for (int x = 5; x < 11; x++)
                        holes.push_back(Chunk::cell(x, y, z));
            auto map = std::make_shared<EditMap>();
            map->emplace(editKey(1, 1), edit);
            SurfaceSampler surface(world, assets, nullptr, map);
            std::vector<LightSource> lights;
            if (lamp) {
                auto& s = lights.emplace_back();
                s.owner = LightSource::Owner::Entity;
                s.position = {24.5, 3.5, 24.5};
                s.emission.color = {1, .3f, .1f};
            }
            ChunkMesh mesh;
            caves::appendWalls(mesh, {1, 0, 1}, world, surface, map.get(),
                               spacing, lights);
            CHECK(!mesh.vertices.empty());
            int floor = 0, ceiling = 0, lit = 0, sky = 0;
            for (auto v : mesh.vertices) {
                if (v.ny > 0) ++floor;
                if (v.ny < 0) ++ceiling;
                if (v.tint & 255) ++sky;
                if (v.tint & 0xff00) {
                    // The lit lower chamber ends at 5. Tangential edges
                    // overlap by .001, but horizontal planes stay exact.
                    CHECK(v.y <= (v.ny ? 5.f : 5.001f));
                    ++lit;
                }
            }
            CHECK(floor && ceiling);
            CHECK((lit > 0) == lamp);
            CHECK((sky > 0) == shaft);
            return mesh.vertices.size();
        };
        const auto fine = build(false, false, 1);
        CHECK(build(false, false, 4) < fine);
        build(false, true, 4);
        build(true, false, 4);
        CHECK(build(false, false, 1) == fine);
    }
}

TEST(cavern_mesh_production_seams) {
    test::Assets assets;
    for (bool sphere : {false, true}) {
        auto world = worldForLod(8, 8);
        world.generatorVersion = WorldMeta::CavernVersion;
        world.genSettings.seed = sphere ? 42 : 4242;
        if (sphere) world.setShape(WorldShape::SphereOctahedral);
        world.caverns = std::make_shared<caves::Fields>(world);
        SurfaceSampler surface(world, assets);
        bool tested = false;
        for (int rz = 0; rz < 8 && !tested; rz++)
            for (int rx = 0; rx < 8 && !tested; rx++)
                for (auto n :
                     world.caverns->planner().regionPlan(rx, rz).nodes) {
                    if (n.kind != caves::CaveNodeKind::Chamber ||
                        n.centerY > 350)
                        continue;
                    const int cx = int(n.x) / 16, cz = int(n.z) / 16;
                    auto cells =
                        caves::visibleCells(*world.caverns, cx, cz, surface);
                    if (cells.empty()) continue;
                    auto slabs = caves::visibleWalls(
                        world.topology(), {n.x, double(n.centerY), n.z}, 9,
                        {{{unsigned(cx), 0, unsigned(cz)}, cells}}, nullptr);
                    CHECK(slabs.size() >= 2);
                    size_t faces = 0;
                    for (auto c : slabs) {
                        ChunkMesh mesh;
                        caves::appendWalls(mesh, c, world, surface, nullptr, 4);
                        for (size_t i = 0; i + 2 < mesh.indices.size();
                             i += 3) {
                            const auto& a = mesh.vertices[mesh.indices[i]];
                            const auto& b = mesh.vertices[mesh.indices[i + 1]];
                            const auto& d = mesh.vertices[mesh.indices[i + 2]];
                            // Sloped/clipped cave-floor profile polygons are
                            // checked by the natural-ramp case. Seams here
                            // cover the coarse greedy quads on integer cells.
                            if (std::abs(std::abs(a.nx) + std::abs(a.ny) +
                                         std::abs(a.nz) - 1.f) > 1e-3f)
                                continue;
                            // Coarse greedy quads carry the subpixel
                            // tangent overlap; exact floor-profile polygons
                            // do not.
                            const auto padded = [](float v) {
                                const float f = std::abs(v - std::round(v));
                                return f > .0005f && f < .002f;
                            };
                            if (!padded(a.x) && !padded(a.y) && !padded(a.z) &&
                                !padded(b.x) && !padded(b.y) && !padded(b.z) &&
                                !padded(d.x) && !padded(d.y) && !padded(d.z))
                                continue;
                            const double x = c.x * 16 + (a.x + b.x + d.x) / 3,
                                         y = c.y * 16 + (a.y + b.y + d.y) / 3,
                                         z = c.z * 16 + (a.z + b.z + d.z) / 3;
                            // Coarse rectangles overlap at their T junctions
                            // along the face only; polygon cliff/ramp faces
                            // keep their exact plane.
                            if (a.nx) CHECK(close(a.x, b.x) && close(a.x, d.x));
                            if (a.ny) CHECK(close(a.y, b.y) && close(a.y, d.y));
                            if (a.nz) CHECK(close(a.z, b.z) && close(a.z, d.z));
                            auto isAir = [&](double t) {
                                auto col = world.caverns->column(
                                    int(std::floor(x + t * a.nx)),
                                    int(std::floor(z + t * a.nz)));
                                return col.containsAir(
                                    int(std::floor(y + t * a.ny)));
                            };
                            CHECK(isAir(.5));
                            CHECK(!isAir(-.5));
                            ++faces;
                        }
                    }
                    CHECK(faces > 0);
                    tested = true;
                    break;
                }
        CHECK(tested);
    }
}

TEST(cavern_far_lod_patch_from_region_plan) {
    test::Assets assets;
    for (bool sphere : {false, true}) {
        auto world = worldForLod(8, 8);
        world.generatorVersion = WorldMeta::CavernVersion;
        world.genSettings.seed = sphere ? 42 : 4242;
        if (sphere) world.setShape(WorldShape::SphereOctahedral);
        world.caverns = std::make_shared<caves::Fields>(world);
        bool tested = false;
        for (int rz = 0; rz < 8 && !tested; ++rz)
            for (int rx = 0; rx < 8 && !tested; ++rx)
                for (const auto& n :
                     world.caverns->planner().regionPlan(rx, rz).nodes) {
                    if (n.kind != caves::CaveNodeKind::Chamber ||
                        n.centerY > 350)
                        continue;
                    TerrainLod::Patch patch{int(n.x) / 128 * 128,
                                            int(n.z) / 128 * 128, 4};
                    auto mesh =
                        caves::buildFarPatch(world, &assets, nullptr, patch);
                    if (mesh.vertices.empty()) continue;
                    CHECK(!mesh.indices.empty());
                    CHECK(mesh.indices.size() % 3 == 0);
                    SurfaceSampler ground(world, assets);
                    const int groundCeiling =
                        ground.height(int(n.x), int(n.z)) + 8;
                    double inward = 0, outward = 0;
                    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
                        const auto& a = mesh.vertices[mesh.indices[i]];
                        const auto& b = mesh.vertices[mesh.indices[i + 1]];
                        const auto& c = mesh.vertices[mesh.indices[i + 2]];
                        CHECK(a.layer >= 0.f && a.v == 2.f && a.u == -1.f);
                        for (const auto& p : {a, b, c}) {
                            CHECK(p.x >= -0.01f &&
                                  p.x <= float(patch.size()) + 0.01f);
                            CHECK(p.z >= -0.01f &&
                                  p.z <= float(patch.size()) + 0.01f);
                            CHECK(p.y >= -0.01f &&
                                  p.y <= float(WORLD_HEIGHT_Y) + 0.01f);
                            CHECK(p.y <= float(groundCeiling));
                        }
                        // Triangle winding agrees with the stored face
                        // normal (front faces point into the cave).
                        const double ux = b.x - a.x, uy = b.y - a.y,
                                     uz = b.z - a.z;
                        const double vx = c.x - a.x, vy = c.y - a.y,
                                     vz = c.z - a.z;
                        const double gx = uy * vz - uz * vy;
                        const double gy = uz * vx - ux * vz;
                        const double gz = ux * vy - uy * vx;
                        CHECK(gx * a.nx + gy * a.ny + gz * a.nz > 0.f);
                        const double x = double(patch.x) +
                                         (a.x + b.x + c.x) / 3.0,
                                     y = (a.y + b.y + c.y) / 3.0,
                                     z = double(patch.z) +
                                         (a.z + b.z + c.z) / 3.0;
                        const double reach = std::hypot(x - n.x, z - n.z);
                        if (reach > n.radius * 1.7 + 16.0 ||
                            std::abs(y - n.centerY) >
                                n.verticalRadius * 1.8 + 16.0)
                            continue;
                        const double dot = (x - n.x) * a.nx +
                                           (y - n.centerY) * a.ny +
                                           (z - n.z) * a.nz;
                        (dot < 0 ? inward : outward) += 1;
                    }
                    // Simplified chambers enclose the node with inward rock
                    // faces, not outward surface shells.
                    CHECK(inward > outward * 1.5);
                    auto again =
                        caves::buildFarPatch(world, &assets, nullptr, patch);
                    CHECK(again.vertices.size() == mesh.vertices.size());
                    CHECK(again.indices.size() == mesh.indices.size());
                    tested = true;
                    break;
                }
        CHECK(tested);
    }
}

TEST(cavern_far_lod_reaches_surface_range) {
    test::Assets assets;
    auto world = worldForLod(128, 128);
    world.generatorVersion = WorldMeta::CavernVersion;
    world.genSettings.seed = 4242;
    world.caverns = std::make_shared<caves::Fields>(world);
    ThreadPool pool(2);
    for (const auto& quality : TerrainLod::Qualities) {
        caves::FarLod lod(world, assets, pool, nullptr, 16u << 20,
                          quality.viewDistance);
        const Vec3d eye{8192.5, 300.5, 8192.5};
        lod.update(eye, 720.f);
        CHECK(lod.selectedCount() > 0);
        // High matches the surface far field (~6+ km patch coverage).
        if (quality.viewDistance >= 6144.f)
            CHECK(lod.farthestSelected(eye) > 6000.f);
    }
}
