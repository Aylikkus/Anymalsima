#include <filesystem>
#include <map>
#include <numeric>
#include <queue>
#include <set>

#include "flora_assets.hpp"
#include "lod_scene.hpp"
#include "serialization/file_io.hpp"
#include "serialization/section_container.hpp"
#include "test.hpp"
#include "test_assets.hpp"
#include "world/chunk/chunk_mesher.hpp"
#include "world/climate/world_clock.hpp"
#include "world/editing/terrain_edit_tracker.hpp"
#include "world/editing/world_editor.hpp"
#include "world/generation/location_generator.hpp"
#include "world/generation/surface_sampler.hpp"
#include "world/generation/world_generator.hpp"
#include "world/hydrology/fluid_cell.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/hydrology/surface_ice.hpp"
#include "world/lod/terrain_lod.hpp"
#include "world/save/chunk_codec.hpp"
#include "world/save/region_file.hpp"
#include "world/save/save_catalog.hpp"
#include "world/save/world_meta.hpp"

namespace {
constexpr int Width = 12;
constexpr int Height = 9;
constexpr int Side = TerrainTuning::RegionX;
constexpr int First = 4 * Width + 3;
constexpr int Second = 4 * Width + 8;
constexpr int Dry = 6 * Width + 6;
constexpr int Diagonal = 3 * Width + 1;
constexpr int WrappedCoast = 2 * Width + Width - 1;

World basinWorld() {
    World world{};
    world.width = Width;
    world.height = Height;
    world.genSettings = WorldGenSettings::fromSeed(2024);
    world.genSettings.width = Width;
    world.genSettings.height = Height;
    world.regions.resize(Width * Height);
    const auto set = [&](int i, int y, LandType land) {
        auto& region = world.regions[i];
        region = test::regionAt(y);
        region.coord = {unsigned(i % Width), unsigned(i / Width)};
        region.land = land;
    };
    for (int i = 0; i < Width * Height; ++i) set(i, 500, LandType::PLAINS);
    for (int z = 0; z <= 3; ++z) {
        set(z * Width + 3, 414 + z * 6, LandType::PLAINS);
        set(z * Width + 8, 452 + z * 6, LandType::PLAINS);
    }
    // The only low outlets are just north of the lake centers.
    set(First, 407, LandType::PLAINS);
    set(Second, 449, LandType::PLAINS);
    set(Dry, 350, LandType::PLAINS);
    set(Diagonal, 372, LandType::WATER);
    for (int z = 0; z <= 2; ++z) set(z * Width, 330, LandType::DEEP_WATER);
    // The east coast is connected to the edge through west-side neighbors.
    set(WrappedCoast, 330, LandType::DEEP_WATER);
    auto& river = world.rivers.emplace_back();
    river.path = {{{3, 5}, 1}, {{3, 4}, 2}};
    return world;
}

Vec2i center(int i) {
    return {i % Width * Side + Side / 2, i / Width * Side + Side / 2};
}

WaterSurface water(const GeneratedHydrology& hydrology, int region) {
    const auto p = center(region);
    return hydrology.waterAt(p.x, p.y);
}

// A wrapped map with an ocean edge and isolated one-region depressions. The
// depressions are the only inland basins, so their count shows how many lake
// candidates survive the climate filter.
World sparseLakeWorld(bool desert) {
    constexpr int W = 20, H = 20;
    World world{};
    world.width = W;
    world.height = H;
    world.genSettings = WorldGenSettings::fromSeed(4242);
    world.genSettings.width = W;
    world.genSettings.height = H;
    world.generatorVersion = WorldMeta::GeneratorVersion;
    world.regions.resize(W * H);
    const auto set = [&](int x, int z, int y, LandType land) {
        auto& region = world.regions[z * W + x];
        region = test::regionAt(y);
        region.coord = {unsigned(x), unsigned(z)};
        region.land = land;
        region.temperature_c = desert ? 30.f : 5.f;
        region.humidity = desert ? .1f : .9f;
    };
    for (int z = 0; z < H; ++z)
        for (int x = 0; x < W; ++x) set(x, z, 500, LandType::PLAINS);
    // A below-sea edge gives the wrapped map a drain without a Z border.
    for (int x = 0; x < W; ++x) set(x, 0, 300, LandType::DEEP_WATER);
    for (int z = 2; z < H - 1; z += 2)
        for (int x = 2; x < W - 1; x += 2) set(x, z, 450, LandType::PLAINS);
    return world;
}

int inlandBasins(const World& world) {
    const auto hydrology = GeneratedHydrology::build(world);
    if (!hydrology) return -1;
    int count = 0;
    for (size_t i = 0; i < world.regions.size(); ++i)
        count += hydrology->candidateBody(int(i)) > GeneratedHydrology::Sea;
    return count;
}

class WaterEditFixture {
   public:
    explicit WaterEditFixture(World& world, bool withIce = false,
                              IAssets* worldAssets = nullptr)
        : world(world),
          chunks(generator, pool, nullptr, world,
                 worldAssets ? worldAssets : configureAssets(withIce)),
          editor(chunks, nullptr,
                 (worldAssets ? *worldAssets : assets).getStorage<Block>()) {}

    void load(TilePos p, ChunkBlob blob = {}) {
        const ChunkCoord c{unsigned(p.x / 16), unsigned(p.y / 16),
                           unsigned(p.z / 16)};
        if (!chunks.isRegistered(c)) {
            const auto rx = c.x / CHUNKS_PER_REGION;
            const auto rz = c.z / CHUNKS_PER_REGION;
            chunks.registerChunk(c, {rx * 8, 0, rz * 8},
                                 &world.regions[rz * world.width + rx],
                                 std::move(blob));
        }
        for (int i = 0; i < 12 && !chunks.request(c); ++i) {
            chunks.update();
            CHECK(pool.wait_for(std::chrono::seconds(5)));
        }
        CHECK(chunks.isReady(c));
    }

    const Tile& tile(TilePos p) {
        const auto* result = chunks.tileAt(p.x, p.y, p.z);
        CHECK(result);
        return *result;
    }

    World& world;
    test::Assets assets;
    LocationGenerator generator;
    ThreadPool pool{2};
    ChunkManager chunks;
    WorldEditor editor;

   private:
    test::Assets* configureAssets(bool withIce) {
        if (withIce) {
            auto blocks = assets.getStorage<Block>().items;
            blocks.at(1).name = "blocks.ice";
            assets.setData(std::move(blocks));
        }
        return &assets;
    }
};

bool near(float a, float b, float epsilon = .01f) {
    return std::abs(a - b) <= epsilon;
}

fluid::Profile partialProfile(TileShape shape) {
    tile_geometry::CellGeometry geometry;
    tile_geometry::TilePiece piece;
    piece.id = 1;
    piece.blockId = 1;
    piece.shape = shape;
    CHECK(geometry.tryAdd(piece) == tile_geometry::PiecePlacement::Added);
    auto profile = fluid::Profile::make(geometry);
    return profile;
}

fluid::Profile partialLayer(std::optional<Vec3> offset = std::nullopt,
                            tile_geometry::LayerThickness thickness =
                                tile_geometry::LayerThickness::Cm50) {
    tile_geometry::CellGeometry geometry;
    CHECK(geometry.tryAdd(tile_geometry::TilePiece::layer(
              1, 1, thickness, offset.value_or(Vec3{}))) ==
          tile_geometry::PiecePlacement::Added);
    return fluid::Profile::make(geometry);
}
}  // namespace

TEST(hydrology_basin_outlets_and_wrap) {
    const auto world = basinWorld();
    const auto hydrology = GeneratedHydrology::build(world);
    const auto id = hydrology->candidateBody(First);
    const auto other = hydrology->candidateBody(Second);
    EQUAL(id, uint32_t(First + 2), "stable first basin");
    EQUAL(other, uint32_t(Second + 2), "stable second basin");
    EQUAL(hydrology->basin(id)->sillY, 433, "low sill");
    EQUAL(hydrology->basin(other)->sillY, 471, "high sill");
    EQUAL(hydrology->basin(id)->outlet, First - Width, "regional outlet");
    EQUAL(hydrology->catchment(First + Width), id, "uphill catchment");
    EQUAL(hydrology->candidateBody(Dry), 0u, "dry inland bowl");
    CHECK(!water(*hydrology, Dry).wet());
    CHECK(hydrology->candidateBody(Diagonal) > GeneratedHydrology::Sea);
    EQUAL(water(*hydrology, Diagonal).body, hydrology->candidateBody(Diagonal),
          "diagonal-only inland lake");
    EQUAL(water(*hydrology, WrappedCoast).body, GeneratedHydrology::Sea,
          "face-connected through X seam");
    const auto seam = center(WrappedCoast);
    EQUAL(hydrology->waterAt(seam.x - Side * Width, seam.y).surfaceY,
          WaterSurface::SeaBoundary, "wrapped sea level");

    const auto lake = hydrology->lake(id);
    const auto highLake = hydrology->lake(other);
    EQUAL(lake.sillY, 430, "sampled low sill");
    EQUAL(highLake.sillY, 465, "sampled high sill");
    EQUAL(lake.surfaceY, lake.sillY, "low lake fills to its sill");
    EQUAL(highLake.surfaceY, highLake.sillY, "high lake fills to its sill");
    CHECK(lake.outlet.has_value());
    EQUAL(water(*hydrology, First).surfaceY, lake.surfaceY,
          "refined first lake");
    EQUAL(water(*hydrology, Second).surfaceY, highLake.surfaceY,
          "refined second lake");
    const auto coverage = hydrology->refinedLakeCoverage();
    CHECK(coverage.at(First) > 0);
    EQUAL(coverage.at(Dry), 0, "a dry inland bowl has no preview lake");
    const auto& beds = hydrology->riverBeds();
    EQUAL(beds.size(), size_t(1), "generated river baseline");
    EQUAL(beds.front().size(), size_t(2), "bed samples");
    EQUAL(beds.front().back().catchment, id, "river receiving basin");
}

TEST(hydrology_desert_basins_are_sparse) {
    const int temperate = inlandBasins(sparseLakeWorld(false));
    const int desert = inlandBasins(sparseLakeWorld(true));
    auto legacy = sparseLakeWorld(true);
    legacy.generatorVersion = WorldMeta::SparseDesertWaterVersion - 1;
    const int previous = inlandBasins(legacy);
    CHECK(temperate > 0);
    CHECK(desert > 0);
    CHECK(previous > 0);
    // Desert rolls admit only a few percent of candidates. Keep a wide bound
    // so the test states the rarity rule without pinning one seed's roll.
    CHECK(desert * 3 < temperate);
    CHECK(desert * 3 < previous);
}

TEST(hydrology_channel_fast_forward_and_plug) {
    Reservoirs water(nullptr), restored(nullptr);
    constexpr uint32_t lake = 42, receiver = 43;
    for (auto* ledger : {&water, &restored}) {
        ledger->define(lake, StorageCurve::constantArea(100, 401, 421));
        ledger->define(receiver, StorageCurve::constantArea(500, 300, 310));
    }
    const auto capacity = water.volume(lake);
    water.transfer(receiver, -water.volume(receiver),
                   ReservoirExchange::Disposal);
    const TilePos mouth{1, 401, 5}, plug{2, 400, 5};
    CHECK(water.setChannelMouth(lake, {receiver, 0, 310}, mouth, mouth.y,
                                {mouth, plug}));
    water.advanceTo(60);
    EQUAL(water.volume(receiver), WaterUnitsPerBlock * 60, "receiver credited");
    EQUAL(water.volume(lake) + water.volume(receiver), capacity,
          "the lake pays for every unit delivered");
    restored.restore(water.encode());
    restored.blockChannelCell(plug);
    restored.advanceTo(7200);
    EQUAL(restored.volume(lake), water.volume(lake), "plug holds on reload");
    water.advanceTo(7200);
    EQUAL(water.volume(lake), 0, "a bottom outlet empties a finite lake");
    EQUAL(water.volume(receiver), capacity, "bulk drainage conserves water");
}

TEST(hydrology_sea_boundary_feeds_pond_and_stays_level) {
    auto world = basinWorld();
    auto hydro = GeneratedHydrology::build(world, {}, false);
    Reservoirs water(hydro);
    const auto seaBefore = water.volume(GeneratedHydrology::Sea);
    const auto inputBefore = water.exchanged(ReservoirExchange::Input);
    const TilePos gate{2, WaterSurface::SeaBoundary - 1, 3};
    const Reservoirs::BreachSurvey bowl{WaterSurface::SeaBoundary,
                                        {{{2, 3},
                                          WaterSurface::SeaBoundary - 5,
                                          WaterSurface::SeaBoundary - 4}}};
    CHECK(water.connectValley(GeneratedHydrology::Sea, gate, {1, gate.y, 3},
                              bowl, {{2, WaterSurface::SeaBoundary - 5, 3}}));
    const auto pond = water.snapshot()->pools.begin()->first;
    EQUAL(water.channelOpening(gate), 255,
          "a full face is the default opening");
    water.advanceTo(5);
    EQUAL(water.volume(GeneratedHydrology::Sea), seaBefore,
          "the sea holds its generated level");
    EQUAL(water.volume(pond), 5 * WaterUnitsPerBlock,
          "the wide pond reaches sea level and stops");
    EQUAL(water.exchanged(ReservoirExchange::Input) - inputBefore,
          5 * WaterUnitsPerBlock, "the fixed sea is an explicit input");

    water.blockChannelCell(gate);
    water.advanceTo(100);
    EQUAL(water.volume(pond), 5 * WaterUnitsPerBlock,
          "plugging the cut keeps the finite pond");
    Reservoirs restored(hydro);
    restored.restore(water.encode());
    EQUAL(restored.volume(pond), 5 * WaterUnitsPerBlock,
          "the pond survives reload");
    EQUAL(restored.volume(GeneratedHydrology::Sea), seaBefore,
          "reload keeps sea level fixed");
}

TEST(hydrology_opening_and_head_limit_channel_delivery) {
    constexpr uint32_t lake = 42, pond = 43;
    const auto build = [&](Reservoirs& water) {
        water.define(lake, StorageCurve::constantArea(100, 400, 410));
        water.define(pond, StorageCurve::constantArea(100, 300, 410));
        water.transfer(pond, -water.volume(pond), ReservoirExchange::Disposal);
        const TilePos mouth{1, 401, 1};
        CHECK(water.setChannelMouth(lake, {pond, 0, -1}, mouth, mouth.y,
                                    {mouth, {2, 401, 1}}));
        // A half-open face carries half the water of a full block per second.
        CHECK(water.setChannelOpening(mouth, 128));
        EQUAL(water.channelOpening(mouth), 128, "opening is recorded");
    };
    Reservoirs water(nullptr);
    build(water);
    const auto before = water.volume(lake);
    water.advanceTo(1);
    EQUAL(before - water.volume(lake), 128,
          "a half-open mouth delivers half a block");
    EQUAL(water.volume(pond), 128, "debit and credit the same amount");
    water.advanceTo(3);
    EQUAL(before - water.volume(lake), 384,
          "two more seconds keep the exact fraction");
    EQUAL(water.volume(lake) + water.volume(pond), before,
          "opening-limited delivery conserves volume");

    // A source only half a block above its sill transmits a proportional
    // rate. Advancing in one call and in one-second steps must agree.
    const auto shallow = [&](Reservoirs& ledger) {
        ledger.define(lake, StorageCurve::constantArea(100, 400, 402));
        ledger.define(pond, StorageCurve::constantArea(100, 300, 402));
        ledger.transfer(pond, -ledger.volume(pond),
                        ReservoirExchange::Disposal);
        // Half of the top block: the visible surface is 0.5 block above 401.
        ledger.transfer(lake, -100 * 255 / 2, ReservoirExchange::Disposal);
        const TilePos mouth{1, 401, 1};
        CHECK(ledger.setChannelMouth(lake, {pond, 0, -1}, mouth, mouth.y,
                                     {mouth, {2, 401, 1}}));
        CHECK(ledger.setChannelOpening(mouth, 128));
    };
    Reservoirs bulk(nullptr), stepped(nullptr);
    shallow(bulk);
    shallow(stepped);
    const auto shallowBefore = bulk.volume(lake);
    bulk.advanceTo(5);
    for (uint64_t step = 1; step <= 5; ++step) stepped.advanceTo(step);
    EQUAL(bulk.volume(lake), stepped.volume(lake),
          "one long step matches five one-second steps");
    // The first second delivers 128 * 0.5 = 64 units. Pressure then
    // falls as those units leave the 100-column source.
    EQUAL(shallowBefore - bulk.volume(lake), 316,
          "the falling waterline reduces delivery within a display band");
}

TEST(hydrology_competing_outlets_share_one_supply) {
    constexpr uint32_t lake = 70, first = 71, second = 72;
    Reservoirs water(nullptr);
    const auto shape = StorageCurve::constantArea(4, 400, 401);
    water.define(lake, shape);
    water.define(first, StorageCurve::constantArea(10, 300, 400));
    water.define(second, StorageCurve::constantArea(10, 300, 400));
    for (const auto body : {first, second})
        water.transfer(body, -water.volume(body), ReservoirExchange::Disposal);
    const TilePos one{1, 400, 1}, two{2, 400, 1};
    CHECK(water.setChannelMouth(lake, {first, 0, -1}, one, one.y,
                                {one, {1, 399, 1}}));
    CHECK(water.setChannelMouth(lake, {second, 0, -1}, two, two.y,
                                {two, {2, 399, 1}}));
    const auto before = water.volume(lake);
    water.advanceTo(1);
    CHECK(water.volume(first) > 0 && water.volume(second) > 0);
    EQUAL(water.volume(lake) + water.volume(first) + water.volume(second),
          before, "both mouths spend the same finite store exactly once");
    water.advanceTo(1000);
    EQUAL(water.volume(lake), shape.volumeAt(400),
          "the shared store stops at the lowest open sill");
    EQUAL(water.volume(first) + water.volume(second), before,
          "every delivered unit is credited");
}

TEST(hydrology_shallow_notch_drains_only_its_layer) {
    constexpr uint32_t lake = 60, pond = 61;
    constexpr int Bottom = 400, Top = 430;
    for (const int depth : {1, 2}) {
        Reservoirs water(nullptr);
        const auto shape = StorageCurve::constantArea(100, Bottom, Top);
        water.define(lake, shape);
        // A broad receiving hollow never reaches equal head during the test,
        // so the sill alone decides how much the lake releases.
        water.define(pond, StorageCurve::constantArea(10000, 300, Top));
        water.transfer(pond, -water.volume(pond), ReservoirExchange::Disposal);
        const int sill = Top - depth;
        const TilePos mouth{1, sill, 1};
        CHECK(water.setChannelMouth(lake, {pond, 0, -1}, mouth, sill,
                                    {mouth, {2, sill, 1}}));
        const auto before = water.volume(lake);
        water.advanceTo(100000);
        const auto released = before - water.volume(lake);
        EQUAL(released, WaterVolume(depth) * 100 * WaterUnitsPerBlock,
              "a notch releases exactly the layers above its lip");
        EQUAL(water.volume(pond), released, "the receiving pond is credited");
        EQUAL(water.volume(lake), shape.volumeAt(sill),
              "the lake keeps the water below the lip");
        water.blockChannelCell(mouth);
        water.advanceTo(200000);
        EQUAL(water.volume(pond), released, "a plug keeps the pond");
    }
}

TEST(hydrology_surface_runoff_reaches_the_sill) {
    Reservoirs water(nullptr), restored(nullptr);
    constexpr uint32_t lake = 42;
    const auto shape = StorageCurve::constantArea(10000, 400, 420);
    for (auto* ledger : {&water, &restored}) ledger->define(lake, shape);
    const TilePos mouth{16, 408, 16}, plug{17, 408, 16}, out{32, 402, 16};
    CHECK(water.setChannelMouth(lake, {0, 0, out.y}, mouth, mouth.y,
                                {out, plug, mouth}));
    water.advanceTo(120);
    CHECK(water.volume(lake) < shape.capacity());
    restored.restore(water.encode());
    water.advanceTo(86400);
    EQUAL(water.volume(lake), shape.volumeAt(mouth.y),
          "dry surface outlet reaches the sill in a game day");
    EQUAL(water.volume(lake) - water.exchanged(ReservoirExchange::Disposal),
          shape.capacity(), "runoff is explicitly accounted for");
    const auto before = restored.volume(lake);
    restored.blockChannelCell(plug);
    restored.advanceTo(86400);
    EQUAL(restored.volume(lake), before, "plugging a saved route stops runoff");
}

TEST(hydrology_saved_baseline_matches_new_chunk) {
    test::Assets assets;
    auto world = basinWorld();
    world.generatorVersion = WorldMeta::ShapedIceMarginVersion;
    world.hydrology = GeneratedHydrology::build(world);
    const auto p = center(First);
    const auto h = water(*world.hydrology, First).surfaceY;
    const auto root =
        std::filesystem::path(TEST_SCRATCH_DIR) / "hydrology_baseline";
    std::filesystem::remove_all(root);
    auto slot = save_catalog::create(world, world.regions[First].coord, root);
    auto reopened = save_catalog::readWorldMap(slot);
    CHECK(reopened->hydrology != nullptr);
    SurfaceSampler unloaded(*reopened, assets);
    const auto sample = unloaded.column(p.x, p.y);
    EQUAL(sample.water.body, world.hydrology->candidateBody(First),
          "stable body after reload");
    EQUAL(sample.water.surfaceY, h, "refined height after reload");
    EQUAL(unloaded.waterAt(p.x, p.y).surfaceY, h, "unloaded water query");
    EQUAL(reopened->hydrology->riverBeds().front().back().groundY,
          sample.surfaceY, "river bed uses the baseline terrain");

    const auto& region = reopened->regions[First];
    const auto terrain =
        TerrainNeighborhood::capture(*reopened, region.coord, assets);
    const ChunkCoord top{unsigned(p.x / Chunk::SIZE_X),
                         unsigned((h - 1) / Chunk::SIZE_Y),
                         unsigned(p.y / Chunk::SIZE_Z)};
    const auto columns = TerrainSampler(terrain).columns(top.x, top.z);
    CHECK(int(top.y) * Chunk::SIZE_Y > SEA_LEVEL_Y);
    for (const auto& column : columns.columns)
        CHECK(column.surface_y < int(top.y) * Chunk::SIZE_Y);
    LocationGenerator generator;
    CHECK(!generator.isAirChunk(top, columns));
    Chunk chunk{};
    const auto layers =
        LayersGenerator(reopened->genSettings, &assets).get(region);
    generator.generateChunk(chunk, top,
                            {region.coord.x * CHUNKS_PER_REGION, 0,
                             region.coord.y * CHUNKS_PER_REGION},
                            region, layers, {}, &columns);
    for (int z = 0; z < Chunk::SIZE_Z; ++z)
        for (int x = 0; x < Chunk::SIZE_X; ++x) {
            const auto column = unloaded.column(top.x * Chunk::SIZE_X + x,
                                                top.z * Chunk::SIZE_Z + z);
            for (int y = 0; y < Chunk::SIZE_Y; ++y) {
                const int wy = top.y * Chunk::SIZE_Y + y;
                CHECK(chunk.tiles[z][y][x].isLiquid() ==
                      column.water.fills(wy, column.surfaceY));
            }
        }
    CHECK(chunk.tiles[0][(h - 1) % Chunk::SIZE_Y][0].isLiquid());

    const std::atomic_bool cancelled{false};
    for (int spacing : {1, 2}) {
        const TerrainLod::Patch patch{p.x - 16, p.y - 16, spacing};
        const auto lod = TerrainLod::build(patch, unloaded, cancelled, 4);
        CHECK(!lod.water.vertices.empty());
        for (const auto& v : lod.water.vertices)
            EQUAL(v.y, sample.water.height(), "water mesh height");
    }

    // The same saved inputs opened as v13 keep the old generated water and
    // baseline over the explored frontier, even with a lake presentation tag.
    slot.meta.generatorVersion = WorldMeta::HydrologyVersion - 1;
    save_catalog::writeMeta(slot);
    const auto oldSlot = save_catalog::list(root).front();
    const auto legacy = save_catalog::readWorldMap(oldSlot);
    CHECK(!legacy->hydrology);
    SurfaceSampler oldWater(*legacy, assets);
    EQUAL(oldWater.height(p.x, p.y), sample.surfaceY, "same generated terrain");
    CHECK(!oldWater.waterAt(p.x, p.y).wet());
    const auto dry = center(Dry);
    CHECK(oldWater.height(dry.x, dry.y) < SEA_LEVEL_Y);
    EQUAL(oldWater.waterAt(dry.x, dry.y).surfaceY, WaterSurface::SeaBoundary,
          "unexplored legacy columns keep the original sea fill");
    CHECK(!unloaded.waterAt(dry.x, dry.y).wet());
}

TEST(hydrology_lod_fallback_refines_visible_water) {
    test::Assets assets;
    auto world = basinWorld();
    world.hydrology = GeneratedHydrology::build(world, {}, false);
    SurfaceSampler preview(world, assets, nullptr, nullptr,
                           SurfaceSampler::WaterDetail::CertifiedSea);
    SurfaceSampler exact(world, assets);
    const auto p = center(First);
    CHECK(!preview.waterAt(p.x, p.y).wet());
    CHECK(!exact.submerged(p.x, p.y, 428.f, true));
    CHECK(!exact.submerged(p.x, p.y, 500.f));
    CHECK(exact.submerged(p.x, p.y, 428.f));
    CHECK(exact.submerged(p.x, p.y, 428.f, true));

    const std::atomic_bool cancelled{false};
    const TerrainLod::Patch patch{p.x - 32, p.y - 32, 2};
    const auto first = TerrainLod::build(patch, preview, cancelled, 4);
    const auto refined = TerrainLod::build(patch, exact, cancelled, 4);
    const auto waterOnly =
        TerrainLod::build(patch, exact, cancelled, 4, false, true);
    CHECK(waterOnly.vertices.empty());
    CHECK(waterOnly.covers.empty());
    CHECK(waterOnly.waterLevels == refined.waterLevels);
    CHECK(waterOnly.water.indices == refined.water.indices);
    EQUAL(waterOnly.water.vertices.size(), refined.water.vertices.size(),
          "water-only job emits the same lake");
    CHECK(first.provisionalWater);
    CHECK(!first.vertices.empty());
    CHECK(first.water.vertices.empty());
    CHECK(!refined.provisionalWater);
    CHECK(!refined.water.vertices.empty());
    CHECK(first.indices == refined.indices);
    EQUAL(first.vertices.size(), refined.vertices.size(), "ground mesh size");
    for (size_t i = 0; i < first.vertices.size(); ++i)
        EQUAL(first.vertices[i].y, refined.vertices[i].y,
              "ground stays drawable");
    for (const auto& v : refined.water.vertices)
        EQUAL(v.y, exact.waterAt(p.x, p.y).height(), "refined lake height");

    // The fast depth predicate must agree with the full terrain surface
    // where a warped beach crosses the canonical wrap seam.
    for (unsigned rx : {0u, unsigned(Width - 1)}) {
        const auto data = TerrainNeighborhood::capture(world, {rx, 2}, assets);
        TerrainSampler terrain(data);
        for (int z = 2 * Side; z < 3 * Side; z += 5)
            for (int x = int(rx) * Side; x < int(rx + 1) * Side; x += 3)
                CHECK(terrain.belowSea(x, z) ==
                      (terrain.surface(x, z) < SEA_LEVEL_Y));
    }
}

TEST(hydrology_wrapped_river_profiles_and_meshes) {
    auto world = riverLodScene(32);
    world.hydrology = GeneratedHydrology::build(world);
    const auto& hydro = *world.hydrology;
    const auto& reaches = hydro.riverReaches();
    EQUAL(reaches.size(), size_t(2), "one river and one tributary");
    const auto& main = reaches.front();
    const auto& branch = reaches.back();
    CHECK(main.end == GeneratedHydrology::RiverEnd::Sea);
    EQUAL(main.receiver, GeneratedHydrology::Sea, "sea outlet");
    CHECK(branch.end == GeneratedHydrology::RiverEnd::Confluence);
    EQUAL(branch.receiver, main.id, "tributary flows into the main reach");
    CHECK(main.spring.unitsPerStep > 0);
    CHECK(!main.falls.empty());

    test::Assets assets;
    SurfaceSampler sampler(world, assets);
    const auto spring = sampler.column(main.spring.tile.x, main.spring.tile.y);
    EQUAL(spring.surfaceY, main.spring.rockY, "spring exposes rock");
    EQUAL(spring.soil.count, 0, "spring surface is bare rock");
    EQUAL(spring.water.depth(spring.surfaceY), 1, "one-block headwater");

    const int z = main.spring.tile.y;
    const int period = world.wrap().tiles;
    const auto left = sampler.waterAt(-1, z), right = sampler.waterAt(0, z);
    EQUAL(left.reach, main.id, "west side of the seam");
    EQUAL(right.reach, main.id, "east side of the seam");
    CHECK(left.surfaceY <= right.surfaceY);
    EQUAL(sampler.waterAt(period - 1, z).surfaceY, left.surfaceY,
          "canonical mouth profile");
    CHECK(left.flow.x < 0 && right.flow.x < 0);
    int deepest = 0;
    for (int x = main.spring.tile.x, prev = WORLD_HEIGHT_Y;
         x >= main.outlet.x - period; --x) {
        const auto column = sampler.column(x, z);
        CHECK(column.water.wet());
        CHECK(column.water.surfaceY <= prev);
        prev = column.water.surfaceY;
        if (column.water.reach == main.id)
            deepest = std::max(deepest, column.water.depth(column.surfaceY));
    }
    EQUAL(deepest, GeneratedHydrology::MaxRiverDepth, "deep channel depth");

    const auto& fall = main.falls.front();
    CHECK(fall.drop() >= GeneratedHydrology::MinFallDrop);
    CHECK(fall.drop() <= GeneratedHydrology::MaxFallDrop);
    EQUAL(sampler.waterAt(fall.lip.x, fall.lip.y).surfaceY, fall.lipY,
          "stable lip");
    EQUAL(sampler.waterAt(fall.landing.x, fall.landing.y).surfaceY,
          fall.landingY, "stable landing");
    CHECK(hydro.hasChannel(fall.lip.x, fall.lip.y, fall.lip.x + 1,
                           fall.lip.y + 1));
    CHECK(sampler.submerged(fall.lip.x, fall.lip.y, fall.lipY - .25f));
    CHECK(!sampler.submerged(fall.lip.x, fall.lip.y, fall.lipY + .25f));

    const std::atomic_bool cancelled{false};
    const auto isFallFace = [&](const BlockVertex& v) {
        return v.layer == -3 && v.nx < -.9f &&
               std::abs(v.x - fall.lip.x) < .01 &&
               std::abs(v.z - fall.lip.y) <= 1 && v.u < -.9f;
    };
    for (int spacing : {32, 1}) {
        // Position the boundary of the stepped patch on the lip itself.
        const TerrainLod::Patch patch{spacing == 1 ? fall.lip.x : 0,
                                      spacing == 1 ? fall.lip.y - 8 : 0,
                                      spacing};
        const auto mesh = TerrainLod::build(patch, sampler, cancelled, 4, true);
        bool lip = false, landing = false;
        for (const auto& v : mesh.water.vertices) {
            if (!isFallFace(v)) continue;
            lip |= v.y == fall.lipY;
            landing |= v.y == fall.landingY;
        }
        CHECK(lip);
        CHECK(landing);
        CHECK(mesh.water.bounds.minY <= fall.landingY);
        CHECK(mesh.water.bounds.maxY >= fall.lipY);
    }

    // The narrow channel falls between coarse sample rows. Both fallback
    // patches still reach the common X boundary at tile resolution.
    constexpr int seamSpacing = 64;
    const auto reachesSeam = [&](const TerrainLod::Patch patch, float edge,
                                 int expectedY) {
        SurfaceSampler fallback(world, assets, nullptr, nullptr,
                                SurfaceSampler::WaterDetail::CertifiedSea);
        const auto mesh =
            TerrainLod::build(patch, fallback, cancelled, 4, true);
        return std::any_of(
            mesh.water.vertices.begin(), mesh.water.vertices.end(),
            [&](const BlockVertex& v) {
                return v.x == edge && v.y == expectedY && v.z >= z &&
                       v.z <= z + 1 && v.u < -.9f && v.ny > .9f;
            });
    };
    CHECK(reachesSeam({0, 0, seamSpacing}, 0, right.surfaceY));
    CHECK(
        reachesSeam({period - TerrainLod::Cells * seamSpacing, 0, seamSpacing},
                    period, left.surfaceY));

    const auto& region =
        world.regions[fall.lip.y / Side * world.width + fall.lip.x / Side];
    const auto input =
        TerrainNeighborhood::capture(world, region.coord, assets);
    const unsigned cx = fall.lip.x / Chunk::SIZE_X;
    const unsigned cz = fall.lip.y / Chunk::SIZE_Z;
    const auto columns = TerrainSampler(input).columns(cx, cz);
    const auto layers = LayersGenerator(world.genSettings, &assets).get(region);
    const auto baseline = [&](int x, int y, int z) -> const Tile* {
        static const Tile solid{.block_id = 1, .lightLevel = {}};
        static const Tile water{
            .liquid = LiquidType::Water, .liquidLevel = 255, .lightLevel = {}};
        static const Tile air{};
        const auto column = sampler.column(x, z);
        if (y <= column.surfaceY) return &solid;
        return column.water.fills(y, column.surfaceY) ? &water : &air;
    };
    const auto waterColumn = [&](int x, int z) {
        return std::pair{sampler.height(x, z), sampler.waterAt(x, z)};
    };
    bool lip = false, landing = false;
    LocationGenerator generator;
    for (int slab = (fall.lipY - 1) / Chunk::SIZE_Y;
         slab >= fall.landingY / Chunk::SIZE_Y; --slab) {
        Chunk chunk{};
        const ChunkCoord coord{cx, unsigned(slab), cz};
        generator.generateChunk(chunk, coord, {}, region, layers, {}, &columns);
        const auto mesh = ChunkMesher(assets).build(chunk, coord, baseline, {},
                                                    baseline, waterColumn);
        for (auto v : mesh.water.vertices) {
            v.x += cx * Chunk::SIZE_X;
            v.z += cz * Chunk::SIZE_Z;
            v.y += slab * Chunk::SIZE_Y;
            if (!isFallFace(v)) continue;
            lip |= v.y == fall.lipY;
            landing |= v.y == fall.landingY;
        }
    }
    CHECK(lip);
    CHECK(landing);

    const auto root =
        std::filesystem::path(TEST_SCRATCH_DIR) / "river_baseline";
    std::filesystem::remove_all(root);
    auto slot = save_catalog::create(world, region.coord, root);
    slot.meta.generatorVersion = WorldMeta::RiverVersion;
    auto loaded = save_catalog::readWorldMap(slot);
    SurfaceSampler reloaded(*loaded, assets);
    EQUAL(reloaded.waterAt(fall.landing.x, fall.landing.y).surfaceY,
          fall.landingY, "reloaded landing level");
    EQUAL(reloaded.height(fall.lip.x, fall.lip.y),
          sampler.height(fall.lip.x, fall.lip.y), "reloaded lip bed");
    slot.meta.generatorVersion = WorldMeta::HydrologyVersion;
    auto v14 = save_catalog::readWorldMap(slot);
    CHECK(v14->hydrology->riverReaches().empty());
    // Preserve the wrapped outlet selected by the original full survey.
    const auto& outlet = main.outlet;
    EQUAL(v14->hydrology->waterAt(outlet.x, outlet.y).body,
          GeneratedHydrology::Sea, "first river column in the sea footprint");
    EQUAL(outlet.x, (world.width - 2) * Side + Side / 2,
          "stable outlet selected from the coastal survey");
    SurfaceSampler previous(*v14, assets);
    CHECK(previous.height(main.spring.tile.x, main.spring.tile.y) >
          spring.surfaceY);
    CHECK(!previous.waterAt(main.spring.tile.x, main.spring.tile.y).wet());
    std::filesystem::remove_all(root);

    const int fx = fall.lip.x, fz = fall.lip.y;
    const float lid = sampler.waterAt(fx, fz).height();
    auto frozen = std::make_shared<snow::polar::SurfaceSnapshot>();
    frozen->initialPacks = false;
    frozen->block = 3;
    frozen->iceBlock = 1;
    auto ice = std::make_shared<snow::PackTops>();
    (*ice)[{fx, fz}] = std::lround(double(lid) * snow::UnitsPerCubicMetre);
    frozen->ice[{unsigned(fx / Chunk::SIZE_X), unsigned(fz / Chunk::SIZE_Z)}] =
        ice;
    sampler.setSnow(frozen);
    CHECK(!sampler.waterAt(fx, fz).wet());
    EQUAL(TerrainLod::meshHeight({fx, fz, 2}, sampler, fx, fz), lid,
          "the coarse channel keeps the ice lid above the carved floor");
}

TEST(hydrology_natural_reach_profiles_and_coastal_preview) {
    auto world = riverLodScene(32);
    world.hydrology = GeneratedHydrology::build(world, {}, true, true);
    const auto& reaches = world.hydrology->riverReaches();
    CHECK(!reaches.empty());
    size_t falls = 0;
    for (const auto& reach : reaches) {
        CHECK(reach.falls.size() <= 1);
        falls += reach.falls.size();
        for (const auto& fall : reach.falls)
            CHECK(fall.drop() <= GeneratedHydrology::MaxFallDrop);
    }
    EQUAL(falls, size_t(0), "ordinary grades stay smooth");
    auto steep = riverLodScene(32);
    for (int row = 0; row < steep.height; ++row) {
        auto& ledge = steep.regions[row * steep.width + 1];
        ledge.land_height_m += 55;
        ledge.addFeature(FeatureMask::CLIFF);
    }
    steep.hydrology = GeneratedHydrology::build(steep, {}, true, true);
    size_t steepFalls = 0;
    for (const auto& reach : steep.hydrology->riverReaches()) {
        CHECK(reach.falls.size() <= 1);
        steepFalls += reach.falls.size();
    }
    CHECK(steepFalls > 0);
    const auto& main = reaches.front();
    test::Assets assets;
    SurfaceSampler exact(world, assets);
    SurfaceSampler fallback(world, assets, nullptr, nullptr,
                            SurfaceSampler::WaterDetail::Preview);
    bool curved = false;
    const auto head = main.spring.tile;
    const int rx = exact.wrapX(head.x) / Side, rz = head.y / Side;
    const int i = rz * world.width + rx;
    CHECK(world.regions[i].river.flow == RiverFlowDirection::NO);
    GeneratedHydrology::RiverPreviewMask mask;
    CHECK(world.hydrology->regionHasRiverWater(i, &mask));

    constexpr int Step = GeneratedHydrology::RiverPreviewStep;
    constexpr int Grid = GeneratedHydrology::RiverPreviewSide;
    GeneratedHydrology::RiverPreviewMask actual;
    for (int z = 0; z < Side; ++z)
        for (int x = 0; x < Side; ++x) {
            const int cell = z / Step * Grid + x / Step;
            if (!actual.test(cell) &&
                exact.waterAt(rx * Side + x, rz * Side + z).reach)
                actual.set(cell);
        }
    CHECK(actual.any());
    CHECK(mask == actual);
    for (int x = head.x - 96; x < head.x - 20; ++x)
        for (int dz : {-11, -10, -9, 9, 10, 11})
            curved |= exact.waterAt(x, head.y + dz).reach == main.id;
    CHECK(curved);
    CHECK(main.end == GeneratedHydrology::RiverEnd::Sea);
    const auto mouth = main.outlet;
    EQUAL(exact.waterAt(mouth.x, mouth.y).body, GeneratedHydrology::Sea,
          "the ocean survey certifies the river mouth");
    EQUAL(fallback.waterAt(mouth.x, mouth.y).surfaceY,
          WaterSurface::SeaBoundary, "fallback uses the certified river mouth");
    const auto patch =
        TerrainLod::Patch{mouth.x / 128 * 128, mouth.y / 128 * 128, 4};
    const std::atomic_bool cancel{false};
    const auto preview = TerrainLod::build(patch, fallback, cancel, 8, true);
    const auto all = TerrainLod::build(patch, exact, cancel, 8, true);
    CHECK(preview.indices == all.indices);
    EQUAL(preview.vertices.size(), all.vertices.size(), "stable terrain count");
    for (size_t i = 0; i < all.vertices.size(); ++i)
        EQUAL(preview.vertices[i].y, all.vertices[i].y, "stable terrain Y");
    CHECK(std::any_of(preview.water.vertices.begin(),
                      preview.water.vertices.end(), [&](const BlockVertex& v) {
                          return v.ny > .9f && v.layer == -2 &&
                                 v.y ==
                                     exact.waterAt(mouth.x, mouth.y).height();
                      }));
}

TEST(hydrology_river_banks_close_dry_faces) {
    auto world = riverLodScene(32);
    world.hydrology = GeneratedHydrology::build(world, {}, true, true);
    auto bounded = riverLodScene(32);
    bounded.hydrology =
        GeneratedHydrology::build(bounded, {}, true, true, true);
    test::Assets assets;
    SurfaceSampler before(world, assets);
    SurfaceSampler after(bounded, assets);
    constexpr std::array<Vec2i, 4> sides{{{-1, 0}, {1, 0}, {0, -1}, {0, 1}}};
    std::optional<Vec2i> bank;
    int count = 0;
    for (int z = 399; z < 500; ++z)
        for (int x = -240; x < 208; ++x) {
            const auto old = before.waterAt(x, z);
            const auto water = after.waterAt(x, z);
            for (const auto [dx, dz] : sides) {
                const int nx = x + dx, nz = z + dz;
                if (old.reach && !before.waterAt(nx, nz).wet() &&
                    before.height(nx, nz) < old.topTile())
                    bank = Vec2i{nx, nz};
                if (!water.reach || after.waterAt(nx, nz).wet()) continue;
                CHECK(after.height(nx, nz) >= water.topTile());
                ++count;
            }
        }
    CHECK(bank.has_value());
    CHECK(count > 0);

    // The raised bank is actual solid terrain in generated voxels.
    const int bx = after.wrapX(bank->x), bz = bank->y;
    const auto coord = Vec2u{unsigned(bx / Side), unsigned(bz / Side)};
    const auto& region = bounded.regions[coord.y * bounded.width + coord.x];
    const auto input = TerrainNeighborhood::capture(bounded, coord, assets);
    const int top = after.height(bx, bz);
    CHECK(top > before.height(bx, bz));
    const ChunkCoord slab{unsigned(bx / Chunk::SIZE_X),
                          unsigned(top / Chunk::SIZE_Y),
                          unsigned(bz / Chunk::SIZE_Z)};
    const auto columns = TerrainSampler(input).columns(slab.x, slab.z);
    const auto layers =
        LayersGenerator(bounded.genSettings, &assets).get(region);
    Chunk chunk{};
    LocationGenerator{}.generateChunk(chunk, slab, {}, region, layers, {},
                                      &columns);
    CHECK(
        chunk.tiles[bz % Chunk::SIZE_Z][top % Chunk::SIZE_Y][bx % Chunk::SIZE_X]
            .isSolid());
}

TEST(hydrology_generated_river_profile_cache) {
    for (auto version : {WorldMeta::DepressionTerrainVersion,
                         WorldMeta::DrainageNetworkVersion}) {
        auto world = riverLodScene(32);
        world.generatorVersion = version;
        world.hydrology =
            GeneratedHydrology::build(world, {}, true, true, true, true, true,
                                      true, true, nullptr, {}, 1);
        CHECK(!world.hydrology->riverReaches().empty());
        const auto profiles =
            world.hydrology->encodeRiverProfiles(world.generatorVersion);

        const auto parallel =
            GeneratedHydrology::build(world, {}, true, true, true, true, true,
                                      true, true, nullptr, {}, 4);
        CHECK(parallel->encodeRiverProfiles(version) == profiles);

        // Restore with the original route inputs absent, so a silent fallback
        // could not generate the expected channels.
        auto routeLess = world;
        routeLess.rivers.clear();
        const auto restored =
            GeneratedHydrology::build(routeLess, {}, true, true, true, true,
                                      true, true, true, nullptr, profiles);
        CHECK(restored->encodeRiverProfiles(world.generatorVersion) ==
              profiles);
        for (const auto& reach : world.hydrology->riverReaches()) {
            const auto a =
                world.hydrology->riverAt(reach.outlet.x, reach.outlet.y);
            const auto b = restored->riverAt(reach.outlet.x, reach.outlet.y);
            CHECK(bool(a) == bool(b));
            if (a) {
                EQUAL(b->water.reach, a->water.reach,
                      "restored channel identity");
                EQUAL(b->water.surfaceY, a->water.surfaceY,
                      "restored channel head");
                EQUAL(b->bedY, a->bedY, "restored channel bed");
            }
        }

        const auto root =
            std::filesystem::path(TEST_SCRATCH_DIR) / "river_profile_cache";
        std::filesystem::remove_all(root);
        const auto slot = save_catalog::create(world, {1, 3}, root);
        save_catalog::writeRiverProfiles(slot, *world.hydrology);
        const auto cache = slot.directory / "river_profiles.dat";
        CHECK(std::filesystem::is_regular_file(cache));
        CHECK(save_catalog::readWorldMap(slot)->hydrology->encodeRiverProfiles(
                  world.generatorVersion) == profiles);
        std::filesystem::remove(cache);
        CHECK(save_catalog::readWorldMap(slot)->hydrology->encodeRiverProfiles(
                  version) == profiles);
        const std::array broken{std::byte{0}};
        FileIO::writeBytesAtomic(cache, broken);
        CHECK(save_catalog::readWorldMap(slot)->hydrology->encodeRiverProfiles(
                  world.generatorVersion) == profiles);
        std::filesystem::remove_all(root);
    }
}

TEST(hydrology_drainage_branch_reaches_wrapped_sea) {
    using Hydro = GeneratedHydrology;
    auto world = riverLodScene(32);
    world.generatorVersion = WorldMeta::DrainageNetworkVersion;
    world.rivers.resize(2);
    world.rivers[1].path.resize(2);  // The saved tributary ends at its join.
    world.hydrology = Hydro::build(world, {}, true, true, true, true, true,
                                   true, true, nullptr, {}, 4);
    const auto& hydro = *world.hydrology;
    const auto& reaches = hydro.riverReaches();
    EQUAL(reaches.size(), 2u, "one trunk and one tributary");
    CHECK(reaches.front().end == Hydro::RiverEnd::Sea);
    CHECK(reaches.back().end == Hydro::RiverEnd::Confluence);
    EQUAL(reaches.back().receiver, reaches.front().id, "shared receiver");

    const auto wrap = world.wrap();
    unsigned seamSpans = 0;
    std::map<uint32_t, Vec2i> last;
    std::set<uint32_t> complete;
    unsigned dryBanks = 0;
    hydro.forEachPreviewRiverSegment([&](const auto& span) {
        if (complete.contains(span.reach)) return;
        const auto& reach =
            span.reach == reaches.front().id ? reaches.front() : reaches.back();
        const Vec2i from{span.fromX, span.fromZ};
        const Vec2i to{int(wrap.wrapTile(span.toX)),
                       int(wrap.wrapTileZ(span.toZ))};
        if (const auto previous = last.find(span.reach); previous != last.end())
            CHECK(previous->second == from);
        if (span.toX != to.x) ++seamSpans;
        auto a = hydro.sampleColumn(from.x, from.y).second;
        auto b = hydro.sampleColumn(to.x, to.y).second;
        CHECK(a.wet() && b.wet());
        // Overlapping channel cross-sections at the junction can be owned
        // by either reach. Along each centerline the water never runs uphill.
        if (a.reach == span.reach && b.reach == span.reach)
            CHECK(a.surfaceY >= b.surfaceY);
        constexpr std::array<Vec2i, 4> steps{
            {{-1, 0}, {1, 0}, {0, -1}, {0, 1}}};
        if (a.reach && a.reach == span.reach) {
            for (const auto step : steps) {
                auto wet = a;
                for (int offset = 1; offset <= 9; ++offset) {
                    const auto [bed, neighbor] = hydro.sampleColumn(
                        from.x + offset * step.x, from.y + offset * step.y);
                    if (!neighbor.wet()) {
                        CHECK(bed >= wet.topTile());
                        ++dryBanks;
                        break;
                    }
                    wet = neighbor;
                }
            }
        }
        last[span.reach] = to;
        if (to == reach.outlet) complete.insert(span.reach);
    });
    CHECK(dryBanks > 0);
    EQUAL(complete.size(), reaches.size(), "both channels reach their outlet");
    CHECK(!hydro.deltaFans().empty());
    CHECK(seamSpans > 0);
    const auto exit = reaches.front().outlet;
    EQUAL(hydro.sampleColumn(exit.x, exit.y).second.body, Hydro::Sea,
          "the trunk delivers to actual standing sea");
}

TEST(hydrology_wide_river_splits_across_full_delta_width) {
    using Hydro = GeneratedHydrology;
    constexpr int size = 12;
    auto world = World{};
    world.width = world.height = size;
    world.generatorVersion = WorldMeta::WideRiverVersion;
    world.genSettings = WorldGenSettings::fromSeed(90);
    world.genSettings.width = world.genSettings.height = size;
    world.regions.resize(size * size);
    for (int z = 0; z < size; ++z)
        for (int x = 0; x < size; ++x) {
            const bool sea = z < 3;
            auto& r = world.regions[z * size + x];
            r = test::regionAt(sea ? SEA_LEVEL_Y - 25 : SEA_LEVEL_Y + 5 + z);
            r.coord = {unsigned(x), unsigned(z)};
            r.land = sea ? LandType::DEEP_WATER : LandType::PLAINS;
        }
    auto& route = world.rivers.emplace_back();
    for (int z = 9; z >= 1; --z) route.path.push_back({{6, float(z)}, 8192});
    world.hydrology = Hydro::build(world, {}, true, true, true, true, true,
                                   true, true, nullptr, {}, 4);
    CHECK(world.hydrology);
    const auto& water = *world.hydrology;
    constexpr int centerX = 6 * Side + Side / 2;
    constexpr int centerZ = 7 * Side + Side / 2;
    const auto trunk = water.riverAt(centerX, centerZ);
    CHECK(trunk);
    EQUAL(trunk->radius * 2, 128.f, "full river width");
    for (int dx : {-59, 59})
        CHECK(water.sampleColumn(centerX + dx, centerZ).second.reach ==
              trunk->water.reach);
    CHECK(!water.sampleColumn(centerX + 73, centerZ).second.wet());

    EQUAL(water.deltaFans().size(), 1u, "one coastal fan");
    const auto& fan = water.deltaFans().front();
    EQUAL(fan.halfWidth * 2, 128.0, "fan spans the incoming width");
    std::vector<Vec2i> mouths;
    water.forEachPreviewRiverSegment([&](const auto& segment) {
        if (segment.fromX == fan.x && segment.fromZ == fan.z &&
            segment.radius0 < fan.halfWidth / 2)
            mouths.emplace_back();
        if (!mouths.empty())
            mouths.back() = {int(world.wrap().wrapTile(segment.toX)),
                             int(world.wrap().wrapTileZ(segment.toZ))};
    });
    CHECK(mouths.size() >= 4);
    double previous = -fan.halfWidth;
    double lastGap = 0.0;
    for (size_t i = 0; i < mouths.size(); ++i) {
        const auto mouth = mouths[i];
        CHECK(water.sampleColumn(mouth.x, mouth.y).second.body == Hydro::Sea);
        const double side =
            -(mouth.x - fan.x) * fan.dirZ + (mouth.y - fan.z) * fan.dirX;
        const double gap = side - previous;
        CHECK(gap > 0.0);
        if (i > 1) CHECK(std::abs(gap - lastGap) < 2.0);
        previous = side;
        lastGap = gap;
    }

    const auto profiles = water.encodeRiverProfiles(world.generatorVersion);
    const auto restored = Hydro::build(world, {}, true, true, true, true, true,
                                       true, true, nullptr, profiles, 1);
    CHECK(restored->encodeRiverProfiles(world.generatorVersion) == profiles);
    EQUAL(restored->riverAt(centerX, centerZ)->radius, 64.f,
          "profile cache preserves the maximum radius");
}

TEST(hydrology_continental_preview_refines_small_lakes_on_demand) {
    using Hydro = GeneratedHydrology;
    World world;
    world.generatorVersion = WorldMeta::WideRiverVersion;
    world.width = 528;
    world.height = 16;
    world.genSettings = WorldGenSettings::fromSeed(90);
    world.genSettings.width = world.width;
    world.genSettings.height = world.height;
    world.regions.resize(world.width * world.height);
    for (int z = 0; z < world.height; ++z)
        for (int x = 0; x < world.width; ++x) {
            const bool sea = z == 0;
            auto& region = world.regions[z * world.width + x];
            region = test::regionAt(sea ? 340 : 500);
            region.coord = {unsigned(x), unsigned(z)};
            region.land = sea ? LandType::DEEP_WATER : LandType::PLAINS;
        }
    constexpr int lakeX = 20, lakeZ = 8;
    const int index = lakeZ * world.width + lakeX;
    world.regions[index].land_height_m = 420;
    std::vector<uint16_t> coverage;
    const auto hydro = Hydro::build(world, {}, true, true, true, true, true,
                                    true, true, &coverage, {}, 1);
    CHECK(hydro);
    const auto body = hydro->candidateBody(index);
    CHECK(body > Hydro::Sea);
    EQUAL(coverage[index], 0, "atlas does not survey the small upland lake");
    const int x = lakeX * Side + Side / 2;
    const int z = lakeZ * Side + Side / 2;
    CHECK(!hydro->previewWaterAt(x, z, 420).wet());
    const auto close = hydro->previewWaterAt(x, z, 420, true);
    EQUAL(close.body, body, "the closer map surveys the real lake");
    EQUAL(hydro->sampleColumn(x, z).second.surfaceY, close.surfaceY,
          "gameplay uses the same lake stage");
}

TEST(hydrology_generated_drainage_replays_real_outlets) {
    using Hydro = GeneratedHydrology;
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto settings = WorldGenSettings::fromSeed(2296655828246361127ULL);
    settings.width = settings.height = 128;
    WorldGenerator generator;
    const auto world =
        generator.generate(settings, &assets, [] { return false; });
    CHECK(world.hydrology);
    const auto& hydro = *world.hydrology;
    const auto& reaches = hydro.riverReaches();
    const auto outlet =
        std::find_if(reaches.begin(), reaches.end(), [](const auto& reach) {
            return reach.lakeSource && reach.end == Hydro::RiverEnd::Sea;
        });
    CHECK(outlet != reaches.end());
    const auto source = *outlet->lakeSource;
    CHECK(hydro.lake(source.body).outlet.has_value());
    CHECK(hydro.sampleColumn(source.tile.x, source.tile.y).second.body ==
          source.body);
    CHECK(hydro.sampleColumn(outlet->outlet.x, outlet->outlet.y).second.body ==
          Hydro::Sea);

    SurfaceSampler detail(world, assets);
    SurfaceSampler lod(world, assets, nullptr, nullptr,
                       SurfaceSampler::WaterDetail::Preview);
    std::optional<Vec2i> streamTile;
    hydro.forEachPreviewRiverSegment([&](const auto& span) {
        if (streamTile || span.reach != outlet->id) return;
        if (detail.waterAt(span.fromX, span.fromZ).reach == outlet->id)
            streamTile = Vec2i{span.fromX, span.fromZ};
    });
    CHECK(streamTile);
    const auto [sx, sz] = *streamTile;
    const auto water = detail.waterAt(sx, sz);
    EQUAL(lod.waterAt(sx, sz).surfaceY, water.surfaceY,
          "terrain LOD uses the lake outlet stage");
    const int sy = water.topTile();
    const ChunkCoord slab{unsigned(sx / Chunk::SIZE_X),
                          unsigned(sy / Chunk::SIZE_Y),
                          unsigned(sz / Chunk::SIZE_Z)};
    const auto& region = world.regions[sz / Side * world.width + sx / Side];
    const auto terrain =
        TerrainNeighborhood::capture(world, region.coord, assets);
    const auto columns = TerrainSampler(terrain).columns(slab.x, slab.z);
    const auto layers = LayersGenerator(settings, &assets).get(region);
    Chunk chunk{};
    LocationGenerator{}.generateChunk(chunk, slab, {}, region, layers, {},
                                      &columns);
    const auto& tile =
        chunk.tiles[sz % Chunk::SIZE_Z][sy % Chunk::SIZE_Y][sx % Chunk::SIZE_X];
    CHECK(tile.liquid == LiquidType::Water);

    bool closedLake = false;
    const auto coverage = hydro.refinedLakeCoverage();
    for (int i = 0; i < int(world.regions.size()); ++i) {
        const auto body = hydro.candidateBody(i);
        if (body <= Hydro::Sea || hydro.basin(body)->seed != i || !coverage[i])
            continue;
        const auto lake = hydro.lake(body);
        if (lake.surfaceY < 0 || lake.outlet) continue;
        CHECK(std::none_of(
            reaches.begin(), reaches.end(), [&](const auto& reach) {
                return reach.lakeSource && reach.lakeSource->body == body;
            }));
        closedLake = true;
        break;
    }
    CHECK(closedLake);

    const auto profiles = hydro.encodeRiverProfiles(world.generatorVersion);
    const auto root =
        std::filesystem::path(TEST_SCRATCH_DIR) / "generated_drainage";
    std::filesystem::remove_all(root);
    const auto slot = save_catalog::create(world, {1, 3}, root);
    const auto rebuilt = save_catalog::readWorldMap(slot);
    CHECK(rebuilt->hydrology->encodeRiverProfiles(world.generatorVersion) ==
          profiles);
    save_catalog::writeRiverProfiles(slot, hydro);
    const auto cached = save_catalog::readWorldMap(slot);
    CHECK(cached->hydrology->encodeRiverProfiles(world.generatorVersion) ==
          profiles);
    std::filesystem::remove_all(root);
}

TEST(hydrology_parallel_lake_preview_matches_lazy_footprints) {
    const auto world = basinWorld();
    std::vector<uint16_t> coverage;
    const auto batched = GeneratedHydrology::build(
        world, {}, true, true, true, true, true, true, true, &coverage);
    const auto lazy = GeneratedHydrology::build(world, {}, true, true, true,
                                                true, true, true, true);
    CHECK(!coverage.empty());
    CHECK(coverage == lazy->refinedLakeCoverage());
    CHECK(batched->encodeRiverProfiles(WorldMeta::GeneratorVersion) ==
          lazy->encodeRiverProfiles(WorldMeta::GeneratorVersion));
}

TEST(hydrology_revised_outlets_share_water_faces_on_both_worlds) {
    using Hydro = GeneratedHydrology;
    constexpr std::array<Vec2i, 4> sides{{{1, 0}, {0, 1}, {-1, 0}, {0, -1}}};
    test::FloraAssets assets;
    test::loadAllContent(assets);
    for (const auto shape : {WorldShape::SphereOctahedral, WorldShape::Torus}) {
        const bool sphere = shape == WorldShape::SphereOctahedral;
        auto settings = WorldGenSettings::fromSeed(
            sphere ? 4242ULL : 2296655828246361127ULL);
        settings.width = settings.height = sphere ? 32 : 128;
        settings.setShape(shape);
        const auto world =
            WorldGenerator{}.generate(settings, &assets, [] { return false; });
        CHECK(world.hydrology);
        const auto& reaches = world.hydrology->riverReaches();
        CHECK(reaches.size() >= (sphere ? 20u : 50u));
        int sea = 0, lake = 0;
        std::set<uint32_t> verified;
        const auto columnAt = [&](const TileImage& image) {
            const int x = image.canonical.x, z = image.canonical.z;
            const auto data = TerrainNeighborhood::capture(
                world, {unsigned(x / Side), unsigned(z / Side)}, assets);
            const TerrainSampler terrain(data);
            const int floor = terrain.floorSurface(x, z);
            return std::pair{floor, terrain.water(x, z, floor)};
        };
        const auto topology = world.topology();
        for (const auto& reach : reaches) {
            CHECK(reach.receiver);
            if (!reach.lakeSource) {
                const auto [x, z] = reach.spring.tile;
                const auto [bed, spring] =
                    columnAt(topology.canonicalTile(x, z));
                EQUAL(bed, reach.spring.rockY, "spring opens on solid ground");
                EQUAL(spring.depth(bed), 1, "spring starts one cell deep");
                EQUAL(spring.reach, reach.id, "the reach owns its source");
                CHECK(world.hydrology->riverAt(x, z)->radius <= 1.25f);
                const auto neighborhood = TerrainNeighborhood::capture(
                    world, {unsigned(x / Side), unsigned(z / Side)}, assets);
                CHECK(!TerrainSampler(neighborhood)
                           .fineSurfaceIntersects(x, z, 1));
                // A deeper final floor must not inherit the authored spring
                // waterline, even when the footprint still owns the column.
                CHECK(!world.hydrology->waterAt(x, z, bed - 3).reach);
                CHECK(!world.hydrology->previewWaterAt(x, z, bed - 3).reach);
            }
            const auto receiver =
                topology.canonicalTile(reach.outlet.x, reach.outlet.y);
            const auto [floor, water] = columnAt(receiver);
            CHECK(water.depth(floor) > 0);
            if (reach.end == Hydro::RiverEnd::Confluence) {
                CHECK(verified.contains(reach.receiver));
                EQUAL(water.reach, reach.receiver,
                      "downstream reach owns outlet");
            } else {
                CHECK(reach.end == Hydro::RiverEnd::Sea ||
                      reach.end == Hydro::RiverEnd::Lake);
                EQUAL(water.body, reach.receiver, "standing body owns outlet");
                sea += reach.end == Hydro::RiverEnd::Sea;
                lake += reach.end == Hydro::RiverEnd::Lake;
            }
            bool contact = false;
            for (const auto [dx, dz] : sides) {
                const auto neighbor = topology.stepTile(receiver, dx, dz);
                const auto [bed, stream] = columnAt(neighbor);
                if (stream.reach != reach.id || stream.depth(bed) <= 0)
                    continue;
                const bool commonCell =
                    std::min(water.surfaceY, stream.surfaceY) >
                    std::max(floor, bed) + 1;
                const int sign =
                    neighbor.turn == SurfaceTurn::Rotate180 ? 1 : -1;
                contact |= commonCell ||
                           stream.fallsToward(water, dx * sign, dz * sign);
            }
            CHECK(contact);
            verified.insert(reach.id);
        }
        CHECK(sea > 0);
        if (!sphere) CHECK(lake > 0);

        SurfaceSampler sampler(world, assets);
        std::optional<Vec2i> descent;
        uint32_t activeReach = 0;
        const auto spans = world.hydrology->previewRiverSegments();
        for (const auto& span : spans) {
            const auto reach =
                std::ranges::find(reaches, span.reach, &Hydro::Reach::id);
            if (reach == reaches.end() || reach->lakeSource) continue;
            const auto water = sampler.waterAt(span.fromX, span.fromZ);
            const auto next = sampler.waterAt(span.toX, span.toZ);
            if (water.gradedRiver && next.reach == water.reach &&
                water.topTile() == next.topTile() + 1 && span.fromX >= 8 &&
                span.fromZ >= 8 && span.fromX < sampler.width() - 8 &&
                span.fromZ < sampler.depth() - 8) {
                descent = Vec2i{span.fromX, span.fromZ};
                activeReach = water.reach;
                break;
            }
        }
        CHECK(descent.has_value());
        const auto profiles =
            world.hydrology->encodeRiverProfiles(world.generatorVersion);
        auto replay = world;
        replay.rivers.clear();
        const auto restored =
            GeneratedHydrology::build(replay, {}, true, true, true, true, true,
                                      true, true, nullptr, profiles);
        CHECK(restored->encodeRiverProfiles(world.generatorVersion) ==
              profiles);
        const auto cached = restored->riverAt(descent->x, descent->y);
        CHECK(cached && cached->water.gradedRiver);
        const auto original = world.hydrology->riverAt(descent->x, descent->y);
        CHECK(original && cached->bedY == original->bedY &&
              cached->water.height() == original->water.height());
        const TerrainLod::Patch patch{descent->x / Side * Side,
                                      descent->y / Side * Side, 4};
        const std::atomic_bool cancel{false};
        const auto lod = TerrainLod::build(patch, sampler, cancel, 8, true);
        CHECK(std::ranges::any_of(lod.water.vertices, [](const auto& v) {
            return v.layer == -3 && v.ny > 0.f && v.ny < .999f;
        }));
        using Access = Reservoirs::CellAccess;
        Reservoirs activated(world.hydrology);
        WaterVolume initial = 0;
        int banks = 0, sediment = 0;
        struct Section {
            int top = 0, bottom = WORLD_HEIGHT_Y, width = 0;
            int low = WORLD_HEIGHT_Y, high = -1;
        };
        std::map<std::pair<int, int>, Section> sections;
        std::set<std::pair<int, int>> columns;
        for (const auto& span : spans) {
            if (span.reach != activeReach) continue;
            const int pad =
                int(std::ceil(std::max(span.radius0, span.radius1)));
            for (int z = std::min(span.fromZ, span.toZ) - pad;
                 z <= std::max(span.fromZ, span.toZ) + pad; ++z)
                for (int x = std::min(span.fromX, span.toX) - pad;
                     x <= std::max(span.fromX, span.toX) + pad; ++x) {
                    const auto p = topology.canonicalTile(x, z).canonical;
                    if (!columns.emplace(p.x, p.z).second) continue;
                    const auto wet = sampler.waterAt(p.x, p.z);
                    if (wet.reach != activeReach) continue;
                    Vec2i station{};
                    CHECK(world.hydrology->riverAt(p.x, p.z, &station));
                    const auto center =
                        topology.canonicalTile(station.x, station.y).canonical;
                    auto& section = sections[{center.x, center.z}];
                    section.top = std::max(section.top, wet.surfaceY);
                    section.bottom = std::min(section.bottom, wet.surfaceY);
                    ++section.width;
                    for (const auto [dx, dz] : sides) {
                        const auto bank =
                            topology.canonicalTile(p.x + dx, p.z + dz)
                                .canonical;
                        if (sampler.waterAt(bank.x, bank.z).wet()) continue;
                        const auto input = TerrainNeighborhood::capture(
                            world,
                            {unsigned(bank.x / Side), unsigned(bank.z / Side)},
                            assets);
                        const TerrainSampler terrain(input);
                        const auto rim = sampler.column(bank.x, bank.z);
                        CHECK(rim.surfaceY >= wet.topTile());
                        const int soil =
                            terrain.uncarvedSurface(bank.x, bank.z);
                        CHECK(rim.surfaceY <= soil);
                        section.low = std::min(section.low, soil);
                        section.high = std::max(section.high, soil);
                        ++banks;
                        if (rim.soil.depth_m) {
                            CHECK(rim.soil.riverSediment);
                            ++sediment;
                        }
                    }
                    const int bed = sampler.groundBed(p.x, p.z);
                    for (int y = bed + 1; y <= wet.topTile(); ++y)
                        initial += activated.creditLocal(
                            {p.x, y, p.z}, wet.fillAt(y, bed),
                            ReservoirExchange::Input);
                }
        }
        CHECK(banks > 0);
        CHECK(sediment > 0);
        int flat = 0;
        for (const auto& [point, section] : sections) {
            // Even where a ramp begins on the inside of a bend, the
            // highest water anywhere across it must fit the lower bank.
            CHECK(section.top <= section.low + 1);
            if (section.width > 1 && section.high > section.low &&
                section.high - section.low <= 3 &&
                section.top == section.bottom)
                ++flat;
        }
        CHECK(flat > 0);
        const auto access = [&](TilePos p) {
            const int bed = sampler.groundBed(p.x, p.z);
            if (p.y > bed) return Access::Open;
            return p.y == bed && sampler.groundShape(p.x, p.z).code()
                       ? Access::Open
                       : Access::Blocked;
        };
        activated.setProfileQuery(
            [&](TilePos p) -> std::optional<fluid::Profile> {
                if (p.y != sampler.groundBed(p.x, p.z)) return {};
                const auto shape = sampler.groundShape(p.x, p.z);
                if (!shape.code()) return {};
                tile_geometry::CellGeometry solid;
                solid.tryAdd({1, 1, shape});
                return fluid::Profile::make(solid);
            });
        CHECK(activated.hasActiveLocalWater());
        const auto before = activated.snapshot();
        const auto& spring =
            std::ranges::find(reaches, activeReach, &Hydro::Reach::id)->spring;
        const TilePos feed{spring.tile.x, spring.rockY + 1, spring.tile.y};
        bool moved = false;
        for (int tick = 1; tick <= 6; ++tick) {
            initial += activated.creditLocal(feed, spring.unitsPerStep,
                                             ReservoirExchange::Input);
            activated.advanceTo(tick, {}, access, 0, true);
            activated.flow(std::max<size_t>(65536, before->cells.size()),
                           access, 0, {}, true);
            const auto state = activated.snapshot();
            WaterVolume total = 0;
            state->cells.forEach([&](TilePos p, uint8_t amount) {
                CHECK(sampler.waterAt(p.x, p.z).wet());
                total += amount;
                moved |= amount != before->cells.fill(p);
            });
            EQUAL(total, initial, "activation conserves liquid volume");
            if (tick == 3) activated.restore(activated.encode());
        }
        CHECK(moved);
    }
}

TEST(hydrology_certified_delta_outlets_on_both_worlds) {
    using Hydro = GeneratedHydrology;
    constexpr std::array<Vec2i, 4> sides{{{1, 0}, {0, 1}, {-1, 0}, {0, -1}}};
    test::FloraAssets assets;
    test::loadAllContent(assets);
    for (const auto shape : {WorldShape::SphereOctahedral, WorldShape::Torus}) {
        const bool sphere = shape == WorldShape::SphereOctahedral;
        auto settings = WorldGenSettings::fromSeed(2296655828246361127ULL);
        settings.width = settings.height = sphere ? 64 : 128;
        settings.setShape(shape);
        const auto world =
            WorldGenerator{}.generate(settings, &assets, [] { return false; });
        CHECK(world.hydrology);
        const auto& hydro = *world.hydrology;
        CHECK(!hydro.deltaFans().empty());
        const auto topology = world.topology();
        SurfaceSampler lod(world, assets, nullptr, nullptr,
                           SurfaceSampler::WaterDetail::Preview);
        const auto sample = [&](const TilePos& p) {
            const auto terrain = TerrainNeighborhood::capture(
                world, {unsigned(p.x / Side), unsigned(p.z / Side)}, assets);
            const TerrainSampler sampler(terrain);
            const int floor = sampler.floorSurface(p.x, p.z);
            return std::pair{floor, sampler.water(p.x, p.z, floor)};
        };
        bool sawBroadMouth = false;
        for (const auto& fan : hydro.deltaFans()) {
            CHECK(fan.outlets.size() >= 3);
            // The approach stays broad past the fork. Near the sea only a
            // small fraction of a split cross-section should be dry land.
            const auto crossSection = [&](double t) {
                const int extent = int(std::ceil(1.35 * fan.halfWidth));
                int first = extent + 1, last = -extent - 1, wet = 0;
                for (int side = -extent; side <= extent; ++side) {
                    const int x = int(std::lround(
                        fan.x + fan.dirX * fan.length * t - fan.dirZ * side));
                    const int z = int(std::lround(
                        fan.z + fan.dirZ * fan.length * t + fan.dirX * side));
                    const auto [floor, water] = hydro.sampleColumn(x, z);
                    if (water.depth(floor) <= 0 ||
                        (water.reach != fan.reach && water.body != Hydro::Sea))
                        continue;
                    first = std::min(first, side);
                    last = side;
                    ++wet;
                }
                return std::pair{wet, std::max(0, last - first + 1)};
            };
            const auto [approachWet, approachSpan] = crossSection(.35);
            if (approachWet >= 1.7 * fan.halfWidth &&
                approachWet == approachSpan) {
                for (const double t : {.70, .78, .86, .94}) {
                    const auto [wet, span] = crossSection(t);
                    sawBroadMouth |= wet < span && wet >= .75 * span;
                }
            }
            const auto split = fan.splitDischarge(4093);
            CHECK(split.size() == fan.outlets.size());
            EQUAL(std::accumulate(split.begin(), split.end(), uint32_t(0)),
                  4093u, "branches share their parent's supply");
            std::set<std::pair<int, int>> mouths;
            for (const auto& outlet : fan.outlets) {
                CHECK(outlet.capacity > 0);
                CHECK(mouths.emplace(outlet.mouth.x, outlet.mouth.y).second);
                const auto image =
                    topology.canonicalTile(outlet.mouth.x, outlet.mouth.y);
                const auto [bed, sea] = sample(image.canonical);
                EQUAL(sea.body, Hydro::Sea, "branch mouth reaches the sea");
                CHECK(sea.depth(bed) > 0);
                const int aliasX = sphere ? -outlet.mouth.x - 1
                                          : outlet.mouth.x - topology.tilesX();
                const int aliasZ = sphere
                                       ? topology.tilesZ() - outlet.mouth.y - 1
                                       : outlet.mouth.y;
                EQUAL(lod.waterAt(aliasX, aliasZ).body, sea.body,
                      "the delta mouth survives its alternate chart image");
                bool sharedFace = false;
                for (const auto [dx, dz] : sides) {
                    const auto next = topology.stepTile(image, dx, dz);
                    const auto [ground, branch] = sample(next.canonical);
                    sharedFace |= branch.reach == fan.reach &&
                                  std::min(branch.surfaceY, sea.surfaceY) >
                                      std::max(ground, bed) + 1;
                }
                CHECK(sharedFace);
                const int index =
                    outlet.mouth.y / Side * world.width + outlet.mouth.x / Side;
                CHECK(world.regions[index].hasFeature(FeatureMask::DELTA));
            }
        }
        EQUAL(sawBroadMouth, true,
              sphere ? "Sphere has a broad approach and narrow bars"
                     : "Torus has a broad approach and narrow bars");
        const auto profiles = hydro.encodeRiverProfiles(world.generatorVersion);
        const auto replay =
            Hydro::build(world, {}, true, true, true, true, true, true, true,
                         nullptr, profiles, 1);
        CHECK(replay->encodeRiverProfiles(world.generatorVersion) == profiles);
    }
}

TEST(hydrology_river_sediment_matches_local_soil) {
    auto scene = riverLodScene(32);
    // Compare the sediment gate on the same reach profile generation.
    scene.generatorVersion = WorldMeta::DepressionTerrainVersion;
    const auto root =
        std::filesystem::path(TEST_SCRATCH_DIR) / "river_sediment";
    std::filesystem::remove_all(root);
    auto slot = save_catalog::create(scene, {1, 3}, root);
    const auto world = save_catalog::readWorldMap(slot);
    slot.meta.generatorVersion = WorldMeta::BoundedRiverVersion;
    const auto legacy = save_catalog::readWorldMap(slot);
    std::filesystem::remove_all(root);

    for (bool sand : {false, true}) {
        const uint8_t sedimentBlock = sand ? 3 : 2;
        Soil soil{};
        soil.id = 1;
        soil.name = sand ? "sand" : "loam";
        soil.block_name = sand ? "block3" : "block2";
        if (!sand) soil.topsoil_block_name = "block3";
        soil.depth_m = {4, 4};
        SoilPlacement placement;
        placement.allowed_land = {LandType::HILLS};
        soil.placement = {placement};
        test::Assets assets;
        assets.setData<Soil>({soil});
        SurfaceSampler before(*legacy, assets);
        SurfaceSampler after(*world, assets);

        const auto head = world->hydrology->riverReaches().front().spring;
        EQUAL(after.column(head.tile.x, head.tile.y).material, 7,
              "the aquifer outlet stays rock");
        std::optional<Vec2i> bed, bank;
        constexpr std::array<Vec2i, 4> sides{
            {{-1, 0}, {1, 0}, {0, -1}, {0, 1}}};
        for (int x = head.tile.x - 90; x < head.tile.x - 20; ++x)
            for (int z = head.tile.y - 20; z <= head.tile.y + 20; ++z) {
                if (!before.waterAt(x, z).reach) continue;
                if (!bed && before.column(x, z).material == 7 &&
                    after.column(x, z).soil.depth_m >= 2)
                    bed = Vec2i{x, z};
                for (const auto [dx, dz] : sides) {
                    const int nx = x + dx, nz = z + dz;
                    if (!bank && !before.waterAt(nx, nz).wet() &&
                        before.column(nx, nz).material == 7 &&
                        after.column(nx, nz).soil.depth_m >= 2)
                        bank = Vec2i{nx, nz};
                }
            }
        CHECK(bed.has_value());
        CHECK(bank.has_value());
        for (const auto& point : {bed, bank}) {
            const auto [x, z] = *point;
            const bool wet = point == bed;
            const auto column = after.column(x, z);
            EQUAL(column.surfaceY, before.height(x, z), "same bed and bank Y");
            EQUAL(column.water.surfaceY, before.waterAt(x, z).surfaceY,
                  "same water profile");
            EQUAL(column.material, 9, "LOD top shows local sediment");
            EQUAL(column.rockMaterial, 9, "smooth LOD sides show sediment");
            EQUAL(after.materialAt(x, column.surfaceY - 1, z), 9,
                  "stepped LOD sides show the actual sediment layer");
            if (wet) {
                CHECK(!column.soil.layers[0].topsoil);
                EQUAL(column.soil.cover, 0, "no underwater vegetation");
            }
            const Vec2u regionCoord{unsigned(x / Side), unsigned(z / Side)};
            const auto& region =
                world->regions[regionCoord.y * world->width + regionCoord.x];
            const auto input =
                TerrainNeighborhood::capture(*world, regionCoord, assets);
            const auto layers =
                LayersGenerator(world->genSettings, &assets).get(region);
            const auto blockAt = [&](int y) {
                const ChunkCoord coord{unsigned(x / Chunk::SIZE_X),
                                       unsigned(y / Chunk::SIZE_Y),
                                       unsigned(z / Chunk::SIZE_Z)};
                const auto columns =
                    TerrainSampler(input).columns(coord.x, coord.z);
                Chunk chunk{};
                LocationGenerator{}.generateChunk(chunk, coord, {}, region,
                                                  layers, {}, &columns);
                return chunk
                    .tiles[z % Chunk::SIZE_Z][y % Chunk::SIZE_Y]
                          [x % Chunk::SIZE_X]
                    .block_id;
            };
            EQUAL(blockAt(column.surfaceY), wet ? sedimentBlock : 3,
                  "chunk surface uses the local parent soil or topsoil");
            EQUAL(blockAt(column.surfaceY - 1), sedimentBlock,
                  "chunk bank face uses the local parent soil");
            EQUAL(blockAt(column.surfaceY - column.soil.depth_m), 1,
                  "rock remains below the sediment");
        }
    }
}

TEST(hydrology_river_continues_from_lake) {
    auto scene = basinWorld();
    for (int z : {0, 1})
        for (int x : {2, 3, 4}) {
            auto& region = scene.regions[z * Width + x];
            region.land = LandType::DEEP_WATER;
            region.land_height_m = 330;
        }
    scene.rivers.front().path = {{{3, 5}, 12}, {{3, 4}, 16}, {{3, 3}, 16},
                                 {{3, 2}, 16}, {{3, 1}, 16}, {{3, 0}, 16}};
    scene.rivers.push_back(scene.rivers.front());
    // The route begins in the lake and shares its downstream course.
    auto& duplicate = scene.rivers.back().path;
    duplicate.erase(duplicate.begin());
    // A separate inland lake has no saved downstream path.
    scene.rivers.emplace_back().path = {{{8, 5}, 8}, {{8, 4}, 12}};

    scene.generatorVersion = WorldMeta::ShapedIceMarginVersion;
    const auto root = std::filesystem::path(TEST_SCRATCH_DIR) / "lake_outlet";
    std::filesystem::remove_all(root);
    auto slot = save_catalog::create(scene, scene.regions[First].coord, root);
    const auto world = save_catalog::readWorldMap(slot);
    slot.meta.generatorVersion = WorldMeta::RiverSedimentVersion;
    const auto legacy = save_catalog::readWorldMap(slot);
    std::filesystem::remove_all(root);

    const auto& hydro = *world->hydrology;
    const uint32_t body = hydro.candidateBody(First);
    const auto lake = hydro.lake(body);
    CHECK(lake.surfaceY > WaterSurface::SeaBoundary);
    const auto& reaches = hydro.riverReaches();
    const auto inlet =
        std::find_if(reaches.begin(), reaches.end(), [&](const auto& reach) {
            return reach.end == GeneratedHydrology::RiverEnd::Lake &&
                   reach.receiver == body && reach.spring.unitsPerStep > 0;
        });
    CHECK(inlet != reaches.end());
    {
        Reservoirs water(world->hydrology);
        const auto mouth = inlet->outlet;
        // The path endpoint can itself be a lake tile. Project a
        // half-filled river terrace at that junction.
        const int top = lake.surfaceY, bed = top - 6;
        const WaterSurface river{top,   0,   inlet->id, {0, -1},
                                 false, 128, 5,         true};
        CHECK(water.openBreach(inlet->id, {10, top, 10},
                               {top + 1, {{{10, 10}, top, top}}}));
        const auto state = water.snapshot();
        const auto reduced =
            state->projectStanding(&hydro, mouth.x, mouth.y, bed, river, false);
        const auto supported =
            state->projectStanding(&hydro, mouth.x, mouth.y, bed, river);
        CHECK(supported.height() > reduced.height());
        CHECK(supported.height() <= river.height());
        CHECK(supported.reach == inlet->id);
    }
    CHECK(std::none_of(legacy->hydrology->riverReaches().begin(),
                       legacy->hydrology->riverReaches().end(),
                       [](const auto& reach) { return reach.lakeSource; }));
    const auto outlet =
        std::find_if(reaches.begin(), reaches.end(),
                     [](const auto& r) { return r.lakeSource; });
    CHECK(outlet != reaches.end());
    EQUAL(std::count_if(reaches.begin(), reaches.end(),
                        [](const auto& r) { return bool(r.lakeSource); }),
          1, "one outlet for the lake with a downstream route");
    EQUAL(outlet->lakeSource->body, body, "source basin");
    EQUAL(outlet->spring.unitsPerStep, 0u, "the lake supplies the reach");
    CHECK(outlet->end == GeneratedHydrology::RiverEnd::Sea);
    EQUAL(outlet->receiver, GeneratedHydrology::Sea, "outlet drains to sea");
    test::Assets assets;
    SurfaceSampler sampler(*world, assets);
    const auto source = outlet->lakeSource->tile;
    EQUAL(sampler.waterAt(source.x, source.y).body, body,
          "outlet begins in the surveyed lake");

    std::queue<Vec2i> queue;
    std::set<std::pair<int, int>> seen;
    queue.push(source);
    seen.emplace(source.x, source.y);
    constexpr std::array<Vec2i, 4> sides{{{-1, 0}, {1, 0}, {0, -1}, {0, 1}}};
    bool connected = false;
    std::optional<Vec2i> channel;
    while (!queue.empty() && !connected) {
        const auto [x, z] = queue.front();
        queue.pop();
        const auto water = sampler.waterAt(x, z);
        for (const auto [dx, dz] : sides) {
            const Vec2i next{x + dx, z + dz};
            const auto neighbor = sampler.waterAt(next.x, next.y);
            if (neighbor.reach != outlet->id &&
                neighbor.body != GeneratedHydrology::Sea)
                continue;
            const int solid =
                std::max(sampler.height(x, z), sampler.height(next.x, next.y));
            if (solid + 1 >= std::min(water.surfaceY, neighbor.surfaceY))
                continue;
            if (neighbor.body == GeneratedHydrology::Sea) {
                connected = true;
                break;
            }
            if (!channel) channel = next;
            if (seen.emplace(next.x, next.y).second) queue.push(next);
        }
    }
    CHECK(connected);
    CHECK(channel.has_value());
    const auto [x, z] = *channel;
    SurfaceSampler fallback(*world, assets, nullptr, nullptr,
                            SurfaceSampler::WaterDetail::Preview);
    EQUAL(fallback.waterAt(x, z).reach, outlet->id,
          "fallback LOD includes the lake outlet");
    const int y = sampler.waterAt(x, z).topTile();
    const ChunkCoord slab{unsigned(x / Chunk::SIZE_X),
                          unsigned(y / Chunk::SIZE_Y),
                          unsigned(z / Chunk::SIZE_Z)};
    const auto& region = world->regions[z / Side * Width + x / Side];
    const auto input =
        TerrainNeighborhood::capture(*world, region.coord, assets);
    const auto columns = TerrainSampler(input).columns(slab.x, slab.z);
    const auto layers =
        LayersGenerator(world->genSettings, &assets).get(region);
    Chunk chunk{};
    LocationGenerator{}.generateChunk(chunk, slab, {}, region, layers, {},
                                      &columns);
    const auto& tile =
        chunk.tiles[z % Chunk::SIZE_Z][y % Chunk::SIZE_Y][x % Chunk::SIZE_X];
    CHECK(tile.liquid == LiquidType::Water);

    // Close the lake outlet at its first river cross-section, before it has
    // a long enough upstream reach to act as the survey's supply port.
    for (int setback : {0, 1, 3, -3}) {
        const bool atInlet = setback < 0;
        const auto& reach = atInlet ? *inlet : *outlet;
        const Vec2i mouth = atInlet ? reach.outlet : Vec2i{x, z};
        const bool lakeSide = setback != 0;
        world->reservoirs = std::make_shared<Reservoirs>(world->hydrology);
        WaterEditFixture wall(*world);
        std::vector<EditRequest> blocks;
        for (int dz = -16; dz <= 16; ++dz)
            for (int dx = -16; dx <= 16; ++dx) {
                const Vec2i p{mouth.x + dx, mouth.y + dz};
                const auto river = sampler.waterAt(p.x, p.y);
                if (lakeSide ? river.body != body : river.reach != reach.id)
                    continue;
                // Also enclose the mouth three cells back into the lake.
                // No wall voxel in that case touches a river voxel.
                const int radius = std::max(1, std::abs(setback));
                int distance = radius + 1;
                for (int oz = -radius; oz <= radius; ++oz)
                    for (int ox = -radius; ox <= radius; ++ox) {
                        const int d = std::abs(ox) + std::abs(oz);
                        if (d >= distance) continue;
                        const auto adjacent =
                            sampler.waterAt(p.x + ox, p.y + oz);
                        if (lakeSide ? adjacent.reach == reach.id
                                     : adjacent.body == body)
                            distance = d;
                    }
                if (distance != radius) continue;
                for (int h = sampler.height(p.x, p.y) + 1; h < river.surfaceY;
                     ++h) {
                    const TilePos tile{p.x, h, p.y};
                    wall.load(tile);
                    blocks.push_back({tile, EditMode::Place, 1});
                }
            }
        const auto originalVolume = world->reservoirs->volume(body);
        CHECK(!blocks.empty());
        for (auto result : wall.editor.apply(blocks))
            CHECK(result == EditStatus::Applied);
        wall.chunks.commitWaterEdits();
        CHECK(world->reservoirs->damAt(reach.id).has_value());
        const auto sealed = world->reservoirs->snapshot();
        const auto& cut = sealed->riverStages.at(reach.id);
        CHECK(cut.damAge.has_value());
        if (atInlet) {
            for (uint64_t step = 1; step <= 1024 && world->reservoirs->volume(
                                                        body) == originalVolume;
                 ++step)
                world->reservoirs->advanceTo(step);
            CHECK(world->reservoirs->volume(body) < originalVolume);
            const auto before = world->reservoirs->volume(body);
            Reservoirs resumed(world->hydrology);
            resumed.restore(world->reservoirs->encode());
            CHECK(resumed.damAt(reach.id));
            EQUAL(resumed.volume(body), before, "saved inlet deficit");
        }
        if (setback == 3) {
            CHECK(!sealed->cells.empty());
            const auto parentVolume = world->reservoirs->volume(body);
            const auto cap =
                TilePos{blocks.front().pos.x, hydro.lake(body).surfaceY,
                        blocks.front().pos.z};
            wall.load(cap);
            CHECK(wall.editor.placeBlock(cap, 1) == EditStatus::Applied);
            wall.chunks.commitWaterEdits();
            EQUAL(world->reservoirs->volume(body), parentVolume,
                  "resurvey cannot spend the lake twice");
            WaterVolume trapped = 0;
            sealed->cells.forEach([&](TilePos cell, uint8_t fill) {
                if (!cut.isolatesLake(body, cell.x, cell.z)) return;
                const auto [bed, base] = hydro.sampleColumn(cell.x, cell.z);
                CHECK(
                    !sealed->projectStanding(&hydro, cell.x, cell.z, bed, base)
                         .wet());
                trapped += fill;
            });
            CHECK(trapped > 0);
            EQUAL(parentVolume + trapped, originalVolume,
                  "isolating the outlet conserves lake and pocket water");
            for (int i = 0; i < 12; ++i) wall.chunks.flowWater(512);
            EQUAL(world->reservoirs->volume(body), parentVolume,
                  "flow from the pocket leaves its former lake alone");
        }
    }

    // Generated outlet cells belong to the reach even when it runs dry.
    world->reservoirs = std::make_shared<Reservoirs>(world->hydrology);
    {
        WaterEditFixture shore(*world);
        shore.load({source.x, y, source.y});
        shore.load({x, y, z});
        const auto initialLake = world->reservoirs->volume(body);
        CHECK(world->reservoirs->setReachDelivery(outlet->id, 0));
        CHECK(!shore.tile({x, y, z}).isLiquid());
        shore.chunks.advanceWater(1);
        CHECK(world->reservoirs->snapshot()->cells.empty());
        EQUAL(world->reservoirs->volume(body), initialLake,
              "no duplicate shoreline drain");
        const TilePos plug{
            source.x, sampler.waterAt(source.x, source.y).topTile(), source.y};
        shore.load(plug);
        CHECK(shore.editor.placeBlock(plug, 1) == EditStatus::Applied);
        CHECK(shore.editor.removeBlock(plug) == EditStatus::Applied);
        shore.chunks.advanceWater(2);
        CHECK(shore.tile(plug).waterOrigin == WaterOrigin::Reservoir);
        CHECK(world->reservoirs->snapshot()->cells.empty());
    }
    world->reservoirs = std::make_shared<Reservoirs>(world->hydrology);
    auto& water = *world->reservoirs;
    WaterEditFixture f(*world);
    f.load({x, y, z});
    // A stored runoff route from inside this generated outlet duplicates
    // the reach. Keep the existing lake volume when discarding that route.
    CHECK(
        water.setChannelMouth(body, {0, 0, y - 1}, {x, y, z}, y, {{x, y, z}}));
    Reservoirs reopened(world->hydrology);
    reopened.restore(water.encode());
    EQUAL(reopened.channelCount(), 0u, "obsolete outlet runoff removed");
    CHECK(water.clearChannelMouth({x, y, z}));
    const auto full = sampler.waterAt(x, z);
    water.transfer(body, -1, ReservoirExchange::Disposal);
    sampler.setReservoirs(water.snapshot());
    EQUAL(sampler.waterAt(x, z).height(), full.height(),
          "one unit of drawdown preserves the channel");
    water.transfer(body, 1, ReservoirExchange::Input);
    const auto capacity = water.volume(body);
    CHECK(capacity > 0);
    CHECK(water.setSpringOpen(inlet->id, false));
    const auto sill = hydro.sampleColumn(source.x, source.y).first + 1;
    const auto retained = hydro.storageCurve(body).volumeAt(sill);
    CHECK(retained < capacity);
    water.advanceTo(1);
    CHECK(water.volume(body) < capacity);
    sampler.setReservoirs(water.snapshot());
    CHECK(sampler.waterAt(x, z).wet());
    const auto dryAt = uint64_t(capacity) + 86400;
    Reservoirs resumed(world->hydrology);
    resumed.restore(water.encode());
    water.advanceTo(dryAt);
    resumed.advanceTo(dryAt);
    EQUAL(resumed.volume(body), water.volume(body),
          "lake outlet drawdown resumes after reload");
    EQUAL(water.volume(body), retained,
          "the blocked inlet leaves water beneath the outlet sill");
    sampler.setReservoirs(water.snapshot());
    CHECK(!sampler.waterAt(x, z).wet());
    CHECK(f.tile({x, y, z}).liquid == LiquidType::None);
    const auto mouth = inlet->outlet;
    CHECK(!sampler.waterAt(mouth.x, mouth.y).wet());
    const auto path = hydro.lakeInflowAt(mouth.x, mouth.y);
    CHECK(path);
    std::optional<TilePos> shelf;
    for (int dz = -16; dz <= 16 && !shelf; ++dz)
        for (int dx = -16; dx <= 16 && !shelf; ++dx) {
            if (!dx && !dz) continue;
            const int tx = mouth.x + dx, tz = mouth.y + dz;
            if (hydro.lakeInflowAt(tx, tz) == path &&
                !sampler.waterAt(tx, tz).wet())
                shelf = TilePos{tx, sampler.height(tx, tz) + 1, tz};
        }
    if (!shelf)
        shelf = TilePos{mouth.x, sampler.height(mouth.x, mouth.y) + 1, mouth.y};
    f.load(*shelf);
    CHECK(f.tile(*shelf).liquid == LiquidType::None);
    CHECK(water.setSpringOpen(inlet->id, true));
    water.advanceTo(dryAt + 10000);
    sampler.setReservoirs(water.snapshot());
    CHECK(!sampler.waterAt(x, z).wet());
    const auto stream = sampler.waterAt(mouth.x, mouth.y);
    EQUAL(stream.reach, inlet->id, "shallow inflow crosses the exposed shelf");
    CHECK(stream.topFill < 255);
    const auto shelfStream = sampler.waterAt(shelf->x, shelf->z);
    EQUAL(shelfStream.reach, inlet->id, "inflow continues past the mouth");
    CHECK(f.tile(*shelf).liquid == LiquidType::Water);
    EQUAL(f.tile(*shelf).liquidLevel, shelfStream.topFill,
          "the thin inlet stream also appears in the loaded voxels");
    water.advanceTo(dryAt + 22000);
    CHECK(water.volume(body) > 0 && water.volume(body) < capacity);
    water.advanceTo(dryAt + uint64_t(capacity) + 86400);
    sampler.setReservoirs(water.snapshot());
    EQUAL(water.volume(body), capacity, "the inlet fills the lake again");
    EQUAL(sampler.waterAt(x, z).reach, outlet->id,
          "a full lake feeds its outlet");

    // Start the same course inside the lake, with no upstream source.
    scene.rivers.erase(scene.rivers.begin());
    const auto isolated = GeneratedHydrology::build(scene, {}, true, true, true,
                                                    true, true, true, true);
    const auto& routes = isolated->riverReaches();
    const auto isolatedOutlet =
        std::find_if(routes.begin(), routes.end(), [&](const auto& r) {
            return r.lakeSource && r.lakeSource->body == body;
        });
    CHECK(isolatedOutlet != routes.end());
    Reservoirs unserved(isolated);
    CHECK(unserved.setReachDelivery(isolatedOutlet->id, 0));
    unserved.transfer(body, -64, ReservoirExchange::Disposal);
    const auto drained = unserved.volume(body);
    unserved.advanceTo(86400);
    EQUAL(unserved.held(isolatedOutlet->id), 0, "no implicit outlet supply");
    EQUAL(unserved.volume(body), drained, "no implicit lake refill");
    EQUAL(unserved.exchanged(ReservoirExchange::Input), 0, "no input");
}

TEST(hydrology_coastal_basin_fills_at_sea_level) {
    World world{};
    world.width = 8;
    world.height = 7;
    world.genSettings = WorldGenSettings::fromSeed(2);
    world.genSettings.width = world.width;
    world.genSettings.height = world.height;
    for (int z = 0; z < world.height; ++z)
        for (int x = 0; x < world.width; ++x) {
            // The coarse water regions touch at a corner. Coast warping
            // opens a face-connected passage at tile resolution.
            const bool low =
                (x == 3 && z <= 2) || (x == 4 && z == 3) || (x == 6 && z == 4);
            auto& region = world.regions.emplace_back();
            region = test::regionAt(low ? 374 : 405);
            region.coord = {unsigned(x), unsigned(z)};
            region.land = low ? LandType::WATER : LandType::PLAINS;
        }
    constexpr Vec2u regionCoord{4, 3};
    constexpr int x = regionCoord.x * Side + Side / 2;
    constexpr int z = regionCoord.y * Side + Side / 2;
    const auto legacy = GeneratedHydrology::build(world, {}, false);
    world.hydrology = GeneratedHydrology::build(world, {}, false, false, false,
                                                false, false, true);
    const auto& hydro = *world.hydrology;
    CHECK(hydro.candidateBody(3 * world.width + 4) > GeneratedHydrology::Sea);
    CHECK(!legacy->waterAt(x, z, 370).wet());

    test::Assets assets;
    SurfaceSampler pending(world, assets, nullptr, nullptr,
                           SurfaceSampler::WaterDetail::Preview);
    CHECK(pending.height(x, z) < SEA_LEVEL_Y);
    CHECK(!pending.waterAt(x, z).wet());
    const auto pendingPatch =
        TerrainLod::build({x, z, 1}, pending, std::atomic_bool{false}, 8, true);
    CHECK(pendingPatch.provisionalWater);
    CHECK(pendingPatch.water.vertices.empty());
    SurfaceSampler sampler(world, assets);
    const auto col = sampler.column(x, z);
    EQUAL(col.water.body, GeneratedHydrology::Sea, "coastal basin joins sea");
    EQUAL(col.water.surfaceY, WaterSurface::SeaBoundary, "same sea level");
    CHECK(hydro.uniformWater(x - 2, z - 2, x + 3, z + 3,
                             GeneratedHydrology::Sea));
    CHECK(!hydro.uniformWater(x - 2, z - 2, x + 3, z + 3, 0));
    SurfaceSampler preview(world, assets, nullptr, nullptr,
                           SurfaceSampler::WaterDetail::Preview);
    EQUAL(preview.column(x, z).water.body, GeneratedHydrology::Sea,
          "cached coastal footprint also supplies distant water");
    CHECK(sampler.waterAt(6 * Side + Side / 2, 4 * Side + Side / 2).body >
          GeneratedHydrology::Sea);

    const int y = col.water.topTile();
    const ChunkCoord slab{unsigned(x / Chunk::SIZE_X),
                          unsigned(y / Chunk::SIZE_Y),
                          unsigned(z / Chunk::SIZE_Z)};
    const auto& region = world.regions[3 * world.width + 4];
    const auto inputs =
        TerrainNeighborhood::capture(world, regionCoord, assets);
    const auto columns = TerrainSampler(inputs).columns(slab.x, slab.z);
    const auto layers = LayersGenerator(world.genSettings, &assets).get(region);
    Chunk chunk{};
    LocationGenerator{}.generateChunk(chunk, slab, {}, region, layers, {},
                                      &columns);
    CHECK(chunk.tiles[z % Chunk::SIZE_Z][y % Chunk::SIZE_Y][x % Chunk::SIZE_X]
              .liquid == LiquidType::Water);
}

TEST(hydrology_ocean_crosses_the_coarse_shore_halo) {
    World world{};
    world.width = 4;
    world.height = 8;
    world.genSettings = WorldGenSettings::fromSeed(2);
    world.genSettings.width = world.width;
    world.genSettings.height = world.height;
    for (int z = 0; z < world.height; ++z)
        for (int x = 0; x < world.width; ++x) {
            const bool low = z <= 4 || z == 6;
            auto& region = world.regions.emplace_back();
            region = test::regionAt(low ? SEA_LEVEL_Y - 12 : SEA_LEVEL_Y + 24);
            region.coord = {unsigned(x), unsigned(z)};
            // Only the first rows are coarse ocean. The valley continues
            // below sea level far past their neighboring region.
            region.land = z <= 1 ? LandType::WATER : LandType::PLAINS;
        }
    world.hydrology = GeneratedHydrology::build(world, {}, false, false, false,
                                                false, false, true, true);
    const auto& hydro = *world.hydrology;
    CHECK(hydro.regionHasOcean(3 * world.width));
    CHECK(!hydro.regionHasOcean(6 * world.width + 1));
    CHECK(hydro.wetAtPoint(-1, 3 * Side + Side / 2));
    CHECK(!hydro.wetAtPoint(Side, 6 * Side + Side / 2));
    test::Assets assets;
    SurfaceSampler sampler(world, assets);
    const int sea = WaterSurface::SeaBoundary;
    for (int z : {3 * Side - 1, 3 * Side, 3 * Side + Side / 2, 4 * Side}) {
        for (int x : {-1, 0, Side - 1, Side}) {
            const auto sample = sampler.column(x, z);
            EQUAL(sample.surfaceY < SEA_LEVEL_Y, true,
                  "fixture has a low valley at " + std::to_string(x) + "," +
                      std::to_string(z));
            EQUAL(sample.water.body, GeneratedHydrology::Sea,
                  "connected below-sea terrain fills across region borders");
            EQUAL(sample.water.surfaceY, sea, "coast shares one waterline");
            CHECK(hydro.connectedAt(GeneratedHydrology::Sea, x, z, sea - 1));
        }
    }
    CHECK(hydro.uniformWater(-1, 3 * Side - 1, 2, 3 * Side + 1,
                             GeneratedHydrology::Sea));
    constexpr int enclosedZ = 6 * Side + Side / 2;
    const auto enclosed = sampler.column(Side, enclosedZ);
    CHECK(enclosed.surfaceY < SEA_LEVEL_Y);
    CHECK(enclosed.water.body != GeneratedHydrology::Sea);
    CHECK(!hydro.connectedAt(GeneratedHydrology::Sea, Side, enclosedZ, sea));
}

TEST(hydrology_sea_and_high_lake_share_region) {
    World world{};
    world.width = 8;
    world.height = 7;
    world.genSettings = WorldGenSettings::fromSeed(24);
    world.genSettings.width = world.width;
    world.genSettings.height = world.height;
    for (int z = 0; z < world.height; ++z)
        for (int x = 0; x < world.width; ++x) {
            const bool ocean = x == 3 && z <= 2;
            auto& region = world.regions.emplace_back();
            region = test::regionAt(ocean ? 375 : 414);
            if (x == 4 && (z == 3 || z == 4)) region.land_height_m = 394;
            if (x == 4 && z == 2) region.land_height_m = 405;
            region.coord = {unsigned(x), unsigned(z)};
            region.land = ocean ? LandType::WATER : LandType::PLAINS;
        }
    constexpr Vec2u regionCoord{4, 3};
    constexpr int x = regionCoord.x * Side, z = regionCoord.y * Side;
    const auto legacy = GeneratedHydrology::build(world, {}, false, false,
                                                  false, false, false, true);
    world.hydrology = GeneratedHydrology::build(world, {}, false, false, false,
                                                false, false, true, true);
    const auto& hydro = *world.hydrology;
    const uint32_t lakeId = hydro.candidateBody(3 * world.width + 4);
    CHECK(lakeId > GeneratedHydrology::Sea);

    test::Assets assets;
    SurfaceSampler sampler(world, assets);
    const auto shore = sampler.column(x, z);
    CHECK(shore.surfaceY < SEA_LEVEL_Y);
    CHECK(!legacy->waterAt(x, z, shore.surfaceY).wet());
    EQUAL(shore.water.body, GeneratedHydrology::Sea, "sea crosses lake region");
    EQUAL(shore.water.surfaceY, WaterSurface::SeaBoundary, "shore water level");
    CHECK(hydro.uniformWater(x, z, x + 1, z + 1, GeneratedHydrology::Sea));
    CHECK(!hydro.uniformWater(x, z, x + 1, z + 1, lakeId));
    const auto lake = sampler.column(x + Side / 2, z + Side / 2);
    EQUAL(lake.water.body, lakeId, "the inland lake has its own basin");
    EQUAL(lake.water.surfaceY, legacy->lake(lakeId).surfaceY,
          "terrain still supports the original lake level");
    CHECK(lake.water.surfaceY > shore.water.surfaceY);

    const auto columns =
        TerrainSampler(TerrainNeighborhood::capture(world, regionCoord, assets))
            .columns(x / Chunk::SIZE_X, z / Chunk::SIZE_Z);
    EQUAL(columns.columns.front().water.body, shore.water.body,
          "chunk generation agrees with distant water");
    EQUAL(columns.columns.front().water.surfaceY, shore.water.surfaceY,
          "chunk generation agrees with the distant surface height");
    const auto mesh =
        TerrainLod::build({x, z, 1}, sampler, std::atomic_bool{false}, 8, true);
    CHECK(std::any_of(mesh.water.vertices.begin(), mesh.water.vertices.end(),
                      [&](const BlockVertex& vertex) {
                          return vertex.x == x && vertex.z == z &&
                                 vertex.y == shore.water.height() &&
                                 vertex.ny > .9f;
                      }));
}

TEST(hydrology_reservoir_reconciles_saved_and_unloaded_water) {
    auto world = basinWorld();
    // Extend the wrapped coast into a broad sea, with a shallow shore
    // next to the existing inland terrain.
    for (int z = 0; z < Height; ++z)
        for (int x : {0, 1, Width - 2, Width - 1}) {
            auto& r = world.regions[z * Width + x];
            r.land = LandType::DEEP_WATER;
            r.land_height_m = 325;
        }
    world.rivers.clear();
    world.generatorVersion = WorldMeta::ShapedIceMarginVersion;
    world.hydrology = GeneratedHydrology::build(world);
    constexpr auto sea = GeneratedHydrology::Sea;
    constexpr int top = WaterSurface::SeaBoundary;
    constexpr auto layer = 4 * WaterUnitsPerBlock;
    const auto addLedger = [&](World& w) {
        w.reservoirs = std::make_shared<Reservoirs>(w.hydrology);
        w.reservoirs->define(sea, StorageCurve::constantArea(4, 315, top));
    };
    addLedger(world);

    test::Assets assets;
    LocationGenerator generator;
    ThreadPool pool{2};
    ChunkMesher mesher(assets);
    const auto root = std::filesystem::path(TEST_SCRATCH_DIR) / "live_water";
    std::filesystem::remove_all(root);
    const auto slot = save_catalog::create(world, {0, 2}, root);
    const auto cx = unsigned(2), cz = unsigned(20);
    const ChunkCoord upper{cx, unsigned((top - 1) / 16), cz};
    const ChunkCoord lower{cx, upper.y - 1, cz};
    const ChunkCoord west{cx - 1, lower.y, cz};
    const ChunkCoord east{cx + 1, lower.y, cz};
    const ChunkCoord north{cx, lower.y, cz - 1};
    const ChunkCoord newSlab{cx + 2, lower.y, cz};
    constexpr int x = int(cx) * 16 + 3, z = int(cz) * 16 + 5;
    const TilePos dry{x, top - 1, z};
    const TilePos pocket{x, 310, z};
    const ChunkCoord cavity{cx, unsigned(pocket.y / 16), cz};
    SurfaceSampler initial(world, assets);
    EQUAL(initial.waterAt(x, z).surfaceY, top, "initial sea surface");
    int shoreX = -1, shoreZ = -1;
    for (int dz = 0; dz < 64 && shoreX < 0; ++dz)
        for (int dx = 200; dx < 320 && shoreX < 0; ++dx)
            if (initial.height(dx, z + dz) == top - 2 &&
                initial.waterAt(dx, z + dz).body == sea) {
                shoreX = dx;
                shoreZ = z + dz;
            }
    CHECK(shoreX >= 0);
    EQUAL(initial.waterAt(shoreX, shoreZ).topFill, WaterSurface::RestingFill,
          "the shallows meet the same waterline as the deep sea");
    EQUAL(initial.waterAt(x, z).topFill, WaterSurface::RestingFill,
          "the deep sea retains a level surface away from the shoreline");

    const auto registerSlab = [&](ChunkManager& chunks, const World& w,
                                  ChunkCoord coord, ChunkBlob blob = {}) {
        const auto rx = coord.x / CHUNKS_PER_REGION;
        const auto rz = coord.z / CHUNKS_PER_REGION;
        chunks.registerChunk(coord, {rx * 8, 0, rz * 8},
                             &w.regions[rz * w.width + rx], std::move(blob));
    };
    const auto ready = [&](ChunkManager& chunks, ChunkCoord c) {
        for (int i = 0; i < 12 && !chunks.request(c); ++i) {
            chunks.update();
            CHECK(pool.wait_for(std::chrono::seconds(5)));
        }
        CHECK(chunks.isReady(c));
    };

    RegionData disk;
    const auto regionPath = region_file::path(slot.directory, {0, 2});
    FileIO::ensureDirectory(regionPath.parent_path());
    const auto saveChunks = [&](ChunkManager& chunks) {
        disk = region_file::merge(disk, chunks.snapshotRegion({0, 2}));
        FileIO::writeBytesAtomic(regionPath, region_file::encode(disk));
    };
    const auto detailedTop = [&](ChunkManager& chunks, ChunkCoord c, int wx,
                                 int wz) {
        const auto mesh = mesher.build(
            *chunks.getChunk(c), c,
            [&](int x, int y, int z) { return chunks.tileAt(x, y, z); });
        CHECK(!mesh.waterTops.empty());
        return int(c.y) * 16 + mesh.waterTops[(wz % 16) * 16 + wx % 16];
    };
    const auto lodTop = [&](const World& w, int level) {
        SurfaceSampler sampler(w, assets);
        const auto mesh = TerrainLod::build({16, 288, 2}, sampler,
                                            std::atomic_bool{false}, 4);
        CHECK(!mesh.water.vertices.empty());
        for (const auto& v : mesh.water.vertices)
            EQUAL(v.y,
                  level == top ? initial.waterAt(x, z).height() : float(level),
                  "coarse sea height");
    };
    {
        ChunkManager chunks(generator, pool, nullptr, world, &assets);
        for (auto c : {upper, lower, west, east, north, cavity})
            registerSlab(chunks, world, c);
        for (unsigned y = cavity.y + 1; y < lower.y; ++y)
            registerSlab(chunks, world, {cx, y, cz});
        registerSlab(chunks, world, {cx, 0, cz});
        for (auto c : {upper, lower, west, north, cavity}) ready(chunks, c);
        for (unsigned y = cavity.y + 1; y < lower.y; ++y)
            ready(chunks, {cx, y, cz});
        // A deliberate dry cell and an independent liquid in the sea band.
        WorldEditor editor(chunks, nullptr, assets.getStorage<Block>());
        TerrainEdits edits;
        TerrainEditTracker tracker(chunks, edits);
        tracker.watch(editor);
        CHECK(editor.removeBlock(pocket) == EditStatus::Applied);
        CHECK(editor.placeBlock(dry, 1) == EditStatus::Applied);
        CHECK(editor.removeBlock(dry) == EditStatus::Applied);
        chunks.withChunkLocked(upper, [&](Chunk& chunk) {
            auto& lava = chunk.tiles[z % 16][0][(x + 1) % 16];
            lava.liquid = LiquidType::Lava;
            lava.liquidLevel = 63;
            lava.waterOrigin = WaterOrigin::Independent;
        });
        tracker.update();
        SurfaceSampler edited(world, assets, nullptr, edits.snapshot());
        EQUAL(edited.waterAt(dry.x, dry.z).surfaceY, top - 1,
              "unloaded summary preserves the dry top cell");
        save_catalog::writeTerrainEdits(slot, *edits.snapshot());
        EQUAL(detailedTop(chunks, upper, x + 2, z),
              initial.waterAt(x, z).height(), "generated detailed water");
        saveChunks(chunks);
        chunks.unregister(west);
        CHECK(!chunks.isRegistered(west));
        const auto start = world.reservoirs->volume(sea);
        EQUAL(chunks.divertWater(sea, pocket, 200), 200, "atomic local credit");
        EQUAL(chunks.tileAt(pocket.x, pocket.y, pocket.z)->liquidLevel, 200,
              "local fill immediately visible");
        EQUAL(chunks.transferWater(sea, -(layer - 201),
                                   ReservoirExchange::Disposal),
              -(layer - 201), "sub-layer removal");
        CHECK(chunks.tileAt(x + 2, top - 1, z)->liquid == LiquidType::Water);
        const auto fractional = SurfaceSampler(world, assets).waterAt(x + 2, z);
        CHECK(fractional.height() < top && fractional.height() > top - 1);
        EQUAL(detailedTop(chunks, upper, x + 2, z), fractional.height(),
              "fractional top agrees in detail and the unloaded sampler");
        EQUAL(chunks.transferWater(sea, -1, ReservoirExchange::Disposal), -1,
              "cross first layer");
        CHECK(chunks.tileAt(x + 2, top - 1, z)->isAir());
        CHECK(!SurfaceSampler(world, assets).waterAt(shoreX, shoreZ).wet());
        EQUAL(initial.waterAt(shoreX, shoreZ).surfaceY, top,
              "captured snapshot keeps its original surface");
        EQUAL(detailedTop(chunks, lower, x + 2, z), float(top - 1),
              "detailed water at slab boundary");
        chunks.request(east);
        chunks.update();  // Dispatch the slab but leave publication pending.
        EQUAL(chunks.transferWater(sea, -layer, ReservoirExchange::Disposal),
              -layer, "cross second layer");
        ready(chunks, east);
        EQUAL(detailedTop(chunks, east, x + 16, z), float(top - 2),
              "in-flight generation publishes the current surface");
        EQUAL(detailedTop(chunks, lower, x + 2, z), float(top - 2),
              "ready slab reconciled");
        EQUAL(detailedTop(chunks, north, x + 2, z - 16), float(top - 2),
              "second ready shore column reconciled");
        EQUAL(world.reservoirs->volume(sea), start - 2 * layer,
              "volume ledger");
        EQUAL(world.reservoirs->exchanged(ReservoirExchange::Disposal),
              200 - 2 * layer, "external debit recorded once");
        CHECK(chunks.tileAt(x + 1, top - 1, z)->liquid == LiquidType::Lava);
        CHECK(!chunks.isRegistered(newSlab));
        size_t readyCount = 0;
        chunks.forEachReady([&](const ChunkCoord& c, Chunk&) {
            CHECK(c.x >= cx - 1 && c.x <= cx + 1);
            CHECK(c.z >= cz - 1 && c.z <= cz);
            ++readyCount;
        });
        EQUAL(readyCount, size_t(5 + lower.y - cavity.y - 1),
              "transfer does not stream any other slabs");
        SurfaceSampler lowered(world, assets, nullptr, edits.snapshot());
        EQUAL(lowered.waterAt(dry.x, dry.z).surfaceY, top - 2,
              "dry-cell cap follows the lowered reservoir");

        // Commit the new ledger while the region still holds its old snapshot.
        save_catalog::writeReservoirs(slot, *world.reservoirs);
        lodTop(world, top - 2);
    }

    auto reopened = save_catalog::readWorldMap(slot);
    addLedger(*reopened);
    save_catalog::readReservoirs(slot, *reopened->reservoirs);
    disk = region_file::decode(FileIO::readBytes(regionPath));
    ChunkManager chunks(generator, pool, nullptr, *reopened, &assets);
    for (auto c : {upper, lower, west, east, newSlab, cavity}) {
        const auto saved = disk.chunks.find(RegionData::localIndex(c));
        registerSlab(chunks, *reopened, c,
                     saved == disk.chunks.end() ? nullptr : saved->second);
        ready(chunks, c);
    }
    for (auto c : {west, east, newSlab})
        EQUAL(detailedTop(chunks, c, int(c.x) * 16, z), float(top - 2),
              "evicted and new slabs match after restart");
    EQUAL(chunks.tileAt(pocket.x, pocket.y, pocket.z)->liquidLevel, 200,
          "local credit restored alongside the debit");
    EQUAL(chunks.transferWater(sea, 2 * layer, ReservoirExchange::Input),
          2 * layer, "refill to baseline");
    CHECK(chunks.tileAt(dry.x, dry.y, dry.z)->isAir());
    CHECK(chunks.tileAt(x + 1, top - 1, z)->liquid == LiquidType::Lava);
    EQUAL(detailedTop(chunks, upper, x + 2, z), initial.waterAt(x, z).height(),
          "detailed top refills");
    const TerrainEdits savedEdits(save_catalog::readTerrainEdits(slot).columns);
    SurfaceSampler restoredQuery(*reopened, assets, nullptr,
                                 savedEdits.snapshot());
    EQUAL(restoredQuery.waterAt(dry.x, dry.z).surfaceY, top - 1,
          "saved dry-cell cap survives refill");
    EQUAL(SurfaceSampler(*reopened, assets).waterAt(shoreX, shoreZ).surfaceY,
          top, "unloaded shore refills");
    // Commit a region first. The older water ledger still controls reload.
    chunks.markModified(upper);
    chunks.markModified(lower);
    saveChunks(chunks);
    auto prior = save_catalog::readWorldMap(slot);
    addLedger(*prior);
    save_catalog::readReservoirs(slot, *prior->reservoirs);
    ChunkManager retried(generator, pool, nullptr, *prior, &assets);
    const auto newest = region_file::decode(FileIO::readBytes(regionPath));
    for (auto c : {upper, lower}) {
        registerSlab(retried, *prior, c,
                     newest.chunks.at(RegionData::localIndex(c)));
        ready(retried, c);
    }
    EQUAL(detailedTop(retried, lower, x + 2, z), float(top - 2),
          "restart after saving the region first uses the older ledger");
    CHECK(retried.tileAt(dry.x, dry.y, dry.z)->isAir());
    lodTop(*reopened, top);
}

TEST(hydrology_reservoir_river_budget) {
    auto world = riverLodScene(32);
    // Skipped paths retain their saved IDs, leaving gaps in the reach list.
    world.rivers.insert(world.rivers.begin(), world.rivers.size(),
                        RiverPolyline{});
    const auto generated =
        GeneratedHydrology::build(world, {}, true, true, true);
    const auto& reaches = generated->riverReaches();
    const auto main =
        std::find_if(reaches.begin(), reaches.end(), [](const auto& reach) {
            return reach.end == GeneratedHydrology::RiverEnd::Sea;
        });
    CHECK(main != reaches.end());
    CHECK(main->id > reaches.size());
    const auto sea = GeneratedHydrology::Sea;
    const auto rate = main->spring.unitsPerStep;
    CHECK(rate > 0);
    constexpr int top = WaterSurface::SeaBoundary;
    const auto budgetTest = [&](int area) {
        Reservoirs budget(generated);
        budget.define(sea, StorageCurve::constantArea(area, top - 20, top));
        const auto full = budget.volume(sea);
        CHECK(budget.setReachDelivery(main->id, 0));
        budget.advanceTo(WaterUnitsPerBlock);
        const auto held = budget.held(main->id);
        CHECK(held >= rate * WaterUnitsPerBlock);
        EQUAL(budget.volume(sea), full - held,
              "blocked deliveries stay upstream");
        EQUAL(budget.exchanged(ReservoirExchange::River), 0,
              "no delivery from dam");
        EQUAL(budget.exchanged(ReservoirExchange::Evaporation), -held,
              "background loss continues");

        Reservoirs restored(generated);
        restored.define(sea, StorageCurve::constantArea(area, top - 20, top));
        restored.restore(budget.encode());
        const auto lower = restored.snapshot()->level(sea, top);
        restored.advanceTo(restored.step());
        EQUAL(restored.held(main->id), held, "same step does not repeat input");
        CHECK(restored.setReachDelivery(main->id, 100));
        restored.advanceTo(WaterUnitsPerBlock + 1);
        EQUAL(restored.held(main->id), 0, "previous arrivals spill once");
        EQUAL(restored.volume(sea), full, "returning inflow refills sink");
        constexpr uint32_t alternate = 9000;
        restored.define(alternate, StorageCurve::constantArea(1, 10, 20));
        const auto capacity = restored.volume(alternate);
        EQUAL(restored.transfer(alternate, -capacity,
                                ReservoirExchange::Disposal),
              -capacity, "make room at alternate receiver");
        CHECK(restored.setReachDelivery(main->id, 100, alternate));
        restored.advanceTo(WaterUnitsPerBlock + 2);
        EQUAL(restored.volume(alternate), held / WaterUnitsPerBlock,
              "flow reaches its confirmed alternate receiver");
        EQUAL(restored.volume(sea), full - held / WaterUnitsPerBlock,
              "former sink still loses its background budget");
        return lower;
    };
    CHECK(budgetTest(1) < budgetTest(100));

    const auto lakes = basinWorld();
    const auto lakeHydrology = GeneratedHydrology::build(lakes);
    const auto id = lakeHydrology->candidateBody(First);
    const auto curve = lakeHydrology->storageCurve(id);
    const int level = lakeHydrology->lake(id).surfaceY;
    EQUAL(curve.levelAt(curve.capacity()), level,
          "surveyed storage fills to the spill");
    CHECK(curve.volumeAt(level) - curve.volumeAt(level - 1) >
          curve.volumeAt(level - 1) - curve.volumeAt(level - 2));
}

TEST(hydrology_dam_pool_spills_at_crest) {
    auto world = riverLodScene(32);
    const auto generated =
        GeneratedHydrology::build(world, {}, true, true, true);
    const auto& reaches = generated->riverReaches();
    const auto main =
        std::find_if(reaches.begin(), reaches.end(), [](const auto& reach) {
            return reach.end == GeneratedHydrology::RiverEnd::Sea;
        });
    CHECK(main != reaches.end());
    const auto sea = GeneratedHydrology::Sea;
    constexpr int top = WaterSurface::SeaBoundary;
    constexpr uint32_t pool = 9001;  // upstream pool behind the dam

    Reservoirs dam(generated);
    // The pool: one column at the crest height. Constant area is enough to
    // make the crest crossing exact. The sea gets the same constant-area
    // treatment as the river budget fixture so its accounting is exact.
    const auto curve = StorageCurve::constantArea(1, top - 20, top - 4);
    std::vector<Vec2i> footprint{{main->spring.tile}};
    CHECK(dam.definePool(pool, curve, footprint));
    dam.define(sea, StorageCurve::constantArea(100, top - 20, top));
    // The dam closes the generated route; the spill crosses the crest into
    // the sea once the pool tops out.
    CHECK(dam.setReachDelivery(main->id, 0));
    // The crest spills into the sea; the pool behind the dam fills first.
    CHECK(dam.setSpillRoute(main->id, pool, sea, top - 4, 100));
    const auto crest = dam.spillHeight(main->id);
    CHECK(crest.has_value());
    EQUAL(*crest, top - 4, "spill stands at the dam crest");

    dam.advanceTo(WaterUnitsPerBlock);
    // One step's delivery fills the pool toward the crest; the sea is
    // untouched until the pool tops out.
    EQUAL(dam.exchanged(ReservoirExchange::River), 0,
          "nothing crosses while the pool fills");
    CHECK(dam.snapshot()->pools.at(pool).level >= 0);

    dam.advanceTo(2 * WaterUnitsPerBlock);
    // The pool tops the crest and the surplus crosses at the spill rate.
    const auto after = dam.snapshot()->pools.at(pool).level;
    CHECK(after >= 0);
    CHECK(dam.exchanged(ReservoirExchange::River) > 0);
    // The pool level never exceeds the crest while the spill is closed.
    CHECK(dam.snapshot()->pools.at(pool).level <= top - 4);

    // Reopening the route drains the held volume downstream once.
    CHECK(dam.setReachDelivery(main->id, 100));
    dam.advanceTo(3 * WaterUnitsPerBlock);
    EQUAL(dam.held(main->id), 0, "reopening drains the held delivery");
}

TEST(hydrology_portal_drains_pocket_and_refills) {
    const auto world = basinWorld();
    const auto hydrology = GeneratedHydrology::build(world);
    Reservoirs water(hydrology);
    const auto id = hydrology->candidateBody(First);
    // A low receiving body standing below the pocket's column, opened by
    // draining it so the pocket has somewhere to go (a body without a
    // store entry stands at its generated baseline: full).
    water.define(id, StorageCurve::constantArea(2, 400, 406));
    water.transfer(id, -water.volume(id), ReservoirExchange::Disposal);
    EQUAL(water.volume(id), 0, "the receiver starts empty");

    // An enclosed pocket cell one tile above the receiver's floor, so a
    // single band of stored water can top its column for the refill case.
    const TilePos pocket{center(First).x + 2, 401, center(First).y};
    water.creditLocal(pocket, 255, ReservoirExchange::Input);
    CHECK(water.setPortal(pocket, id));
    EQUAL(int(water.snapshot()->cells.at(pocket)), 255,
          "the pocket starts full");

    // The pocket drains through the ledger: each reconcile moves one unit,
    // so repeated small transfers retain their volume exactly. The pocket's
    // volume lands in the reservoir in the same operation.
    for (int i = 0; i < 255; ++i) water.reconcile();
    CHECK(!water.snapshot()->cells.contains(pocket));
    CHECK(water.snapshot()->portals.contains(pocket));
    EQUAL(water.volume(id), WaterUnitsPerBlock,
          "drained volume arrives in the reservoir");

    // Topping the body past the pocket's column reverses the exchange: the
    // pocket refills from the reservoir. One band here holds 510 units, so
    // after a full band the surface stands above the pocket's tile at 401.
    water.transfer(id, 2 * WaterUnitsPerBlock, ReservoirExchange::Input);
    water.reconcile();
    CHECK(water.snapshot()->cells.contains(pocket));
    // Conservation: the ledger's volume moved between cell and body. The
    // refill took 255 from the body into the cell, leaving the input that
    // topped the body (765 total: 255 drained + 510 added).
    EQUAL(water.volume(id) + water.snapshot()->cells.at(pocket),
          3 * WaterUnitsPerBlock, "portal exchange conserves volume");
}

TEST(hydrology_runtime_state_round_trips) {
    const auto world = basinWorld();
    const auto hydrology = GeneratedHydrology::build(world);
    const auto id = hydrology->candidateBody(First);
    Reservoirs water(hydrology);
    water.define(id, StorageCurve::constantArea(2, 400, 406));

    // A portal survives the save: the pocket connection is runtime state.
    const TilePos pocket{center(First).x + 2, 401, center(First).y};
    CHECK(water.setPortal(pocket, id));
    Reservoirs reloaded(hydrology);
    reloaded.restore(water.encode());
    CHECK(reloaded.snapshot()->portals.contains(pocket));

    // An empty ledger keeps restoring under v1 semantics (no new blocks).
    Reservoirs plain(hydrology);
    plain.define(id, StorageCurve::constantArea(2, 400, 406));
    const auto bare = plain.encode();
    Reservoirs bareRestored(hydrology);
    bareRestored.restore(bare);
    CHECK(!bareRestored.snapshot()->portals.contains(pocket));
}

TEST(hydrology_outlet_keys_to_rock_site) {
    auto world = riverLodScene(32);
    const auto generated =
        GeneratedHydrology::build(world, {}, true, true, true);
    Reservoirs water(generated);
    const auto& reach = generated->riverReaches().front();
    const auto tile = reach.spring.tile;
    const int rockY = reach.spring.rockY;

    const TilePos face{tile.x, rockY + 1, tile.y};
    const auto first =
        water.registerOutlet(reach.id, tile, rockY, face, WaterUnitsPerBlock);
    CHECK(first);
    // The same rock through another face or after a reload adopts the key:
    // the flow follows the newest exposed face, never a second source.
    const TilePos otherFace{tile.x + 1, rockY + 1, tile.y};
    EQUAL(water.registerOutlet(reach.id, tile, rockY, otherFace,
                               WaterUnitsPerBlock),
          first, "one rock, one outlet");
    EQUAL(water.outletRate(first), WaterUnitsPerBlock, "open outlet feeds");
    CHECK(water.closeAtRock(tile.x, tile.y, rockY));
    EQUAL(water.outletRate(first), 0, "a sealed rock stops the flow");
    // Reopening cannot duplicate: the registry returns the same outlet.
    EQUAL(water.registerOutlet(reach.id, tile, rockY, face, WaterUnitsPerBlock),
          first, "reopening reuses the key");
    // Round trip: outlets survive the save.
    Reservoirs restored(generated);
    restored.restore(water.encode());
    EQUAL(restored.outletRate(first), WaterUnitsPerBlock,
          "the outlet survives the save");
}

TEST(hydrology_local_flow_conserves_and_freezes_unknown_boundary) {
    Reservoirs water(nullptr);
    const TilePos source{15, 11, 0};
    EQUAL(water.creditLocal(source, 255, ReservoirExchange::Input), 255,
          "one full cell is credited");
    const auto access = [](TilePos p) {
        if (p.y == 10 && p.x == 15) return Reservoirs::CellAccess::Unknown;
        if (p.y == 11 && p.z == 0 && (p.x == 15 || p.x == 16))
            return Reservoirs::CellAccess::Open;
        return Reservoirs::CellAccess::Blocked;
    };
    const auto before = water.snapshot();
    water.flow(1, access);
    EQUAL(before->cells.at(source), 255,
          "a mesh worker keeps its captured fill");
    CHECK(!before->cells.intersects(16, 0, 17, 1));
    CHECK(water.snapshot()->cells.intersects(16, 0, 17, 1));
    auto state = water.snapshot();
    EQUAL(int(state->cells.at(source)), 223, "sideways transfer is capped");
    EQUAL(int(state->cells.at(TilePos{16, 11, 0})), 32,
          "neighbor receives exactly the debit");
    EQUAL(state->localTop(15, 0), 12, "source column remains wet");
    EQUAL(state->localTop(16, 0), 12, "recipient column becomes wet");
    const auto saved = water.encode();
    Reservoirs reloaded(nullptr);
    reloaded.restore(saved);
    state = reloaded.snapshot();
    EQUAL(state->cells.at(source) + state->cells.at(TilePos{16, 11, 0}), 255,
          "reload preserves exact local volume");
    EQUAL(reloaded.exchanged(ReservoirExchange::Input), 255,
          "flow does not create a second input");
    const auto blocked = [](TilePos p) {
        return p.y == 11 && p.x == 15 && p.z == 0
                   ? Reservoirs::CellAccess::Open
                   : Reservoirs::CellAccess::Unknown;
    };
    reloaded.flow(2, blocked);
    EQUAL(int(reloaded.snapshot()->cells.at(source)), 223,
          "unknown boundaries hold their volume");
}

TEST(hydrology_still_local_pool_wakes_on_excavation) {
    Reservoirs water(nullptr);
    TilePos source{12, 10, 12}, dest{12, 9, 12};
    bool dug = false;
    const auto terrain = [&](TilePos p) {
        return p == source || (dug && p == dest)
                   ? Reservoirs::CellAccess::Open
                   : Reservoirs::CellAccess::Blocked;
    };
    water.creditLocal(source, 100, ReservoirExchange::Input);
    water.flow(1, terrain);
    EQUAL(water.flow(512, terrain), 0u, "resting pool consumes no visits");
    dug = true;
    water.wakeLocalBox(dest, source, 32);
    water.flow(1, terrain, 32);
    EQUAL(water.snapshot()->cells.at(dest), 100,
          "excavation wakes resting water");
}

TEST(hydrology_draining_lake_mesh_heights) {
    auto world = basinWorld();
    auto hydro = GeneratedHydrology::build(world, {}, false);
    const auto lake = hydro->candidateBody(First);
    world.hydrology = hydro;
    world.reservoirs = std::make_shared<Reservoirs>(hydro);
    WaterEditFixture f(world);
    SurfaceSampler sampler(world, f.assets);
    const auto site = center(First);
    const auto original = sampler.waterAt(site.x, site.y);
    const ChunkCoord coord{unsigned(site.x / 16),
                           unsigned(original.topTile() / 16),
                           unsigned(site.y / 16)};
    f.load({site.x, original.topTile(), site.y});
    f.load({site.x, original.topTile() + 1, site.y});
    const auto detail = ChunkMesher(f.assets).build(
        *f.chunks.getChunk(coord), coord,
        [&](int x, int y, int z) { return f.chunks.tileAt(x, y, z); }, {}, {},
        [&](int x, int z) { return hydro->sampleColumn(x, z); });
    const auto lod = TerrainLod::build({site.x, site.y, 1}, sampler,
                                       std::atomic_bool{false}, 4);
    CHECK(!detail.water.vertices.empty() && !lod.water.vertices.empty());
    const auto curve = hydro->storageCurve(lake);
    const auto band = curve.capacity() - curve.volumeAt(original.topTile());
    world.reservoirs->transfer(lake, -band / 2, ReservoirExchange::Disposal);
    sampler.setReservoirs(world.reservoirs->snapshot());
    const auto current = sampler.waterAt(site.x, site.y);
    CHECK(current.height() < original.height());
    for (auto mesh : {detail.lakeSurface, lod.lakeSurface}) {
        EQUAL(mesh.body, lake, "lake mesh owner");
        EQUAL(mesh.height + mesh.offset(current), current.height(),
              "pending upload follows current waterline");
    }
}

TEST(hydrology_finite_lake_and_coastal_pool) {
    auto world = basinWorld();
    auto hydro = GeneratedHydrology::build(world, {}, false);
    Reservoirs water(hydro);
    const auto lake = hydro->candidateBody(First);
    water.transfer(lake, -1000, ReservoirExchange::Disposal);
    const auto drained = water.volume(lake);
    water.advanceTo(10);
    EQUAL(water.volume(lake), drained, "isolated basin stays drawn down");
    EQUAL(water.exchanged(ReservoirExchange::Input), 0, "no implicit input");
    const TilePos gate{2, 380, 3};
    Reservoirs::BreachSurvey bowl{385, {{{2, 3}, 375, 375}}};
    CHECK(water.connectValley(
        GeneratedHydrology::Sea, gate, {1, 380, 3}, bowl,
        {{2, 375, 3}, {2, 376, 3}, {2, 377, 3}, {2, 378, 3}, {2, 379, 3}}));
    const auto pool = water.snapshot()->pools.begin()->first;
    const auto ocean = water.volume(GeneratedHydrology::Sea);
    const auto input = water.exchanged(ReservoirExchange::Input);
    water.advanceTo(13);
    const auto sheet =
        water.snapshot()->streams.at(ReservoirSnapshot::columnKey(2, 3));
    EQUAL(sheet.bottom, 375, "fall reaches its landing");
    EQUAL(sheet.top, 380, "fall starts at the lip");
    EQUAL(water.volume(pool), 3 * WaterUnitsPerBlock,
          "three seconds of incoming seawater");
    EQUAL(water.volume(GeneratedHydrology::Sea), ocean,
          "sea level is a boundary condition");
    EQUAL(water.exchanged(ReservoirExchange::Input) - input,
          3 * WaterUnitsPerBlock, "the delivered seawater is a boundary input");
    Reservoirs restored(hydro);
    restored.restore(water.encode());
    restored.blockChannelCell(gate);
    restored.advanceTo(12000);
    CHECK(restored.snapshot()->streams.empty());
    EQUAL(restored.volume(pool), water.volume(pool),
          "plug traps pool after reload");
}

TEST(hydrology_valley_spills_to_river_until_plugged) {
    auto world = riverLodScene(32);
    auto hydro = GeneratedHydrology::build(world, {}, true, false, true);
    const auto reach = hydro->riverReaches().front().id;
    Reservoirs water(hydro), restored(hydro);
    constexpr uint32_t source = 42;
    for (auto* ledger : {&water, &restored})
        ledger->define(source, StorageCurve::constantArea(20, 380, 390));
    const TilePos gate{5, 383, 5}, crest{7, 382, 5};
    Reservoirs::BreachSurvey bowl{382, {{{6, 5}, 380, 380}}};
    CHECK(water.connectValley(
        source, gate, {4, 383, 5}, bowl, {{6, 380, 5}},
        {{0, reach, 375}, {{8, 374, 5}, crest, {6, 380, 5}}}));
    const auto pool = water.snapshot()->pools.begin()->first;
    const auto initial = water.volume(source);
    Reservoirs baseline(hydro);
    for (auto* ledger : {&baseline, &water}) {
        CHECK(ledger->setReachDelivery(reach, 0));
        ledger->advanceTo(5);
    }
    EQUAL(water.held(reach) - baseline.held(reach), 3 * WaterUnitsPerBlock,
          "river receives exactly the surplus");
    EQUAL(water.volume(pool), 2 * WaterUnitsPerBlock, "pond fills to its rim");
    EQUAL(initial - water.volume(source), 5 * WaterUnitsPerBlock,
          "surplus continues through the pond");
    CHECK(
        water.snapshot()->streams.contains(ReservoirSnapshot::columnKey(7, 5)));
    restored.restore(water.encode());
    restored.advanceTo(6);
    EQUAL(initial - restored.volume(source), 6 * WaterUnitsPerBlock,
          "overflow survives reload");
    restored.blockChannelCell(crest);
    restored.advanceTo(120);
    EQUAL(initial - restored.volume(source), 6 * WaterUnitsPerBlock,
          "a plugged outlet stops transfer into the full pond");
    CHECK(restored.snapshot()->streams.empty());
}

TEST(hydrology_exposed_film_dries_after_supply_stops) {
    Reservoirs water(nullptr);
    const TilePos p{4, 10, 4};
    auto access = [&](TilePos q) {
        return q.x == p.x && q.z == p.z && q.y >= p.y
                   ? Reservoirs::CellAccess::Open
                   : Reservoirs::CellAccess::Blocked;
    };
    water.creditLocal(p, 8, ReservoirExchange::Input);
    water.flow(1, access);
    water.advanceTo(290);
    water.creditLocal(p, 2, ReservoirExchange::Input);
    water.flow(1, access);
    water.advanceTo(301);
    water.flow(1, access);
    EQUAL(water.snapshot()->cells.at(p), 10, "freshly fed film remains");
    water.advanceTo(590);
    water.flow(1, access);
    CHECK(water.snapshot()->cells.empty());
    EQUAL(water.exchanged(ReservoirExchange::Evaporation), -10,
          "film loss recorded once");
}

TEST(hydrology_local_flow_falls_across_slab_and_wrap) {
    constexpr int period = 2 * Chunk::SIZE_X;
    constexpr int slabY = Chunk::SIZE_Y;
    const TilePos source{period - 1, slabY, 2};
    const TilePos landing{source.x, slabY - 1, source.z};
    for (const auto& topology : {SurfaceTopology::forTorus({period, period}),
                                 SurfaceTopology::forSphere(period)}) {
        const auto image = topology.canonicalTile(period, landing.z, landing.y);
        const auto receiver = image.canonical;
        const auto expectedTurn = topology.isSphere() ? SurfaceTurn::Rotate180
                                                      : SurfaceTurn::Identity;
        CHECK(image.turn == expectedTurn);

        Reservoirs water(nullptr);
        water.setTopology(topology);
        EQUAL(water.creditLocal(source, 255, ReservoirExchange::Input), 255,
              "source is full");
        const auto access = [&](TilePos p) {
            if (p == source || p == landing || p == receiver)
                return Reservoirs::CellAccess::Open;
            return Reservoirs::CellAccess::Blocked;
        };
        EQUAL(water.flow(1, access, period), 1u, "one source visit");
        const auto state = water.snapshot();
        CHECK(!state->cells.contains(source));
        EQUAL(int(state->cells.at(landing)), 255,
              "the vertical transfer crosses the slab boundary");
        EQUAL(state->localTop(landing.x, landing.z), slabY,
              "the new surface follows the lower slab");
        EQUAL(water.flow(1, access, period), 1u, "one landing visit");
        const auto after = water.snapshot();
        CHECK(after->cells.fill(receiver) > 0);
        EQUAL(int(after->cells.fill(landing)) + after->cells.fill(receiver),
              255, "the transfer conserves the cell across the seam");
    }
}

TEST(hydrology_partial_cell_local_flow_uses_geometry_capacity) {
    Reservoirs water(nullptr);
    const TilePos source{4, 20, 4};
    const TilePos slab{5, 20, 4};
    std::map<TilePos, fluid::Profile, TilePosLess> profiles;
    profiles.emplace(slab, partialLayer());
    water.setProfileQuery([&](TilePos p) -> std::optional<fluid::Profile> {
        const auto it = profiles.find(p);
        return it == profiles.end() ? std::nullopt
                                    : std::optional<fluid::Profile>(it->second);
    });
    const auto access = [&](TilePos p) {
        return p == source || p == slab ? Reservoirs::CellAccess::Open
                                        : Reservoirs::CellAccess::Blocked;
    };
    EQUAL(water.creditLocal(source, 255, ReservoirExchange::Input), 255,
          "the uniform source accepts a full block");
    for (int i = 0; i < 8; ++i) water.flow(1, access);
    const auto state = water.snapshot();
    // Volume units are absolute: the two cells conserve the original block,
    // and the slab cell tops out at its own free capacity.
    CHECK(state->cells.contains(source));
    CHECK(state->cells.contains(slab));
    EQUAL(int(state->cells.at(source)) + state->cells.at(slab), 255,
          "partial-cell flow conserves volume");
    CHECK(state->cells.at(slab) <= 128);
    const auto level = profiles.at(slab).levelForUnits(state->cells.at(slab));
    CHECK(near(level, state->cells.at(source) / 255.f, .03f));
    // A fresh credit is capped by the free half-cell capacity.
    EQUAL(water.creditLocal(slab, 255, ReservoirExchange::Input),
          int(128 - state->cells.at(slab)),
          "a partial cell stops at its free volume");
}

TEST(hydrology_partial_cell_closed_face_blocks_local_flow) {
    for (const int side : {-1, 1}) {
        Reservoirs water(nullptr);
        const TilePos source{4, 20, 4};
        const TilePos wall{4, 20, 4 + side};
        const auto profile = partialProfile(
            TileShape::make(TileShapeProfile::Wall25, TileFacing::PosZ));
        water.setProfileQuery([&](TilePos p) -> std::optional<fluid::Profile> {
            return p == wall ? std::optional<fluid::Profile>(profile)
                             : std::nullopt;
        });
        const auto access = [&](TilePos p) {
            return p == source || p == wall ? Reservoirs::CellAccess::Open
                                            : Reservoirs::CellAccess::Blocked;
        };
        EQUAL(water.creditLocal(source, 255, ReservoirExchange::Input), 255,
              "the uniform source accepts a full block");
        for (int i = 0; i < 8; ++i) water.flow(1, access);
        const auto state = water.snapshot();
        if (side < 0) {
            // The source is on the wall's closed +Z face.
            EQUAL(int(state->cells.at(source)), 255,
                  "a fully closed shared face holds the source");
            CHECK(!state->cells.contains(wall));
        } else {
            // The source is on the open -Z face; water enters the gap.
            CHECK(state->cells.contains(wall));
            EQUAL(int(state->cells.at(source)) + state->cells.at(wall), 255,
                  "the side gap conserves volume");
        }
    }
}

TEST(hydrology_partial_cell_sealed_upper_pocket_stays_dry) {
    Reservoirs water(nullptr);
    const TilePos source{4, 20, 4};
    const TilePos cavity{5, 20, 4};
    const auto profile =
        partialLayer(Vec3{0, .5f, 0}, tile_geometry::LayerThickness::Cm25);
    water.setProfileQuery([&](TilePos p) -> std::optional<fluid::Profile> {
        return p == cavity ? std::optional<fluid::Profile>(profile)
                           : std::nullopt;
    });
    const auto access = [&](TilePos p) {
        return p == source || p == cavity ? Reservoirs::CellAccess::Open
                                          : Reservoirs::CellAccess::Blocked;
    };
    EQUAL(water.creditLocal(source, 255, ReservoirExchange::Input), 255,
          "the uniform source accepts a full block");
    for (int i = 0; i < 8; ++i) water.flow(1, access);
    const auto state = water.snapshot();
    CHECK(state->cells.contains(cavity));
    CHECK(state->cells.at(cavity) <= 127);
    const auto level = profile.levelForUnits(state->cells.at(cavity));
    CHECK(level <= profile.ceiling + .001f);
    CHECK(near(profile.volumeAt(1.f), profile.capacity));
}

TEST(hydrology_partial_cell_projection_uses_geometry) {
    auto world = basinWorld();
    world.hydrology = GeneratedHydrology::build(world, {}, false);
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
    WaterEditFixture f(world);
    const auto site = center(0);
    const TilePos slab{site.x, 520, site.y};
    f.load(slab);
    const auto shape = TileShape::make(TileShapeProfile::Slab);
    CHECK(f.editor.placeBlock(slab, 1, shape) == EditStatus::Applied);
    // A local credit fills the free half above the slab. The voxel surface
    // follows the geometry, not a whole-cell fraction.
    EQUAL(world.reservoirs->creditLocal(slab, 32, ReservoirExchange::Input), 32,
          "the slab cell accepts a partial credit");
    const auto* tile = f.chunks.tileAt(slab.x, slab.y, slab.z);
    CHECK(tile);
    CHECK(tile->liquid == LiquidType::Water);
    CHECK(tile->waterOrigin == WaterOrigin::Local);
    CHECK(near(tile->liquidLevel / 255.f, .626f, .02f));

    // A whole cube owns its cell and accepts no local water.
    const TilePos cube{site.x + 1, 520, site.y};
    f.load(cube);
    CHECK(f.editor.placeBlock(cube, 1) == EditStatus::Applied);
    EQUAL(world.reservoirs->creditLocal(cube, 100, ReservoirExchange::Input), 0,
          "a full cube is a fluid barrier");
    const auto* dry = f.chunks.tileAt(cube.x, cube.y, cube.z);
    CHECK(dry && dry->liquid == LiquidType::None);
}

TEST(hydrology_water_phase_freeze_thaw_balance) {
    Reservoirs water(nullptr);
    constexpr uint32_t lake = 42;
    water.define(lake, StorageCurve::constantArea(1, 400, 410));
    const auto capacity = water.volume(lake);
    EQUAL(capacity, WaterUnitsPerBlock * 10, "one square metre, ten blocks");

    EQUAL(water.freeze(lake, 1000, 4.5), 1000, "freeze debits the body");
    EQUAL(water.volume(lake), capacity - 1000, "liquid debit");
    EQUAL(water.frozen(lake), 1000, "frozen credit");
    EQUAL(water.liquidTotal() + water.frozenTotal(), capacity,
          "freeze conserves water equivalent");

    EQUAL(water.thaw(lake, 400, 5.0), 400, "thaw credits the body");
    EQUAL(water.volume(lake), capacity - 600, "liquid restored");
    EQUAL(water.frozen(lake), 600, "frozen remainder");
    const auto* state = water.snapshot()->phase(PhaseKey{lake});
    CHECK(state);
    EQUAL(state->appliedDay, 5.0, "last phase application is dated");

    const TilePos cell{8, 10, 8};
    EQUAL(water.creditLocal(cell, 200, ReservoirExchange::Input), 200,
          "local credit");
    EQUAL(water.freezeLocal(cell, 120, 5.1), 120, "local freeze");
    EQUAL(water.snapshot()->cells.fill(cell), 80, "local liquid debit");
    EQUAL(water.frozenLocal(cell), 120, "local frozen credit");
    EQUAL(water.thawLocal(cell, 50, 5.2), 50, "local thaw");
    EQUAL(water.snapshot()->cells.fill(cell), 130, "local liquid restored");
    EQUAL(water.frozenLocal(cell), 70, "local frozen remainder");

    // A legacy independent tile is adopted before conversion; adoption is
    // not counted as a new external input.
    const TilePos legacy{9, 10, 8};
    EQUAL(water.adoptLocal(legacy, 90), 90, "legacy water adopts one owner");
    EQUAL(water.exchanged(ReservoirExchange::Input), 200,
          "adoption does not invent input");
    EQUAL(water.freezeLocal(legacy, 90, 5.3), 90, "adopted water freezes");
    EQUAL(water.frozenLocal(legacy), 90, "adopted ice is owned");

    CHECK(water.clearLocal(cell));
    EQUAL(water.snapshot()->cells.fill(cell), 0, "excavated cell is empty");
    EQUAL(water.removedIce(), 70, "excavated ice is booked separately");
    EQUAL(water.frozenTotal(), 690, "body and adopted ice survive excavation");
    EQUAL(water.exchanged(ReservoirExchange::Disposal), -130,
          "excavated liquid is accounted as disposal");

    // initial capacity + the one local input = liquid + ice + removed ice
    // + accounted outflow.
    EQUAL(water.liquidTotal() + water.frozenTotal() + water.removedIce() -
              water.exchanged(ReservoirExchange::Disposal),
          capacity + water.exchanged(ReservoirExchange::Input) + 90,
          "closed phase audit balances");
}

TEST(hydrology_water_input_once_and_remainder) {
    Reservoirs water(nullptr);
    constexpr uint32_t lake = 7;
    water.define(lake, StorageCurve::constantArea(4, 400, 410));
    EQUAL(water.transfer(lake, -1000, ReservoirExchange::Disposal), -1000,
          "leave room for the incoming weather");
    const auto before = water.volume(lake);
    const TilePos cell{16, 400, 16};

    // 5,000,000 bulk snow cm3 is exactly 1,000,000 liquid cm3 and 255
    // water units, so the first conversion has no remainder.
    EQUAL(water.addMeltwater(cell, lake, 0, 5'000'000, 32), 255,
          "bulk meltwater credits whole units");
    EQUAL(water.volume(lake), before + 255, "body receives the melt");
    EQUAL(water.inputRemainder(), 0, "exact conversion has no remainder");
    EQUAL(water.addMeltwater(cell, lake, 0, 5'000'000, 32), 0,
          "the same weather interval is applied once");
    EQUAL(water.volume(lake), before + 255, "a replay adds nothing");

    // A sub-unit melt carries its exact remainder instead of rounding away.
    EQUAL(water.addMeltwater(cell, lake, 0, 1'000, 33), 0,
          "a sub-unit melt is held");
    EQUAL(water.inputRemainder(), 255'000, "fractional volume is retained");
    EQUAL(water.addRain(cell, lake, 0, 1'000'000, 34), 255,
          "one million liquid cm3 is 255 units");
    EQUAL(water.volume(lake), before + 510, "rain is credited");
    EQUAL(water.freeze(lake, 100, 40), 100, "freeze before the unloaded save");

    Reservoirs restored(nullptr);
    restored.define(lake, StorageCurve::constantArea(4, 400, 410));
    restored.restore(water.encode());
    EQUAL(restored.volume(lake), water.volume(lake), "liquid survives reload");
    EQUAL(restored.frozen(lake), 100,
          "frozen phase survives an unloaded regional reload");
    EQUAL(restored.inputRemainder(), water.inputRemainder(),
          "the conversion remainder survives reload");
    EQUAL(restored.addMeltwater(cell, lake, 0, 5'000'000, 32), 0,
          "a saved cursor rejects a replayed input");
    EQUAL(restored.addRain(cell, lake, 0, 1'000'000, 34), 0,
          "the rain cursor also survives reload");
    EQUAL(restored.volume(lake), water.volume(lake),
          "remote catch-up cannot apply a transfer twice");

    // Progress is part of the phase record and survives the snapshot.
    restored.setPhaseProgress(PhaseKey{lake}, -750, 12.0);
    Reservoirs reloaded(nullptr);
    reloaded.define(lake, StorageCurve::constantArea(4, 400, 410));
    reloaded.restore(restored.encode());
    const auto* state = reloaded.snapshot()->phase(PhaseKey{lake});
    CHECK(state);
    EQUAL(state->progress, -750, "phase progress survives reload");
    EQUAL(state->appliedDay, 12.0, "phase date survives reload");
}

TEST(hydrology_water_input_full_destination_and_two_receivers) {
    Reservoirs water(nullptr);
    constexpr uint32_t small = 11, other = 12;
    water.define(small, StorageCurve::constantArea(1, 400, 401));
    water.define(other, StorageCurve::constantArea(2, 400, 401));
    EQUAL(water.transfer(small, -200, ReservoirExchange::Disposal), -200,
          "leave one fifth of a block of freeboard");
    const TilePos source{4, 400, 4};
    const auto result = water.addRain(source, small, 0, 2'000'000, 60);
    EQUAL(result, WaterUnitsPerBlock - 55, "only the freeboard is accepted");
    EQUAL(water.volume(small), WaterUnitsPerBlock, "the destination is full");
    EQUAL(water.pendingTransfers(), 510 - (WaterUnitsPerBlock - 55),
          "the surplus is a pending transfer, not lost");

    // One source column can feed two receivers in the same dated interval;
    // each receiver has its own once-only cursor.
    EQUAL(water.transfer(other, -200, ReservoirExchange::Disposal), -200,
          "make room in the second receiver");
    const auto first = water.addRain(source, other, 0, 500'000, 61);
    const auto second = water.addRain(source, other, 0, 500'000, 61);
    CHECK(first > 0);
    EQUAL(second, 0, "the second receiver's repeat is ignored");
    EQUAL(water.addRain(source, small, 0, 500'000, 60), 0,
          "the earlier interval on the first receiver is also ignored");

    // A changed head: ice thawed into a body that was refilled to its old
    // top no longer fits and becomes accounted outflow.
    EQUAL(water.freeze(small, 100, 61), 100, "freeze some of the body");
    EQUAL(water.volume(small), WaterUnitsPerBlock - 100, "liquid is debited");
    EQUAL(water.transfer(small, 100, ReservoirExchange::Input), 100,
          "refill the freed volume");
    EQUAL(water.volume(small), WaterUnitsPerBlock, "the body is full again");
    EQUAL(water.thaw(small, 255, 62), 100, "all ice melts");
    EQUAL(water.volume(small), WaterUnitsPerBlock, "a full body cannot refill");
    EQUAL(water.exchanged(ReservoirExchange::Disposal), -200 - 200 - 100,
          "thaw overflow joins the accounted outflow");

    Reservoirs restored(nullptr);
    restored.define(small, StorageCurve::constantArea(1, 400, 401));
    restored.define(other, StorageCurve::constantArea(2, 400, 401));
    restored.restore(water.encode());
    EQUAL(restored.volume(small), water.volume(small), "small body reloads");
    EQUAL(restored.volume(other), water.volume(other), "other body reloads");
    EQUAL(restored.pendingTransfers(), water.pendingTransfers(),
          "pending transfer reloads");
    EQUAL(restored.exchanged(ReservoirExchange::Disposal),
          water.exchanged(ReservoirExchange::Disposal),
          "accounted outflow reloads");
}

TEST(hydrology_water_input_reaches_a_river_reach) {
    const auto world = basinWorld();
    const auto hydrology = GeneratedHydrology::build(world);
    Reservoirs water(hydrology);
    CHECK(!hydrology->riverReaches().empty());
    const auto reach = hydrology->riverReaches().front().id;
    EQUAL(water.addRain({0, 500, 0}, 0, reach, 1'000'000, 5), 255,
          "a reach accepts the dated water input");
    CHECK(water.pendingTransfers() >= 255);
    EQUAL(water.addRain({0, 500, 0}, 0, reach, 1'000'000, 5), 0,
          "the reach cursor is once-only");
}

TEST(hydrology_local_flow_prefers_nearest_drop) {
    Reservoirs water(nullptr);
    using Access = Reservoirs::CellAccess;
    const TilePos source{8, 10, 8};
    const TilePos towardDrop{7, 10, 8};
    EQUAL(water.creditLocal(source, 255, ReservoirExchange::Input), 255,
          "start with one cell of water");
    const auto terrain = [](TilePos p) {
        if (p.y == 10 || p == TilePos{6, 9, 8} || p == TilePos{11, 9, 8})
            return Access::Open;
        return Access::Blocked;
    };
    water.flow(1, terrain);
    const auto result = water.snapshot();
    CHECK(result->cells.contains(towardDrop));
    EQUAL(result->cells.size(), 2u, "only one outgoing face is fed");
    EQUAL(int(result->cells.at(source)) + result->cells.at(towardDrop), 255,
          "preferring a drop preserves volume");
}

TEST(hydrology_local_flow_settles_saved_suspended_water) {
    Reservoirs water(nullptr), restored(nullptr);
    const TilePos suspended{8, 48, 8}, landing{8, 12, 8};
    EQUAL(water.creditLocal(suspended, 1, ReservoirExchange::Input), 1,
          "even the smallest old water credit must fall");
    restored.restore(water.encode());
    using Access = Reservoirs::CellAccess;
    const auto shaft = [](TilePos p) {
        return p.x == 8 && p.z == 8 && p.y >= 12 && p.y <= 48 ? Access::Open
                                                              : Access::Blocked;
    };
    restored.flow(1, shaft);
    CHECK(!restored.snapshot()->cells.contains(suspended));
    EQUAL(restored.snapshot()->cells.at(landing), 1,
          "the credit settles across multiple slabs in one sweep");
}

TEST(hydrology_editor_certifies_dry_downspout) {
    auto world = riverLodScene(32);
    world.hydrology = GeneratedHydrology::build(world, {}, true, true, true);
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
    auto& water = *world.reservoirs;
    WaterEditFixture f(world);
    const Vec2i site{30 * Side + Side / 2, Side / 2};
    const auto [ground, lake] = world.hydrology->sampleColumn(site.x, site.y);
    CHECK(lake.body == GeneratedHydrology::Sea);
    water.define(lake.body,
                 StorageCurve::constantArea(500, ground, lake.surfaceY));
    const TilePos mouth{site.x, ground, site.y};
    const TilePos bottom{site.x, ground - 5, site.y};
    const TilePos receiver{site.x + 1, bottom.y, site.y};
    const auto dig = [&](TilePos p) {
        f.load(p);
        CHECK(f.editor.removeBlock(p) == EditStatus::Applied);
    };
    f.load({mouth.x, mouth.y + 1, mouth.z});
    dig(receiver);
    for (int y = bottom.y; y <= mouth.y; ++y) dig({mouth.x, y, mouth.z});
    // Seed a lower standing pocket adjoining the tunnel, not the shaft.
    CHECK(water.openBreach(
        world.hydrology->riverReaches().front().id, receiver,
        {receiver.y + 1,
         {{{receiver.x, receiver.z}, receiver.y, receiver.y}}}));
    water.transfer(water.snapshot()->pools.begin()->first, WaterUnitsPerBlock,
                   ReservoirExchange::Input);
    CHECK(f.tile(receiver).waterOrigin == WaterOrigin::Reservoir);
    const auto before = water.volume(lake.body);
    f.chunks.advanceWater(7200);
    CHECK(water.channelCount() > 0);
    CHECK(before - water.volume(lake.body) > 1000 * WaterUnitsPerBlock);
}

TEST(hydrology_editor_connects_generated_water) {
    for (int kind = 0; kind < 3; ++kind) {
        auto world = kind == 2 ? riverLodScene(32) : basinWorld();
        world.hydrology = GeneratedHydrology::build(world, {}, kind == 2);
        world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
        auto site = center(kind == 0 ? WrappedCoast : First);
        if (kind == 2)
            site = world.hydrology->riverReaches().front().spring.tile;
        WaterEditFixture f(world);
        const auto [ground, baseline] =
            world.hydrology->sampleColumn(site.x, site.y);
        CHECK(baseline.wet());
        const auto before = world.reservoirs->volume(baseline.body);
        const TilePos cut{site.x, ground, site.y};
        const TilePos source{cut.x, cut.y + 1, cut.z};
        f.load(cut);
        f.load(source);
        CHECK(f.tile(source).liquid == LiquidType::Water);
        const int donorFill = f.tile(source).liquidLevel;
        CHECK(f.editor.removeBlock(cut) == EditStatus::Applied);
        uint64_t tick = 0;
        f.chunks.advanceWater(++tick);
        CHECK(f.tile(cut).waterOrigin == WaterOrigin::Local);
        CHECK(f.tile(cut).liquidLevel > 0);
        const auto after = world.reservoirs->snapshot();
        if (kind == 0) {
            EQUAL(int(after->cells.at(cut)), donorFill,
                  "a vertical sea cut takes the donor's current fill");
            EQUAL(world.reservoirs->volume(baseline.body), before,
                  "the fixed sea does not drop");
            EQUAL(world.reservoirs->exchanged(ReservoirExchange::Input),
                  donorFill, "the sea is an explicit boundary input");
        } else if (kind == 1) {
            EQUAL(int(after->cells.at(cut)), donorFill,
                  "a vertical lake cut takes the donor's current fill");
            EQUAL(world.reservoirs->volume(baseline.body), before - donorFill,
                  "the finite lake pays for the fill");
            EQUAL(world.reservoirs->exchanged(ReservoirExchange::Input), 0,
                  "excavation transfers existing water");
        } else {
            EQUAL(world.reservoirs->exchanged(ReservoirExchange::Input), 0,
                  "river cuts spend reach delivery");
        }
    }
}

TEST(hydrology_river_edits_feed_the_cut_before_falling) {
    auto world = riverLodScene(32);
    world.hydrology = GeneratedHydrology::build(world, {}, true, true, true);
    const auto source = world.hydrology->riverReaches().front().spring.tile;
    const auto& hydro = *world.hydrology;
    const auto& reach = hydro.riverReaches().front();
    Reservoirs delivery(world.hydrology);
    constexpr uint8_t fill = 137;
    const TilePos donor{source.x, reach.spring.rockY + 1, source.y};
    const TilePos receiving{donor.x, donor.y - 1, donor.z};
    const WaterSurface head{
        .surfaceY = donor.y + 1, .reach = reach.id, .topFill = fill};
    const std::array intake{Reservoirs::RiverIntake{.reach = reach.id,
                                                    .cell = receiving,
                                                    .head = head,
                                                    .opening = 1,
                                                    .source = donor,
                                                    .fallingFill = fill}};
    delivery.advanceTo(
        32, intake, [](TilePos) { return Reservoirs::CellAccess::Open; },
        hydro.periodX(), true);
    EQUAL(delivery.snapshot()->cells.fill(receiving), fill,
          "a river drop can use the donor's fill through a narrow open face");

    for (const auto [dx, dy, dz] : std::array<TilePos, 6>{{{1, 0, 0},
                                                           {-1, 0, 0},
                                                           {0, 0, 1},
                                                           {0, 0, -1},
                                                           {0, -1, 0},
                                                           {0, 1, 0}}}) {
        std::optional<TilePos> donor;
        for (int x = source.x - 45; x < source.x + 45 && !donor; ++x)
            for (int z = source.y - 35; z < source.y + 35 && !donor; ++z) {
                if (x == source.x && z == source.y) continue;
                const auto [bed, wet] = hydro.sampleColumn(x, z);
                if (!wet.reach || wet.topTile() <= bed) continue;
                if (dy == 0 && wet.depth(bed) > 1) continue;
                const auto [bank, bankWet] = hydro.sampleColumn(x + dx, z + dz);
                if (dy == 0 && (bankWet.wet() || bank < wet.topTile()))
                    continue;
                donor =
                    world.topology()
                        .canonicalTile(x, z, dy < 0 ? bed + 1 : wet.topTile())
                        .canonical;
            }
        CHECK(donor);
        world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
        WaterEditFixture f(world);
        const auto cut =
            world.topology()
                .canonicalTile(donor->x + dx, donor->z + dz, donor->y + dy)
                .canonical;
        const TilePos below{cut.x, cut.y - 1, cut.z};
        f.load(*donor);
        f.load(cut);
        f.load(below);
        CHECK(f.tile(*donor).liquid == LiquidType::Water);
        if (dy > 0) {
            if (f.tile(cut).isAir())
                CHECK(f.editor.placeBlock(cut, 1) == EditStatus::Applied);
            CHECK(f.editor.removeBlock(cut) == EditStatus::Applied);
            for (uint64_t tick = 1; tick <= 8; ++tick)
                f.chunks.advanceWater(tick);
            CHECK(f.tile(cut).isAir());
            CHECK(world.reservoirs->snapshot()->cells.empty());
            continue;
        }
        CHECK(f.tile(cut).isSolid() && f.tile(below).isSolid());
        CHECK(world.reservoirs->snapshot()->cells.empty());
        const TilePos bottom{below.x, below.y - 1, below.z};
        if (dy < 0) {
            f.load(bottom);
            CHECK(f.editor.removeBlock(bottom) == EditStatus::Applied);
        }
        std::vector<ReservoirChange::Transfer> moved;
        const auto connection = world.reservoirs->changed.connect(
            [&](const ReservoirChange& change) {
                moved.insert(moved.end(), change.transfers.begin(),
                             change.transfers.end());
            });
        CHECK(f.editor.removeBlock(below) == EditStatus::Applied);
        CHECK(f.editor.removeBlock(cut) == EditStatus::Applied);
        bool startedAtBottom = false;
        bool sawDrop = false;
        const ChunkCoord slab{unsigned(cut.x / Chunk::SIZE_X),
                              unsigned(cut.y / Chunk::SIZE_Y),
                              unsigned(cut.z / Chunk::SIZE_Z)};
        for (uint64_t tick = 1; tick <= 8; ++tick) {
            f.chunks.advanceWater(tick);
            const auto drop = f.chunks.captureWaterDrops(slab);
            sawDrop |= drop && drop(cut.x, cut.y, cut.z).height > 0 &&
                       drop(below.x, below.y, below.z).height > 0;
            if (dy < 0 && f.tile(bottom).liquid == LiquidType::Water &&
                f.tile(below).isAir())
                startedAtBottom = true;
        }
        world.reservoirs->changed.disconnect(connection);
        const auto axis = std::to_string(dx) + "," + std::to_string(dy) + "," +
                          std::to_string(dz);
        EQUAL(sawDrop, true, "visible drop for river opening " + axis);
        EQUAL(std::ranges::any_of(moved,
                                  [&](const auto& move) {
                                      return move.to == cut && move.units > 0;
                                  }),
              true, "water enters the cut on side " + axis);
        EQUAL(std::ranges::any_of(moved,
                                  [&](const auto& move) {
                                      return move.from == cut &&
                                             move.to == below && move.units > 0;
                                  }),
              true, "water falls from the cut on side " + axis);
        if (dy < 0) {
            CHECK(std::ranges::any_of(moved, [&](const auto& move) {
                return move.from == below && move.to == bottom &&
                       move.units > 0;
            }));
            CHECK(f.tile(bottom).waterOrigin == WaterOrigin::Local);
            CHECK(f.tile(bottom).liquid == LiquidType::Water);
            CHECK(startedAtBottom);
        } else {
            CHECK(f.tile(below).liquid == LiquidType::Water);
        }
        CHECK(f.editor.placeBlock(cut, 1) == EditStatus::Applied);
        f.chunks.advanceWater(9);
        CHECK(f.tile(cut).isSolid() && !f.tile(cut).isLiquid());
    }
}

TEST(hydrology_local_water_animates_over_excavated_ledge) {
    auto world = riverLodScene(32);
    world.hydrology = GeneratedHydrology::build(world, {}, true, true, true);
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
    constexpr Vec2i site{2 * Side + Side / 2, Side / 2};
    const auto [ground, standing] =
        world.hydrology->sampleColumn(site.x, site.y);
    CHECK(!standing.wet());
    const TilePos lip{site.x, ground - 2, site.y};
    const TilePos edge{lip.x + 1, lip.y, lip.z};
    const TilePos shaft{edge.x, edge.y - 1, edge.z};
    const TilePos landing{edge.x, edge.y - 2, edge.z};
    const TilePos exposed{shaft.x, shaft.y, shaft.z + 1};
    WaterEditFixture f(world);
    for (const auto p : {lip, edge, shaft, landing, exposed}) {
        f.load(p);
        CHECK(f.editor.removeBlock(p) == EditStatus::Applied);
    }
    const TilePos floor{edge.x, landing.y - 1, edge.z};
    f.load(floor);
    CHECK(f.tile({lip.x, lip.y - 1, lip.z}).isSolid());
    CHECK(f.tile(floor).isSolid());
    EQUAL(world.reservoirs->creditLocal(lip, 255, ReservoirExchange::Input),
          255, "fill the flooded ledge");
    const ChunkCoord slab{unsigned(edge.x / Chunk::SIZE_X),
                          unsigned(edge.y / Chunk::SIZE_Y),
                          unsigned(edge.z / Chunk::SIZE_Z)};
    f.chunks.advanceWater(1);
    const auto drop = f.chunks.captureWaterDrops(slab);
    CHECK(drop && drop(edge.x, edge.y, edge.z).height > 0);
    EQUAL(drop(shaft.x, shaft.y, shaft.z).height, 1.f, "fall through the air");
    EQUAL(drop(landing.x, landing.y, landing.z).height, 1.f,
          "fall meets the bottom");
    EQUAL(drop(floor.x, floor.y, floor.z).height, 0.f,
          "the floor stops the fall");
    EQUAL(drop(lip.x, lip.y, lip.z).height, 0.f,
          "the ledge supports the source");
    const ChunkCoord shaftSlab{slab.x, unsigned(shaft.y / Chunk::SIZE_Y),
                               slab.z};
    const auto span = drop(shaft.x, shaft.y, shaft.z);
    EQUAL(span.bottom, float(landing.y), "shared landing height");
    CHECK(span.lip > edge.y);
    const auto mesh = ChunkMesher(f.assets).build(
        *f.chunks.getChunk(shaftSlab), shaftSlab,
        [&](int x, int y, int z) { return f.chunks.tileAt(x, y, z); }, {}, {},
        {}, nullptr, nullptr, f.chunks.captureWaterDrops(shaftSlab));
    CHECK(std::ranges::any_of(mesh.water.vertices, [&](const BlockVertex& v) {
        return v.layer == -4.f && v.nz > .9f &&
               v.z == exposed.z % Chunk::SIZE_Z &&
               v.y == shaft.y % Chunk::SIZE_Y &&
               std::abs(v.tx - (span.lip - shaft.y)) < 1e-4f &&
               v.ty == shaft.y - landing.y;
    }));
    CHECK(world.reservoirs->snapshot()->cells.fill(landing) == 0);
    for (uint64_t tick = 2; tick <= 6; ++tick) f.chunks.advanceWater(tick);
    CHECK(world.reservoirs->snapshot()->cells.fill(landing) > 0);
    world.reservoirs->clearLocal(edge);
    CHECK(f.editor.placeBlock(edge, 1) == EditStatus::Applied);
    f.chunks.advanceWater(7);
    const auto plugged = f.chunks.captureWaterDrops(slab);
    CHECK(!plugged || plugged(edge.x, edge.y, edge.z).height == 0.f);
}

TEST(hydrology_reload_stale_river_pool_tiles) {
    auto world = riverLodScene(32);
    world.hydrology = GeneratedHydrology::build(world, {}, true, true, true);
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
    auto& water = *world.reservoirs;
    const auto reach = world.hydrology->riverReaches().front().id;
    const TilePos gate{2 * Side + Side / 2, 409, Side / 2};
    const TilePos adjacent{gate.x + 1, gate.y, gate.z};
    CHECK(water.openBreach(reach, gate, {410, {{{gate.x, gate.z}, 409, 409}}}));
    const auto body = water.snapshot()->pools.begin()->first;
    water.transfer(body, 128, ReservoirExchange::Input);
    Chunk saved{};
    saved.projectsWater = true;
    for (const auto p : {gate, adjacent}) {
        auto& tile = saved.tiles[p.z % 16][p.y % 16][p.x % 16];
        tile.liquid = LiquidType::Water;
        tile.liquidLevel = 16;
        tile.waterOrigin = WaterOrigin::Independent;
    }
    WaterEditFixture f(world);
    f.load(gate, std::make_shared<const Bytes>(chunk_codec::encode(saved)));
    CHECK(f.tile(gate).waterOrigin == WaterOrigin::Reservoir);
    EQUAL(int(f.tile(gate).liquidLevel), 128,
          "pool replaces stale saved height");
    CHECK(f.tile(adjacent).waterOrigin == WaterOrigin::Independent);
    EQUAL(int(f.tile(adjacent).liquidLevel), 16,
          "unrelated water stays intact");
    water.transfer(body, -64, ReservoirExchange::Disposal);
    EQUAL(int(f.tile(gate).liquidLevel), 64, "loaded tile tracks falling pool");
    water.transfer(body, -64, ReservoirExchange::Disposal);
    CHECK(!f.tile(gate).isLiquid());
    water.transfer(body, 96, ReservoirExchange::Input);
    EQUAL(int(f.tile(gate).liquidLevel), 96, "dry tile refills");
    CHECK(f.tile(gate).waterOrigin == WaterOrigin::Reservoir);
    const ChunkCoord slab{unsigned(gate.x / 16), unsigned(gate.y / 16),
                          unsigned(gate.z / 16)};
    Chunk decoded{};
    chunk_codec::decode(chunk_codec::encode(*f.chunks.getChunk(slab)), decoded);
    CHECK(!decoded.tiles[gate.z % 16][gate.y % 16][gate.x % 16].isLiquid());
}

TEST(hydrology_river_pool_drains_through_removed_floor) {
    auto world = riverLodScene(32);
    world.hydrology = GeneratedHydrology::build(world, {}, true, true, true);
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
    const auto reach = world.hydrology->riverReaches().front().id;
    constexpr Vec2i site{2 * Side + Side / 2, Side / 2};
    const auto [ground, natural] =
        world.hydrology->sampleColumn(site.x, site.y);
    CHECK(!natural.wet());
    const TilePos floor{site.x, ground, site.y};
    const TilePos poolCell{site.x, ground + 1, site.y};
    auto& water = *world.reservoirs;
    CHECK(water.openBreach(reach, poolCell,
                           {ground + 2, {{site, ground + 1, ground + 1}}}));
    const auto body = water.snapshot()->pools.begin()->first;
    water.transfer(body, 200, ReservoirExchange::Input);
    WaterEditFixture f(world);
    f.load(floor);
    f.load(poolCell);
    CHECK(f.tile(floor).isSolid());
    CHECK(f.tile(poolCell).liquid == LiquidType::Water);
    CHECK(water.snapshot()->cells.empty());
    CHECK(f.editor.removeBlock(floor) == EditStatus::Applied);
    f.chunks.advanceWater(1);
    CHECK(f.tile(floor).waterOrigin == WaterOrigin::Local);
    CHECK(f.tile(floor).liquid == LiquidType::Water);
    CHECK(water.volume(body) < 200);
}

TEST(hydrology_editor_water_crosses_ready_boundary) {
    auto world = basinWorld();
    world.hydrology = GeneratedHydrology::build(world, {}, false);
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
    WaterEditFixture f(world);
    // At the sea surface, clear a previously placed block on one side of a
    // chunk seam. Without the source slab, the opening must stay dry.
    const TilePos cut{0, SEA_LEVEL_Y, center(WrappedCoast).y};
    const TilePos west{int(world.wrap().tiles) - 1, cut.y, cut.z};
    constexpr int Area = 1024;
    world.reservoirs->define(
        GeneratedHydrology::Sea,
        StorageCurve::constantArea(Area, cut.y - 8, cut.y + 1));
    world.reservoirs->transfer(GeneratedHydrology::Sea, -16 * Area,
                               ReservoirExchange::Disposal);
    f.load(cut);
    CHECK(f.tile(cut).liquid == LiquidType::Water);
    for (auto p : {TilePos{1, cut.y, cut.z}, TilePos{0, cut.y, cut.z - 1},
                   TilePos{0, cut.y, cut.z + 1}}) {
        f.load(p);
        CHECK(f.editor.placeBlock(p, 1) == EditStatus::Applied);
    }
    CHECK(f.editor.placeBlock(cut, 1) == EditStatus::Applied);
    CHECK(f.editor.removeBlock(cut) == EditStatus::Applied);
    f.chunks.advanceWater(1);
    CHECK(f.tile(cut).isAir());
    f.load(west);
    CHECK(f.tile(west).liquid == LiquidType::Water);
    f.chunks.advanceWater(2);
    constexpr int head = 240 * WaterSurface::RestingFill / 255;
    EQUAL(f.tile(west).liquidLevel, head, "sea is at a fractional level");
    CHECK(f.tile(cut).liquidLevel > 0);
    CHECK(f.tile(cut).liquidLevel <= Reservoirs::CutUnitsPerSecond);
    for (uint64_t step = 3; step <= 7; ++step) f.chunks.advanceWater(step);
    EQUAL(f.tile(cut).liquidLevel, f.tile(west).liquidLevel,
          "the opening settles to its source across X wrap");
    const ChunkCoord c{0, unsigned(cut.y / 16), unsigned(cut.z / 16)};
    const auto mesh = ChunkMesher(f.assets).build(
        *f.chunks.getChunk(c), c,
        [&](int x, int y, int z) { return f.chunks.tileAt(x, y, z); });
    CHECK(!mesh.waterTops.empty());
    EQUAL(mesh.waterTops[(cut.z % 16) * 16], float(cut.y % 16) + head / 255.f,
          "detailed mesh shows the fractional head in the cut");

    // Drain a separately credited full cell through the air above the sea.
    // The vacated slab must not retain any stale water.
    const TilePos air{cut.x + 4, (cut.y / 16 + 1) * 16, cut.z};
    const TilePos below{air.x, air.y - 1, air.z};
    f.load(air);
    f.load(below);
    const auto before = world.reservoirs->volume(GeneratedHydrology::Sea);
    EQUAL(world.reservoirs->creditLocal(air, 255, ReservoirExchange::Input),
          255, "credit air above the sea");
    CHECK(f.tile(air).isLiquid());
    f.chunks.flowWater(512);
    CHECK(f.tile(air).isAir());
    CHECK(f.tile(below).isAir());
    EQUAL(world.reservoirs->volume(GeneratedHydrology::Sea) - before, 255,
          "water falls across the slab and joins the sea");
}

TEST(hydrology_editor_dam_backs_up_river) {
    auto world = riverLodScene(32);
    world.hydrology = GeneratedHydrology::build(world, {}, true, false, true);
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
    WaterEditFixture f(world);
    SurfaceSampler sampler(world, f.assets);
    const auto& main = world.hydrology->riverReaches().front();
    const int x = main.spring.tile.x - 24;
    const int z = main.spring.tile.y;
    const auto middle = sampler.waterAt(x, z);
    CHECK(middle.reach == main.id && middle.flow.x < 0);
    std::vector<TilePos> wall;
    for (int dz = -48; dz <= 48; ++dz) {
        const auto c = sampler.column(x, z + dz);
        if (c.water.reach != main.id) continue;
        for (int y = c.surfaceY + 1; y < c.water.surfaceY; ++y)
            wall.push_back({x, y, z + dz});
    }
    CHECK(wall.size() > 1);
    const auto open = wall.back();
    wall.pop_back();
    for (const auto p : wall) {
        f.load(p);
        CHECK(f.editor.placeBlock(p, 1) == EditStatus::Applied);
    }
    f.load(open);
    const auto upstream = sampler.waterAt(x + 1, z);
    const TilePos backedUp{x + 1, upstream.surfaceY, z};
    f.load(backedUp);
    f.load({backedUp.x, backedUp.y - 1, backedUp.z});
    f.chunks.advanceWater(1);
    CHECK(!world.reservoirs->damAt(main.id));
    CHECK(world.reservoirs->riverControlAt(main.id));
    const auto partial = world.reservoirs->snapshot();
    CHECK(partial->riverStages.at(main.id).percent < 100);
    const auto tail = world.reservoirs->inTransit(main.id);
    CHECK(tail > 0);
    const auto gate =
        TileShape::make(TileShapeProfile::Wall10, TileFacing::NegX);
    CHECK(f.editor.placeBlock(open, 1, gate) == EditStatus::Applied);
    CHECK(!f.chunks.tileAt(open.x, open.y, open.z)->isLiquid());
    f.chunks.advanceWater(2);
    const auto pond = world.reservoirs->snapshot();
    CHECK(world.reservoirs->damAt(main.id));
    EQUAL(pond->pools.size(), 1u, "one certified upstream pool");
    const auto pool = pond->pools.begin()->first;
    CHECK(world.reservoirs->volume(pool) > 0);
    const auto receiver = sampler.waterAt(x - 1, z);
    sampler.setReservoirs(pond);
    EQUAL(sampler.waterAt(x - 1, z).height(), receiver.height(),
          "closing the wall preserves downstream water on the first tick");
    CHECK(std::any_of(
        pond->pools.at(pool).footprint->columns.begin(),
        pond->pools.at(pool).footprint->columns.end(), [&](const auto& column) {
            const int px = int(column.first >> 32);
            const int pz = int(uint32_t(column.first));
            return sampler.waterAt(px, pz).height() > column.second.first;
        }));
    std::set<ChunkCoord, decltype([](ChunkCoord a, ChunkCoord b) {
                 return std::tie(a.x, a.y, a.z) < std::tie(b.x, b.y, b.z);
             })>
        slabs;
    wall.push_back(open);
    for (const auto p : wall)
        slabs.insert(
            {unsigned(p.x / 16), unsigned(p.y / 16), unsigned(p.z / 16)});
    const ChunkCoord wallSlab{unsigned(open.x / 16), unsigned(open.y / 16),
                              unsigned(open.z / 16)};
    const auto wallBlob = std::make_shared<const Bytes>(
        chunk_codec::encode(*f.chunks.getChunk(wallSlab)));
    for (const auto c : slabs) f.chunks.unregister(c);
    Reservoirs restored(world.hydrology);
    restored.restore(world.reservoirs->encode());
    CHECK(restored.damAt(main.id));
    EQUAL(restored.inTransit(main.id), world.reservoirs->inTransit(main.id),
          "reload preserves mobile water below the wall");
    const auto loadedMask =
        restored.snapshot()->riverStages.at(main.id).damUpstream;
    CHECK(loadedMask &&
          *loadedMask == *pond->riverStages.at(main.id).damUpstream);
    f.chunks.advanceWater(86400, std::chrono::seconds::zero());
    EQUAL(world.reservoirs->step(), 86400u, "unloaded dam still advances");
    sampler.setReservoirs(world.reservoirs->snapshot());
    EQUAL(sampler.waterAt(x - 1, z).height(), receiver.height(),
          "delivery resumes over the crest");
    CHECK(world.reservoirs->volume(pool) > 0);
    restored.advanceTo(86400);
    EQUAL(restored.volume(pool), world.reservoirs->volume(pool),
          "an unloaded dam retains the same impoundment as its saved copy");
    EQUAL(restored.inTransit(main.id), world.reservoirs->inTransit(main.id),
          "overtopping enters the same downstream transit store");
    f.load(open, wallBlob);
    const auto reloadedGate = f.chunks.cellAt(open.x, open.y, open.z);
    CHECK(reloadedGate && reloadedGate->shape == gate &&
          !reloadedGate->tile.isLiquid());
    CHECK(f.editor.removeBlock(open) == EditStatus::Applied);
    for (const auto p : wall) {
        if (p == open) continue;
        if (!f.chunks.tileAt(p.x, p.y, p.z)) f.load(p);
        if (f.tile(p).isSolid())
            CHECK(f.editor.removeBlock(p) == EditStatus::Applied);
    }
    const auto retained = world.reservoirs->volume(pool);
    f.chunks.advanceWater(86400 + (retained + 254) / 255);
    CHECK(!world.reservoirs->damAt(main.id));
    EQUAL(world.reservoirs->volume(pool), 0,
          "opening a wall drains previously stored head");
    CHECK(!world.reservoirs->exchanged(ReservoirExchange::Input));
}

TEST(hydrology_editor_staggered_dam_seals_deep_channel) {
    auto world = riverLodScene(32);
    world.hydrology = GeneratedHydrology::build(world, {}, true, false, true);
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
    WaterEditFixture f(world);
    SurfaceSampler sampler(world, f.assets);
    const auto& reach = world.hydrology->riverReaches().front();
    const int x = reach.spring.tile.x - 24, z = reach.spring.tile.y;
    const auto center = sampler.column(x, z + 1);
    CHECK(center.water.reach == reach.id &&
          center.water.depth(center.surfaceY) > 1);
    const auto before = sampler.column(x + 1, z + 1);
    const auto after = sampler.column(x - 1, z + 1);
    const TilePos leak{
        x, std::max({before.surfaceY, center.surfaceY, after.surfaceY}) + 1,
        z + 1};
    CHECK(before.water.fills(leak.y, before.surfaceY));
    CHECK(after.water.fills(leak.y, after.surfaceY));
    CHECK(leak.y < center.water.topTile());
    for (int dz = -12; dz <= 12; ++dz) {
        // Overlap each step at the turn. This wall is face-connected, but
        // no straight cross-section in X is fully blocked.
        const auto offset = [](int row) { return (row + 12) / 3 - 4; };
        for (int dx = offset(dz - 1); dx <= offset(dz); ++dx) {
            const auto c = sampler.column(x + dx, z + dz);
            if (c.water.reach != reach.id) continue;
            for (int y = c.surfaceY + 1; y < c.water.surfaceY; ++y) {
                const TilePos p{x + dx, y, z + dz};
                f.load(p);
                if (p != leak)
                    CHECK(f.editor.placeBlock(p, 1) == EditStatus::Applied);
            }
        }
    }
    f.chunks.commitWaterEdits();
    CHECK(!world.reservoirs->damAt(reach.id));
    CHECK(f.editor.placeBlock(leak, 1) == EditStatus::Applied);
    f.chunks.advanceWater(1);
    CHECK(world.reservoirs->damAt(reach.id));
    CHECK(f.editor.removeBlock(leak) == EditStatus::Applied);
    f.chunks.commitWaterEdits();
    CHECK(!world.reservoirs->damAt(reach.id));

    // Leave the upstream face of the hole open. Water can enter the
    // pocket under the wall, but must reach the crest to pass it.
    for (auto d : std::array<TilePos, 5>{
             {{-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}}}) {
        const TilePos plug{leak.x + d.x, leak.y + d.y, leak.z + d.z};
        f.load(plug);
        if (!f.tile(plug).isSolid())
            CHECK(f.editor.placeBlock(plug, 1) == EditStatus::Applied);
    }
    f.chunks.advanceWater(86400);
    CHECK(world.reservoirs->damAt(reach.id));
    const auto state = world.reservoirs->snapshot();
    CHECK(std::any_of(state->pools.begin(), state->pools.end(),
                      [&](const auto& pool) {
                          return pool.second.level >= center.water.surfaceY;
                      }));
}

TEST(hydrology_dam_transit_balances_with_a_tributary) {
    auto world = riverLodScene(32);
    world.hydrology = GeneratedHydrology::build(world, {}, true, false, true);
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
    WaterEditFixture f(world);
    SurfaceSampler terrain(world, f.assets);
    auto& water = *world.reservoirs;
    const auto& main = world.hydrology->riverReaches().front();
    const auto& branch = world.hydrology->riverReaches().back();
    CHECK(branch.end == GeneratedHydrology::RiverEnd::Confluence);
    CHECK(branch.receiver == main.id);
    const int period = world.hydrology->periodX();
    const int x = main.spring.tile.x - 24, z = main.spring.tile.y;
    for (int dz = -16; dz <= 16; ++dz) {
        const auto column = terrain.column(x, z + dz);
        if (column.water.reach != main.id) continue;
        for (int y = column.surfaceY + 1; y < column.water.surfaceY; ++y) {
            const TilePos p{x + period, y, z + dz};
            f.load({x, y, z + dz});
            CHECK(f.editor.placeBlock(p, 1) == EditStatus::Applied);
        }
    }
    f.chunks.commitWaterEdits();
    CHECK(water.damAt(main.id));
    const auto pool = water.snapshot()->pools.begin()->first;
    const auto initial = water.inTransit(main.id);
    CHECK(initial > 0);
    Reservoirs saved(world.hydrology);
    saved.restore(water.encode());
    constexpr uint64_t Seconds = 32;
    for (uint64_t second = 1; second <= Seconds; ++second)
        water.advanceTo(second);
    saved.advanceTo(Seconds);
    const auto rate =
        WaterVolume(main.spring.unitsPerStep) + branch.spring.unitsPerStep;
    EQUAL(water.inTransit(main.id) + water.volume(pool) +
              water.exchanged(ReservoirExchange::River),
          initial + rate * Seconds, "dam ledger balances across the junction");
    EQUAL(saved.inTransit(main.id), water.inTransit(main.id),
          "bulk advance retires the same original downstream inventory");
    EQUAL(saved.volume(pool), water.volume(pool),
          "bulk advance impounds the same incoming volume");
    EQUAL(saved.exchanged(ReservoirExchange::River),
          water.exchanged(ReservoirExchange::River),
          "bulk advance delivers the same volume");
}

TEST(hydrology_editor_dam_across_diagonal_reach) {
    auto world = riverLodScene(32);
    world.rivers.resize(1);
    world.rivers.front().path[1].first.y = 2;
    world.hydrology = GeneratedHydrology::build(world, {}, true, false, true);
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
    WaterEditFixture f(world);
    SurfaceSampler sampler(world, f.assets);
    const auto& reach = world.hydrology->riverReaches().front();
    const int x = reach.spring.tile.x - 24, z = reach.spring.tile.y - 24;
    const auto center = sampler.waterAt(x, z);
    CHECK(center.reach == reach.id && center.flow.x < -.5f &&
          center.flow.y < -.5f);

    for (int dz = -12; dz <= 12; ++dz)
        for (int dx : {-dz, -dz + 1}) {
            const auto c = sampler.column(x + dx, z + dz);
            if (c.water.reach != reach.id) continue;
            for (int y = c.surfaceY + 1; y < c.water.surfaceY; ++y) {
                const TilePos p{x + dx, y, z + dz};
                f.load(p);
                CHECK(f.editor.placeBlock(p, 1) == EditStatus::Applied);
            }
        }
    f.chunks.advanceWater(1);
    CHECK(world.reservoirs->damAt(reach.id));
    sampler.setReservoirs(world.reservoirs->snapshot());
    CHECK(sampler.waterAt(x + 3, z + 3).wet());
    CHECK(sampler.waterAt(x - 3, z - 3).wet());
    const float initial = sampler.waterAt(x - 3, z - 3).height();
    world.reservoirs->advanceTo(432);
    sampler.setReservoirs(world.reservoirs->snapshot());
    const auto falling = sampler.waterAt(x - 3, z - 3);
    CHECK(falling.wet() && falling.height() < initial);
    Reservoirs resumed(world.hydrology);
    resumed.restore(world.reservoirs->encode());
    sampler.setReservoirs(resumed.snapshot());
    EQUAL(sampler.waterAt(x - 3, z - 3).height(), falling.height(),
          "reloading mid-recession preserves the downstream waterline");
    const int wallTop = center.surfaceY + 12;
    std::vector<EditRequest> highWall;
    for (int dz = -12; dz <= 12; ++dz)
        for (int dx : {-dz, -dz + 1}) {
            const auto [ground, base] =
                world.hydrology->sampleColumn(x + dx, z + dz);
            if (base.reach != reach.id) continue;
            for (int y = base.surfaceY; y < wallTop; ++y) {
                TilePos p{x + dx, y, z + dz};
                f.load(p);
                highWall.push_back({p, EditMode::Place, 1});
            }
        }
    f.editor.apply(highWall);
    f.chunks.commitWaterEdits();
    world.reservoirs->advanceTo(86400);
    const auto state = world.reservoirs->snapshot();
    const auto& pond = state->pools.begin()->second;
    CHECK(pond.level < wallTop);
    CHECK(pond.fill <= 32);  // shallow flow over the lowest saddle
    bool spillsOverBank = false;
    for (const auto& [key, band] : pond.footprint->columns) {
        const int bx = int(key >> 32), bz = int(uint32_t(key));
        const auto [ground, base] = world.hydrology->sampleColumn(bx, bz);
        if (!base.wet() && band.second == pond.level - 1 &&
            state->projectLocal(bx, bz, ground, {}).wet())
            spillsOverBank = true;
    }
    CHECK(spillsOverBank);
}

TEST(hydrology_headwater_dam_responds_to_crest_and_floor_edits) {
    auto world = riverLodScene(32);
    world.hydrology = GeneratedHydrology::build(world, {}, true, false, true);
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
    auto& water = *world.reservoirs;
    WaterEditFixture f(world);
    SurfaceSampler sampler(world, f.assets);
    const auto& reach = world.hydrology->riverReaches().front();
    const int x = reach.spring.tile.x - 2, z = reach.spring.tile.y;
    const auto center = sampler.column(x, z);
    CHECK(center.water.reach == reach.id);
    const auto after = sampler.column(x - 12, z);
    CHECK(after.water.reach == reach.id);
    f.load({x - 12, after.water.topTile(), z});
    const TilePos gate{x, center.surfaceY + 1, z};
    std::vector<TilePos> caps;
    for (int dz = -10; dz <= 10; ++dz) {
        const auto c = sampler.column(x, z + dz);
        if (c.water.reach != reach.id) continue;
        const TilePos cap{x, c.water.surfaceY, z + dz};
        f.load(cap);
        caps.push_back(cap);
        for (int y = c.surfaceY + 1; y < c.water.surfaceY; ++y) {
            const TilePos p{x, y, z + dz};
            f.load(p);
            if (p != gate)
                CHECK(f.editor.placeBlock(p, 1) == EditStatus::Applied);
        }
    }
    f.chunks.advanceWater(1);
    CHECK(!water.damAt(reach.id));
    CHECK(f.editor.placeBlock(gate, 1) == EditStatus::Applied);
    f.chunks.advanceWater(2);
    CHECK(water.damAt(reach.id));
    CHECK(f.tile({x - 12, after.water.topTile(), z}).liquid ==
          LiquidType::Water);

    f.chunks.advanceWater(86400);
    const auto pool = water.snapshot()->pools.begin()->first;
    const auto stored = water.volume(pool);
    CHECK(stored > 0);
    const auto spill = std::find_if(caps.begin(), caps.end(), [&](TilePos p) {
        return f.tile(p).liquid == LiquidType::Water;
    });
    CHECK(spill != caps.end());
    CHECK(f.tile({x - 12, after.water.topTile(), z}).liquid ==
          LiquidType::Water);
    for (auto cap : caps)
        CHECK(f.editor.placeBlock(cap, 1) == EditStatus::Applied);
    f.chunks.commitWaterEdits();
    CHECK(water.damAt(reach.id));
    EQUAL(water.volume(pool), stored,
          "raising the crest preserves stored water");
    CHECK(f.tile({x - 12, after.water.topTile(), z}).liquid ==
          LiquidType::Water);
    CHECK(f.editor.removeBlock(*spill) == EditStatus::Applied);
    f.chunks.advanceWater(2 * 86400);
    CHECK(water.damAt(reach.id));
    CHECK(f.tile(*spill).liquid == LiquidType::Water);
    CHECK(f.tile({x - 12, after.water.topTile(), z}).liquid ==
          LiquidType::Water);

    const int floor = std::min(
        {sampler.height(x + 1, z), center.surfaceY, sampler.height(x - 1, z)});
    for (int dx : {1, 0, -1})
        for (int y = sampler.height(x + dx, z); y >= floor; --y) {
            const TilePos p{x + dx, y, z};
            f.load(p);
            CHECK(f.editor.removeBlock(p) == EditStatus::Applied);
        }
    f.chunks.commitWaterEdits();
    CHECK(!water.damAt(reach.id));
    CHECK(f.tile(*spill).liquid == LiquidType::None);
    CHECK(f.tile({x - 12, after.water.topTile(), z}).liquid ==
          LiquidType::Water);
    for (int y = floor; y <= center.surfaceY; ++y)
        CHECK(f.editor.placeBlock({x, y, z}, 1) == EditStatus::Applied);
    f.chunks.commitWaterEdits();
    CHECK(water.damAt(reach.id));
    const TilePos spring{reach.spring.tile.x, reach.spring.rockY + 1,
                         reach.spring.tile.y};
    f.load(spring);
    CHECK(f.editor.placeBlock(spring, 1) == EditStatus::Applied);
    f.chunks.commitWaterEdits();
    CHECK(water.damAt(reach.id));
    CHECK(f.editor.removeBlock(spring) == EditStatus::Applied);
    f.chunks.commitWaterEdits();
    CHECK(water.damAt(reach.id));
}

TEST(hydrology_local_water_levels_with_river_pool) {
    auto world = riverLodScene(32);
    auto hydro = GeneratedHydrology::build(world, {}, true, true, true);
    const auto reach = hydro->riverReaches().front().id;
    Reservoirs water(hydro);
    const TilePos gate{40, 409, 40}, edge{40, 409, 41}, local{39, 409, 41};
    CHECK(water.openBreach(
        reach, gate, {410, {{{40, 40}, 409, 409}, {{40, 41}, 409, 409}}}));
    // Isolate the three connected columns from further river deliveries.
    CHECK(water.closeBreach(gate));
    const auto id = water.snapshot()->pools.begin()->first;
    water.transfer(id, 12, ReservoirExchange::Input);
    water.adoptLocal(local, 120);
    using Access = Reservoirs::CellAccess;
    auto status = Access::Unknown;
    const auto access = [&](TilePos p) {
        if (p == local) return Access::Open;
        return p == edge ? status : Access::Blocked;
    };
    const auto sink = [&](TilePos p) -> std::optional<Reservoirs::Sink> {
        if (p == edge) return Reservoirs::Sink{id, 0, 410};
        return {};
    };
    water.flow(8, access, 0, sink, true);
    EQUAL(water.volume(id), 12, "unknown neighbor stays isolated");
    status = Access::Blocked;  // wet reservoir tiles reject local storage
    water.wakeLocalBox(local, local, 0);
    water.advanceTo(1);
    water.flow(8, access, 0, {}, true);
    EQUAL(water.volume(id), 12, "a wall has no receiving face");
    auto narrow = fluid::Profile::open();
    narrow.openingArea[size_t(Face::PosX)] = .25f;
    water.setProfileQuery([&](TilePos p) {
        return p == local ? std::optional(narrow) : std::nullopt;
    });
    water.wakeLocalBox(local, local, 0);
    for (int step = 2; step <= 8; ++step) {
        water.advanceTo(step);
        water.flow(8, access, 0, sink, true);
        const auto state = water.snapshot();
        EQUAL(water.volume(id) + state->cells.fill(local), 132,
              "one shared volume across the edge");
        EQUAL(state->cells.fill(edge), 0,
              "pool cells are never credited twice");
        if (step == 2)
            EQUAL(water.volume(id), 28, "quarter face limits lateral transfer");
    }
    EQUAL(water.volume(id), 88, "two pool columns level with the local cell");
    EQUAL(water.snapshot()->cells.fill(local), 44, "equal pressure stops flow");
    EQUAL(water.snapshot()->pools.at(id).fill, 44,
          "the visible pool matches the local waterline");
    CHECK(!water.hasActiveLocalWater());
    Reservoirs restored(hydro);
    restored.restore(water.encode());
    EQUAL(restored.snapshot()->pools.at(id).fill, 44,
          "the shared waterline survives a reload");
}

TEST(hydrology_breach_return_restores_downstream_flow) {
    auto world = riverLodScene(32);
    world.rivers.resize(1);
    world.generatorVersion = WorldMeta::GeneratorVersion;
    auto hydro = GeneratedHydrology::build(world, {}, true, true, true);
    const auto& river = hydro->riverReaches().front();
    const auto reach = river.id;
    EQUAL(river.spring.unitsPerStep, 8u, "four units diverted per second");
    {
        // The graded inlet supplies half a tile even after reloading.
        const auto source = river.spring.tile;
        const auto channel = hydro->riverAt(source.x, source.y);
        CHECK(channel && channel->water.gradedRiver);
        const auto top = channel->water.surfaceY;
        const TilePos bank{source.x, top - 1, source.y + 1};
        Reservoirs cut(hydro);
        CHECK(cut.openBreach(reach, bank,
                             {top, {{{bank.x, bank.z}, bank.y, bank.y}}}));
        const WaterSurface terrace{top - 1, 0,   reach, {-1, 0},
                                   false,   128, 5,     true};
        const auto lower = cut.snapshot()->projectStanding(
            hydro.get(), bank.x - 1, bank.z, top - 7, terrace);
        CHECK(channel->water.height() - lower.height() <= 1.25f);
        Reservoirs loaded(hydro);
        loaded.restore(cut.encode());
        loaded.advanceTo(120);
        const auto state = loaded.snapshot();
        EQUAL(state->pools.begin()->second.fill, channel->water.topFill,
              "the pool stops at the graded inlet waterline");
        CHECK(!state->riverStages.contains(reach));
    }
    Reservoirs water(hydro);
    // Three deeper cells below a thirteen-column top band. A shallow
    // cut through the side returns to the same reach one terrace down.
    const TilePos gate{40, 409, 40}, mouth{39, 409, 40};
    Reservoirs::BreachSurvey pool{410, {}};
    for (int i = 0; i < 13; ++i) {
        const int floor = i > 0 && i <= 3 ? 408 : 409;
        pool.columns.push_back({{40, 40 + i}, floor, floor});
    }
    CHECK(water.openBreach(reach, gate, pool));
    const auto id = water.snapshot()->pools.begin()->first;
    CHECK(water.setChannelMouth(id, {0, reach, 409}, mouth, 409,
                                {{38, 409, 40}, mouth, gate}));
    constexpr int base = 3 * WaterUnitsPerBlock;
    {
        Reservoirs backedUp(hydro);
        backedUp.restore(water.encode());
        backedUp.adoptLocal(mouth, 128);
        backedUp.transfer(id, base + 4, ReservoirExchange::Input);
        backedUp.advanceTo(400, {}, {}, 0, true);
        EQUAL(backedUp.volume(id), base + 4 + 400 * 4,
              "a submerged return cannot drain a lower pool");
        EQUAL(backedUp.snapshot()->cells.fill(mouth), 128,
              "the local mouth keeps its own water");
    }
    water.transfer(id, base + 4, ReservoirExchange::Input);
    water.advanceTo(1, {}, {}, 0, true);
    EQUAL(water.volume(id), base + 8, "a thin film drains less than one unit");
    CHECK(water.snapshot()->riverStages.contains(reach));
    Reservoirs restored(hydro);
    restored.restore(water.encode());
    for (int i = 2; i <= 600; ++i) restored.advanceTo(i, {}, {}, 0, true);
    // At equilibrium 4/96 of a metre over the sill supplies the return.
    const auto excess = restored.volume(id) - base;
    CHECK(excess >= 137 && excess <= 140);
    CHECK(!restored.snapshot()->riverStages.contains(reach));
    Reservoirs steady(hydro);
    steady.restore(restored.encode());
    CHECK(!steady.snapshot()->riverStages.contains(reach));
    CHECK(steady.clearChannelMouth(mouth));
    steady.advanceTo(601, {}, {}, 0, true);
    CHECK(steady.snapshot()->riverStages.contains(reach));
    steady.advanceTo(1600, {}, {}, 0, true);
    EQUAL(steady.volume(id), base + 13 * WaterUnitsPerBlock,
          "closing the return lets the basin fill");
    CHECK(!steady.snapshot()->riverStages.contains(reach));
}

TEST(hydrology_broken_bank_fills_unloaded_valley) {
    auto world = riverLodScene(32);
    world.hydrology = GeneratedHydrology::build(world, {}, true, false, true);
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
    WaterEditFixture f(world);
    SurfaceSampler terrain(world, f.assets);
    const auto& reach = world.hydrology->riverReaches().front();
    TilePos gate{};
    TilePos upstream{};
    int direction = 0;
    constexpr int Length = 40;
    for (int k = 8; !direction && k < 160; ++k) {
        const int x = terrain.wrapX(reach.spring.tile.x - k);
        for (int side : {-1, 1}) {
            for (int offset = 1; !direction && offset <= 32; ++offset) {
                const int z = reach.spring.tile.y + side * offset;
                const auto river = terrain.waterAt(x, z - side);
                if (river.reach != reach.id || terrain.waterAt(x, z).wet() ||
                    terrain.height(x, z) != river.topTile())
                    continue;
                bool dry = true;
                for (int d = 1; d <= Length; ++d)
                    for (int across = -2; across <= 2; ++across)
                        dry &= !terrain.waterAt(x + across, z + side * d).wet();
                if (!dry) continue;
                gate = {x, river.topTile(), z};
                upstream = {x, river.topTile(), z - side};
                direction = side;
            }
        }
    }
    CHECK(direction);
    const int head = gate.y + 1;
    // Supply the saved height summaries of a formerly dug valley. Only the
    // last bank block is edited in this session. The far valley is never
    // registered with ChunkManager, including during the two-day skip.
    std::map<uint64_t, std::shared_ptr<ColumnEdit>> edits;
    for (int d = 0; d <= Length + 1; ++d)
        for (int across = -3; across <= 3; ++across) {
            const int x = gate.x + across, z = gate.z + d * direction;
            const auto key = editKey(unsigned(x / 16), unsigned(z / 16));
            auto& edit = edits[key];
            if (!edit) {
                edit = std::make_shared<ColumnEdit>();
                edit->waterY.fill(ColumnEdit::GeneratedWater);
                for (int dz = 0; dz < 16; ++dz)
                    for (int dx = 0; dx < 16; ++dx)
                        edit->groundY[ColumnEdit::index(dx, dz)] =
                            terrain.height(int(key >> 32) * 16 + dx,
                                           int(uint32_t(key)) * 16 + dz);
            }
            if (!terrain.waterAt(x, z).wet()) {
                const bool bowl = d > 0 && d <= Length && std::abs(across) <= 2;
                edit->groundY[ColumnEdit::index(x % 16, z % 16)] =
                    bowl ? head - 8 : head;
            }
        }
    EditMap summaries;
    for (const auto& [key, edit] : edits) summaries.emplace(key, edit);
    TerrainEdits saved(std::move(summaries));
    f.chunks.setWaterTerrainEdits(&saved);
    const TilePos valley{gate.x, head - 7, gate.z + Length * direction};
    const Vec2i downstream{upstream.x - 8, upstream.z};
    const auto river = terrain.waterAt(downstream.x, downstream.y);
    CHECK(river.reach == reach.id);
    f.load(gate);
    f.load(upstream);
    const TilePos dryEdit{gate.x, head + 32, gate.z};
    f.load(dryEdit);
    CHECK(f.editor.placeBlock(dryEdit, 1) == EditStatus::Applied);
    CHECK(f.editor.removeBlock(dryEdit) == EditStatus::Applied);
    CHECK(!f.chunks.tileAt(valley.x, valley.y, valley.z));
    CHECK(f.editor.removeBlock(gate) == EditStatus::Applied);
    f.chunks.advanceWater(120);
    CHECK(world.reservoirs->hasBreach(gate));
    const auto snapshot = world.reservoirs->snapshot();
    EQUAL(snapshot->pools.size(), 1u, "one valley lake");
    const auto pool = snapshot->pools.begin()->first;
    const auto volume = world.reservoirs->volume(pool);
    CHECK(volume > 0);
    CHECK(!f.chunks.tileAt(valley.x, valley.y, valley.z));
    SurfaceSampler wet(world, f.assets, nullptr, saved.snapshot(),
                       SurfaceSampler::WaterDetail::Exact, snapshot);
    CHECK(wet.waterAt(valley.x, valley.z).body == pool);
    CHECK(wet.waterAt(downstream.x, downstream.y).height() < river.height());
    Reservoirs uninterrupted(world.hydrology);
    uninterrupted.advanceTo(120);
    EQUAL(uninterrupted.exchanged(ReservoirExchange::River) -
              world.reservoirs->exchanged(ReservoirExchange::River),
          volume, "the new lake receives exactly what the old receiver lost");

    Reservoirs stepped(world.hydrology);
    stepped.restore(world.reservoirs->encode());
    EQUAL(stepped.volume(pool), volume, "saved lake retains its volume");
    for (uint64_t step = 121; step <= 720; ++step) stepped.advanceTo(step);
    f.chunks.advanceWater(720, std::chrono::seconds::zero());
    EQUAL(world.reservoirs->step(), 720u,
          "valley advances without cell replay");
    EQUAL(world.reservoirs->volume(pool), stepped.volume(pool),
          "bulk and one-second splits deliver the same lake volume");
    constexpr uint64_t TwoDays = 2 * 86400;
    f.chunks.advanceWater(TwoDays, std::chrono::seconds::zero());
    EQUAL(world.reservoirs->step(), TwoDays,
          "two-day skip needs no chunk work");
    CHECK(!f.chunks.tileAt(valley.x, valley.y, valley.z));
    wet.setReservoirs(world.reservoirs->snapshot());
    EQUAL(wet.waterAt(valley.x, valley.z).surfaceY, head,
          "valley retains a lake up to the inlet head");
    const TerrainLod::Patch patch{valley.x / 16 * 16, valley.z / 16 * 16, 1};
    const auto mesh = TerrainLod::build(patch, wet, std::atomic_bool{false}, 4);
    CHECK(
        std::any_of(mesh.water.vertices.begin(), mesh.water.vertices.end(),
                    [&](const auto& v) { return v.ny > .9f && v.y == head; }));
    EQUAL(wet.waterAt(downstream.x, downstream.y).height(), river.height(),
          "a full terminal valley stops taking net flow from the river");
    const auto full = world.reservoirs->volume(pool);
    CHECK(f.editor.placeBlock(gate, 1) == EditStatus::Applied);
    f.chunks.advanceWater(TwoDays + 60);
    CHECK(!world.reservoirs->hasBreach(gate));
    EQUAL(world.reservoirs->volume(pool), full,
          "plugging the inlet does not delete the lake it created");
}

TEST(hydrology_editor_seals_spring_and_restores_river) {
    auto world = riverLodScene(32);
    world.hydrology = GeneratedHydrology::build(world, {}, true, false, true);
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
    WaterEditFixture f(world);
    const auto& reach = world.hydrology->riverReaches().front();
    const TilePos mouth{reach.spring.tile.x, reach.spring.rockY + 1,
                        reach.spring.tile.y};
    const TilePos downstream{mouth.x - 24, mouth.y, mouth.z};
    SurfaceSampler s(world, f.assets);
    const auto original = s.waterAt(downstream.x, downstream.z);
    CHECK(original.reach == reach.id);
    f.load(mouth);
    CHECK(f.editor.placeBlock(mouth, 1) == EditStatus::Applied);
    f.chunks.advanceWater(1);
    s.setReservoirs(world.reservoirs->snapshot());
    EQUAL(s.waterAt(downstream.x, downstream.z).height(), original.height(),
          "plugging the spring leaves the water already in the bed");
    f.chunks.advanceWater(7200);
    s.setReservoirs(world.reservoirs->snapshot());
    const auto draining = s.waterAt(downstream.x, downstream.z);
    CHECK(draining.wet() && draining.height() < original.height());
    std::vector<TilePos> surround;
    const int wallX = mouth.x - 2;
    for (int dz = -12; dz <= 12; ++dz) {
        const auto column = s.column(wallX, mouth.z + dz);
        const auto natural =
            world.hydrology->waterAt(wallX, mouth.z + dz, column.surfaceY);
        if (natural.reach != reach.id) continue;
        for (int y = column.surfaceY + 1; y < natural.surfaceY; ++y) {
            const TilePos p{wallX, y, mouth.z + dz};
            f.load(p);
            CHECK(f.editor.placeBlock(p, 1) == EditStatus::Applied);
            surround.push_back(p);
        }
    }
    CHECK(!surround.empty());
    f.chunks.commitWaterEdits();
    CHECK(!world.reservoirs->damAt(reach.id));
    s.setReservoirs(world.reservoirs->snapshot());
    EQUAL(s.waterAt(downstream.x, downstream.z).height(), draining.height(),
          "building around a sealed source must not skip the recession");
    Reservoirs restored(world.hydrology);
    restored.restore(world.reservoirs->encode());
    EQUAL(restored.snapshot()->riverStages.at(reach.id).recessionAge,
          world.reservoirs->snapshot()->riverStages.at(reach.id).recessionAge,
          "save and reload preserve the in-progress drawdown");
    f.chunks.advanceWater(86400);
    s.setReservoirs(world.reservoirs->snapshot());
    CHECK(!s.waterAt(downstream.x, downstream.z).wet());
    for (const auto p : surround)
        CHECK(f.editor.removeBlock(p) == EditStatus::Applied);
    CHECK(f.editor.removeBlock(mouth) == EditStatus::Applied);
    f.chunks.advanceWater(86401);
    s.setReservoirs(world.reservoirs->snapshot());
    CHECK(!s.waterAt(downstream.x, downstream.z).wet());
    f.chunks.advanceWater(86400 + 7200);
    s.setReservoirs(world.reservoirs->snapshot());
    const auto restoring = s.waterAt(downstream.x, downstream.z);
    CHECK(restoring.wet() && restoring.height() < original.height());
    restored.restore(world.reservoirs->encode());
    CHECK(restored.snapshot()->riverStages.at(reach.id) ==
          world.reservoirs->snapshot()->riverStages.at(reach.id));
    s.setReservoirs(restored.snapshot());
    EQUAL(s.waterAt(downstream.x, downstream.z).height(), restoring.height(),
          "save and reload preserve the recovery front");
    f.chunks.advanceWater(2 * 86400);
    s.setReservoirs(world.reservoirs->snapshot());
    EQUAL(s.waterAt(downstream.x, downstream.z).height(), original.height(),
          "water eventually restores the original river");
    CHECK(world.reservoirs->snapshot()->cells.empty());

    const TilePos ordinary{downstream.x, original.topTile(), downstream.z};
    f.load(ordinary);
    CHECK(f.editor.placeBlock(ordinary, 1) == EditStatus::Applied);
    f.chunks.advanceWater(2 * 86400 + 1);
    CHECK(!world.reservoirs->damAt(reach.id));
    CHECK(f.editor.removeBlock(ordinary) == EditStatus::Applied);
    f.chunks.advanceWater(2 * 86400 + 2);
    EQUAL(f.tile(ordinary).liquidLevel, 255, "the ordinary river tile refills");
    CHECK(world.reservoirs->snapshot()->cells.empty());
    CHECK(world.reservoirs->snapshot()->pools.empty());
}

TEST(hydrology_junction_refills_a_cut_after_spring_closes) {
    auto world = riverLodScene(32);
    world.hydrology = GeneratedHydrology::build(world);
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
    WaterEditFixture f(world);
    const auto& branch = world.hydrology->riverReaches().back();
    CHECK(branch.end == GeneratedHydrology::RiverEnd::Confluence);
    const TilePos spring{branch.spring.tile.x, branch.spring.rockY + 1,
                         branch.spring.tile.y};
    SurfaceSampler surface(world, f.assets);
    Reservoirs preview(world.hydrology);
    CHECK(preview.setSpringOpen(branch.id, false));
    preview.advanceTo(86400);
    const auto state = preview.snapshot();
    CHECK(!state->riverStages.at(branch.id).banks.empty());
    std::optional<TilePos> cut;
    for (int dz = -8; dz <= 8 && !cut; ++dz)
        for (int dx = -8; dx <= 8 && !cut; ++dx) {
            const int x = int(world.wrap().wrapTile(branch.outlet.x + dx));
            const int z = branch.outlet.y + dz;
            const auto sample = surface.column(x, z);
            if (sample.water.reach == branch.id &&
                state
                    ->projectStanding(world.hydrology.get(), x, z,
                                      sample.surfaceY, sample.water)
                    .wet())
                cut = TilePos{x, sample.surfaceY, z};
        }
    CHECK(cut);
    f.load(*cut);
    f.load({cut->x, cut->y + 1, cut->z});
    CHECK(f.editor.removeBlock(*cut) == EditStatus::Applied);
    f.load(spring);
    CHECK(f.editor.placeBlock(spring, 1) == EditStatus::Applied);
    f.chunks.advanceWater(86400);
    f.chunks.advanceWater(86420);
    CHECK(f.tile(*cut).liquid == LiquidType::Water);
    CHECK(f.tile(*cut).liquidLevel > 0);

    const auto& main = world.hydrology->riverReaches().front();
    CHECK(preview.setSpringOpen(branch.id, true));
    CHECK(preview.setSpringOpen(main.id, false));
    preview.advanceTo(2 * 86400);
    const auto settled = preview.snapshot();
    CHECK(!settled->riverStages.at(main.id).inlets.empty());
    const auto head = surface.column(main.spring.tile.x, main.spring.tile.y);
    CHECK(!settled
               ->projectStanding(world.hydrology.get(), main.spring.tile.x,
                                 main.spring.tile.y, head.surfaceY, head.water)
               .wet());
    const auto junction = surface.column(branch.outlet.x, branch.outlet.y);
    EQUAL(junction.water.reach, main.id, "the tributary joins the main bed");
    CHECK(settled
              ->projectStanding(world.hydrology.get(), branch.outlet.x,
                                branch.outlet.y, junction.surfaceY,
                                junction.water)
              .wet());
}

TEST(hydrology_junction_refills_plateau_branch) {
    auto world = riverLodScene(32);
    world.regions[32].land_height_m = 425;
    auto hydro = GeneratedHydrology::build(world);
    const auto& main = hydro->riverReaches().front();
    const auto& branch = hydro->riverReaches().back();
    CHECK(branch.end == GeneratedHydrology::RiverEnd::Plateau);
    EQUAL(branch.receiver, 0u, "the outlet has no downhill delivery edge");

    Reservoirs water(hydro);
    CHECK(water.setSpringOpen(branch.id, false));
    water.advanceTo(86400);
    Reservoirs restored(hydro);
    restored.restore(water.encode());
    for (const auto* ledger : {&water, &restored}) {
        const auto snapshot = ledger->snapshot();
        const auto& banks = snapshot->riverStages.at(branch.id).banks;
        CHECK(std::any_of(banks.begin(), banks.end(), [&](const auto& bank) {
            return bank.reach == main.id;
        }));
        const auto [springGround, springWater] =
            hydro->sampleColumn(branch.spring.tile.x, branch.spring.tile.y);
        CHECK(!snapshot
                   ->projectStanding(hydro.get(), branch.spring.tile.x,
                                     branch.spring.tile.y, springGround,
                                     springWater)
                   .wet());
        const auto [outletGround, outletWater] =
            hydro->sampleColumn(branch.outlet.x, branch.outlet.y);
        EQUAL(outletWater.reach, branch.id, "the outlet belongs to the branch");
        CHECK(snapshot
                  ->projectStanding(hydro.get(), branch.outlet.x,
                                    branch.outlet.y, outletGround, outletWater)
                  .wet());
    }

    world.hydrology = hydro;
    world.reservoirs = std::make_shared<Reservoirs>(hydro);
    world.reservoirs->restore(water.encode());
    WaterEditFixture f(world);
    const auto [bed, baseline] =
        hydro->sampleColumn(branch.outlet.x, branch.outlet.y);
    const TilePos pocket{branch.outlet.x, bed + 1, branch.outlet.y};
    const auto backwater = world.reservoirs->snapshot()->projectStanding(
        hydro.get(), pocket.x, pocket.z, bed, baseline);
    const auto fill = backwater.fillAt(pocket.y, bed);
    CHECK(fill > 1);
    f.load(pocket);
    EQUAL(world.reservoirs->creditLocal(pocket, 1, ReservoirExchange::Input), 1,
          "credit a residual parcel");
    EQUAL(f.tile(pocket).liquidLevel, fill,
          "a small local parcel leaves the projected water continuous");
    EQUAL(world.reservoirs->snapshot()->cells.fill(pocket), 1,
          "the local parcel stays in the ledger");

    CHECK(water.setSpringOpen(main.id, false));
    water.advanceTo(2 * 86400);
    restored.restore(water.encode());
    CHECK(restored.snapshot()->riverStages.at(branch.id).banks.empty());
}

TEST(hydrology_junction_backwater_tapers_into_deep_bed) {
    ReservoirSnapshot snapshot;
    constexpr int Ground = 399, Top = 408, Period = 1024;
    const WaterSurface river{Top, 0, 1, {1, 0}, false, 255, 8};
    auto& stage = snapshot.riverStages[river.reach];
    stage.receding = true;
    stage.recessionAge = 64800;
    stage.banks.push_back({{0, 40}, Top * 255, 2});
    stage.periodX = Period;
    int previous = Top * 255;
    for (int offset = 0; offset <= 32; ++offset) {
        const auto surface = snapshot.projectStanding(
            nullptr, (Period - offset) % Period, 40, Ground, river);
        const int top = surface.wet()
                            ? surface.topTile() * 255 + surface.topFill
                            : (Ground + 1) * 255;
        CHECK(top <= previous && previous - top < 255);
        if (offset && surface.wet())
            CHECK(surface.flow.x < 0 && surface.flow.y == 0);
        if (offset == 31) {
            EQUAL(surface.topTile(), Ground + 1,
                  "the last wet cell sits on the bed");
            CHECK(surface.topFill > 0 && surface.topFill < 255);
        }
        previous = top;
    }
    EQUAL(previous, (Ground + 1) * 255,
          "the taper meets the bed across the seam");
}

TEST(hydrology_bed_fast_seam_edit_stays_dry_on_reload) {
    World world;
    world.width = world.height = 2;
    world.generatorVersion = WorldMeta::IceGraveVersion;
    world.genSettings = WorldGenSettings::fromSeed(77);
    world.min_temp_c = -40;
    world.regions.resize(4);
    for (size_t i = 0; i < world.regions.size(); ++i) {
        auto& region = world.regions[i];
        region = test::regionAt(330);
        region.coord = {unsigned(i % 2), unsigned(i / 2)};
        region.land = LandType::DEEP_WATER;
        region.addFeature(FeatureMask::ICE_GRAVE);
    }
    world.hydrology = GeneratedHydrology::build(world, {}, false);
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
    WaterEditFixture f(world, true);
    TerrainEdits edits;
    TerrainEditTracker tracker(f.chunks, edits);
    tracker.watch(f.editor);
    f.chunks.setWaterTerrainEdits(&edits);

    struct IceTerrain final : surface_ice::Terrain {
        explicit IceTerrain(ChunkManager& chunks) : chunks(chunks) {}
        std::optional<surface_ice::Column> column(int x, int z) const override {
            if (const auto water = chunks.projectedWaterAt(x, z))
                return surface_ice::Column{water->first, water->second};
            return std::nullopt;
        }
        std::optional<tile_geometry::CellGeometry> cell(
            TilePos p) const override {
            return chunks.rawCellGeometryAt(p);
        }
        int wrapZ(int z) const override { return chunks.canonicalTileZ(z); }
        bool inBounds(int x, int z) const override { return x >= 0 && z >= 0; }
        int maxY() const override { return WORLD_HEIGHT_Y; }
        ChunkManager& chunks;
    } iceTerrain(f.chunks);

    constexpr int x = 32;
    const int lastZ = world.wrap().depth - 1;
    const auto [ground, generated] = world.hydrology->sampleColumn(x, 0);
    CHECK(generated.body == GeneratedHydrology::Sea);
    const int top = generated.topTile();
    CHECK(top > ground + 3);
    const TilePos north{x, top, 0}, south{x, top, lastZ};
    f.load({x, 0, 0});
    f.load({x, 0, lastZ});
    f.load(north);
    f.load(south);
    EQUAL(f.tile(north).block_id, 2, "north waterline is generated ice");
    EQUAL(f.tile(south).block_id, 2, "south waterline is generated ice");
    EQUAL(f.chunks.tileAt(x, top, -1), &f.tile(south),
          "collision voxels wrap north to south");
    EQUAL(f.chunks.tileAt(x, top, lastZ + 1), &f.tile(north),
          "collision voxels wrap south to north");

    auto& water = *world.reservoirs;
    surface_ice::Simulation simulation;
    const auto warm = [](int, int, double, double) { return 20.f; };
    const auto assertQuiet = [&](uint64_t step) {
        f.chunks.advanceWater(step);
        EQUAL(f.chunks.lastWaterWorkStats().flowCells, size_t(0),
              "frozen core has no local flow");
        EQUAL(f.chunks.lastWaterWorkStats().pendingSurveys, size_t(0),
              "no cut is fed by the generated ice");
        const auto stats = simulation.update(water, iceTerrain, warm,
                                             double(step), 1., x, 0, 2);
        EQUAL(stats.visited, size_t(0), "no seasonal water to advance");
        CHECK(water.snapshot()->surfaceIce.empty());
        CHECK(water.snapshot()->cells.empty());
    };
    assertQuiet(1);
    for (int z : {-1, 0})
        for (int y = top; y >= top - 2; --y) {
            f.load({x, y, f.chunks.canonicalTileZ(z)});
            CHECK(f.editor.removeBlock({x, y, z}) == EditStatus::Applied);
        }
    assertQuiet(2);
    tracker.update();

    for (const auto p : {north, south}) {
        const ChunkCoord slab{unsigned(p.x / Chunk::SIZE_X),
                              unsigned(p.y / Chunk::SIZE_Y),
                              unsigned(p.z / Chunk::SIZE_Z)};
        const auto blob = std::make_shared<const Bytes>(
            chunk_codec::encode(*f.chunks.getChunk(slab)));
        f.chunks.unregister(slab);
        f.load(p, blob);
        CHECK(f.tile(p).isAir());
        CHECK(!f.chunks.projectedWaterAt(p.x, p.z)->second.wet());
    }
    assertQuiet(3);

    auto snow = std::make_shared<snow::polar::SurfaceSnapshot>();
    snow->block = 3;
    snow->iceBlock = 2;
    snow->initialPacks = false;
    SurfaceSampler lod(world, f.assets);
    lod.setSnow(snow);
    lod.setEdits(edits.snapshot());
    for (int z : {-1, 0}) {
        CHECK(!lod.waterAt(x, z).wet());
        EQUAL(lod.exteriorHeight(x, z), float(top - 2),
              "LOD shows the edited ice floor on both sides of the seam");
    }
}

TEST(hydrology_editor_reopens_saved_cut) {
    auto world = basinWorld();
    world.hydrology = GeneratedHydrology::build(world, {}, false);
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
    WaterEditFixture f(world);
    const auto site = center(First);
    const auto [ground, baseline] =
        world.hydrology->sampleColumn(site.x, site.y);
    CHECK(baseline.body > GeneratedHydrology::Sea);
    const TilePos cut{site.x, ground, site.y};
    const TilePos source{site.x, ground + 1, site.y};
    const ChunkCoord c{unsigned(cut.x / 16), unsigned(cut.y / 16),
                       unsigned(cut.z / 16)};
    f.load(cut);
    f.load(source);
    CHECK(f.editor.removeBlock(cut) == EditStatus::Applied);
    auto saved = *f.chunks.getChunk(c);
    // Simulate a slab saved before reservoir eligibility was recorded.
    saved.projectsWater = false;
    for (auto& plane : saved.tiles)
        for (auto& row : plane)
            for (auto& tile : row) tile.waterOrigin = WaterOrigin::Independent;
    f.chunks.unregister(c);
    f.load(cut, std::make_shared<const Bytes>(chunk_codec::encode(saved)));
    CHECK(!f.chunks.getChunk(c)->projectsWater);
    CHECK(f.tile(cut).isAir());
    f.chunks.advanceWater(1);
    CHECK(f.tile(cut).waterOrigin == WaterOrigin::Local);
    CHECK(f.tile(cut).liquidLevel > 0);
}

TEST(hydrology_time_speed_consumes_the_same_water_steps) {
    constexpr uint64_t End = 360;
    constexpr auto Unlimited = std::chrono::steady_clock::duration::max();
    const auto run = [&](double speed) {
        auto world = riverLodScene(32);
        world.hydrology = GeneratedHydrology::build(world);
        world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
        WaterEditFixture f(world);
        const auto site = world.hydrology->riverReaches().front().spring.tile;
        const auto [ground, baseline] =
            world.hydrology->sampleColumn(site.x, site.y);
        CHECK(baseline.reach);
        f.load({site.x, ground + 1, site.y});
        for (int y = ground; y >= ground - 20; --y) {
            const TilePos cut{site.x, y, site.y};
            f.load(cut);
            CHECK(f.editor.removeBlock(cut) == EditStatus::Applied);
        }

        WorldClock clock;
        clock.setOfflineSpeed(speed);
        uint64_t target = 0;
        for (int frame = 0; frame < 2000 && target < End; ++frame) {
            clock.advance(1.0 / 60);
            target = std::min(End, uint64_t(clock.days() * 86400));
            const auto before = world.reservoirs->step();
            const auto budget =
                speed >= 720 ? std::chrono::seconds::zero() : Unlimited;
            f.chunks.advanceWater(target, budget);
            CHECK(world.reservoirs->step() - before <=
                  ChunkManager::MaxWaterStepsPerUpdate);
        }
        EQUAL(target, End, "every clock reaches the same target");
        if (speed >= 720) CHECK(world.reservoirs->step() < End);
        if (speed == 7200)
            EQUAL(
                world.reservoirs->step(), 1u,
                "high speed leaves pending water time instead of skipping it");
        // Catch up at a fixed clock reading, without accruing any more time.
        for (uint64_t frame = 0; frame < End && world.reservoirs->step() < End;
             ++frame)
            f.chunks.advanceWater(target, Unlimited);
        EQUAL(world.reservoirs->step(), End, "pending time is processed");
        CHECK(f.tile({site.x, ground - 20, site.y}).isLiquid());
        const auto unchanged = world.reservoirs->revision();
        f.chunks.advanceWater(target, Unlimited);
        EQUAL(world.reservoirs->revision(), unchanged,
              "no water steps without elapsed game time or a backlog");
        // Includes per-cell fills, basin storage, and the river volume ledger.
        return world.reservoirs->encode();
    };
    const auto normal = run(1);
    CHECK(run(60) == normal);
    CHECK(run(720) == normal);
    CHECK(run(7200) == normal);
}

TEST(hydrology_basin_survey_admits_in_sections_and_stops_at_walls) {
    constexpr int W = 32, H = 12, Head = 20;
    std::vector<int> floors(size_t(W) * H, 30);
    const auto set = [&](int x, int z, int y) { floors[z * W + x] = y; };
    // A downhill corridor from the opening.
    for (int x = 2; x <= 10; ++x)
        for (int z = 4; z <= 8; ++z) set(x, z, x < 4 ? 10 : 9);
    for (int x = 11; x <= 18; ++x)
        for (int z = 4; z <= 8; ++z) set(x, z, 9);
    // A wall above the head seals a low yard behind it.
    for (int z = 0; z < H; ++z) set(19, z, 25);
    for (int x = 20; x < 28; ++x)
        for (int z = 0; z <= 3; ++z) set(x, z, 8);
    // A lower hollow is reachable only over a saddle above the corridor.
    for (int x = 19; x < 28; ++x)
        for (int z = 5; z <= 6; ++z) set(x, z, x == 19 ? 15 : 5);
    const auto floor = [&](Vec2i p) -> std::optional<int> {
        if (p.x < 0 || p.x >= W || p.y < 0 || p.y >= H) return {};
        return floors[p.y * W + p.x];
    };

    // Inlet first, then the bowl. Seven fresh samples per update forces the
    // basin to be admitted in sections.
    Reservoirs::BasinSurvey survey({2, 6}, Head, 0, floor, true, false);
    int steps = 0;
    while (!survey.finished()) {
        const auto before = survey.samples();
        survey.step(7);
        CHECK(survey.samples() - before <= 7);
        ++steps;
    }
    EQUAL(int(survey.status()), int(Reservoirs::BasinSurvey::Status::Complete),
          "the basin is certified");
    CHECK(steps > 1);
    CHECK(!survey.route().empty());
    bool yard = false, hollow = false;
    for (const auto& column : survey.survey().columns) {
        if (column.tile.x >= 20 && column.tile.y <= 3) yard = true;
        if (column.tile.x >= 20 && column.tile.y >= 5 && column.tile.y <= 6) {
            hollow = true;
            EQUAL(column.floor, 5, "the hollow floor is admitted");
            EQUAL(column.sill, 15, "it fills only after the saddle is reached");
        }
    }
    CHECK(!yard);
    CHECK(hollow);

    // A survey that cannot verify its frontier must not invent a basin.
    const auto unknown = [&](Vec2i p) -> std::optional<int> {
        if (p.x >= 19) return {};
        return floor(p);
    };
    Reservoirs::BasinSurvey stopped({2, 6}, Head, 0, unknown, false, false);
    while (!stopped.finished()) stopped.step(64);
    EQUAL(int(stopped.status()), int(Reservoirs::BasinSurvey::Status::Failed),
          "an unverified frontier is rejected");
}

TEST(hydrology_incremental_survey_discards_on_plug) {
    auto world = basinWorld();
    world.hydrology = GeneratedHydrology::build(world, {}, false);
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
    WaterEditFixture f(world);
    auto& water = *world.reservoirs;
    const auto site = center(First);
    const auto [ground, lake] = world.hydrology->sampleColumn(site.x, site.y);
    CHECK(lake.body > GeneratedHydrology::Sea);
    const TilePos cut{site.x, ground, site.y};
    const TilePos source{site.x, ground + 1, site.y};
    f.load(cut);
    f.load(source);

    ChunkManager::WaterWorkLimits limits;
    limits.surveySites = 1;
    limits.surveySamples = 4;
    limits.surveyTraceCells = 64;
    limits.flowCells = 64;
    limits.drainCells = 64;
    f.chunks.setWaterWorkLimits(limits);
    CHECK(f.editor.removeBlock(cut) == EditStatus::Applied);
    f.chunks.advanceWater(1);
    CHECK(f.chunks.lastWaterWorkStats().surveySamples <= limits.surveySamples);

    // Plug before any further frame can resolve the retained frontier. The
    // small local debit already made is not a new breach.
    const auto stuck = water.volume(lake.body);
    water.clearLocal(cut);
    CHECK(f.editor.placeBlock(cut, 1) == EditStatus::Applied);
    f.chunks.commitWaterEdits();
    EQUAL(f.chunks.pendingWaterSurveys(), 0u, "the plug discards the survey");
    CHECK(!water.hasBreach(cut));
    EQUAL(water.channelCount(), 0u, "no channel was certified");
    for (uint64_t step = 2; step <= 40; ++step) f.chunks.advanceWater(step);
    EQUAL(water.volume(lake.body), stuck,
          "stale survey work cannot keep draining the lake");

    EQUAL(f.chunks.pendingWaterSurveys(), 0u,
          "the plugged mouth leaves no work behind");
}

TEST(hydrology_two_breaches_progress_and_pond_idles) {
    auto world = basinWorld();
    world.hydrology = GeneratedHydrology::build(world, {}, false);
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
    WaterEditFixture f(world);
    auto& water = *world.reservoirs;
    struct Site {
        TilePos cut;
        uint32_t body;
        WaterVolume before;
    };
    std::vector<Site> sites;
    for (const int region : {First, Second}) {
        const auto site = center(region);
        const auto [ground, lake] =
            world.hydrology->sampleColumn(site.x, site.y);
        CHECK(lake.body > GeneratedHydrology::Sea);
        const TilePos cut{site.x, ground, site.y};
        f.load(cut);
        f.load({site.x, ground + 1, site.y});
        sites.push_back({cut, lake.body, water.volume(lake.body)});
        CHECK(f.editor.removeBlock(cut) == EditStatus::Applied);
    }

    ChunkManager::WaterWorkLimits limits;
    limits.surveySites = 2;
    limits.surveySamples = 24;
    f.chunks.setWaterWorkLimits(limits);
    uint64_t step = 0;
    for (int i = 0; i < 200; ++i) f.chunks.advanceWater(++step);
    EQUAL(f.chunks.pendingWaterSurveys(), 0u,
          "both simultaneous surveys finish");
    for (const auto& site : sites) {
        CHECK(water.volume(site.body) < site.before);
        CHECK(water.hasBreach(site.cut) || !water.snapshot()->pools.empty() ||
              !water.snapshot()->cells.empty());
    }
    // No active local front remains once the receiving hollows settle.
    for (int i = 0; i < 40 && water.hasActiveLocalWater(); ++i)
        f.chunks.flowWater(1024);
    CHECK(!water.hasActiveLocalWater());
    EQUAL(f.chunks.flowWater(512), 0u, "a settled pond idles the flow queue");
}

TEST(hydrology_water_time_budget_and_coarse_fast_forward) {
    auto world = basinWorld();
    world.hydrology = GeneratedHydrology::build(world, {}, false);
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
    WaterEditFixture f(world);
    f.chunks.advanceWater(1000, std::chrono::seconds::zero());
    EQUAL(world.reservoirs->step(), 1000u,
          "a coarse-only world does not accrue cell simulation backlog");
    const auto site = center(First);
    const TilePos cut{
        site.x, world.hydrology->sampleColumn(site.x, site.y).first, site.y};
    f.load(cut);
    CHECK(f.editor.removeBlock(cut) == EditStatus::Applied);
    f.chunks.advanceWater(1100, std::chrono::seconds::zero());
    EQUAL(world.reservoirs->step(), 1001u,
          "a spent real-time budget still makes one whole step of progress");
    Reservoirs reloaded(world.hydrology);
    reloaded.restore(world.reservoirs->encode());
    EQUAL(reloaded.step(), 1001u, "save retains only the time simulated");
    f.chunks.advanceWater(2000, std::chrono::steady_clock::duration::max());
    EQUAL(world.reservoirs->step(),
          1001u + ChunkManager::MaxWaterStepsPerUpdate,
          "active water retains the rest of a large jump");
    while (world.reservoirs->step() < 2000)
        f.chunks.advanceWater(2000, std::chrono::steady_clock::duration::max());
}

TEST(hydrology_cavern_fills_up_from_submerged_tunnel) {
    constexpr uint64_t End = 96;
    for (const bool fast : {false, true}) {
        auto world = basinWorld();
        world.hydrology = GeneratedHydrology::build(world, {}, false);
        world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
        WaterEditFixture f(world);
        auto& water = *world.reservoirs;
        const auto site = center(First);
        const auto [bed, lake] = world.hydrology->sampleColumn(site.x, site.y);
        const TilePos source{site.x, bed + 1, site.y};
        const int bottom = bed - 4;
        const int exitX = site.x + 1;
        f.load(source);
        const auto dig = [&](TilePos p) {
            f.load(p);
            CHECK(f.editor.removeBlock(p) == EditStatus::Applied);
        };
        for (int y = bottom; y <= bed; ++y) dig({site.x, y, site.y});
        for (int y = bottom; y <= bed - 2; ++y) dig({exitX, y, site.y});
        const TilePos ceiling{exitX, bed - 1, site.y};
        CHECK(f.tile(ceiling).isSolid());
        const auto before = water.volume(lake.body);
        if (fast) {
            WorldClock clock;
            clock.setOfflineSpeed(7200);
            clock.advance(1.0 / 60);
            const auto target =
                std::min(End, uint64_t(clock.days() * 86400));
            while (water.step() < target)
                f.chunks.advanceWater(
                    target, std::chrono::steady_clock::duration::max());
        } else {
            for (uint64_t step = 1; step <= End; ++step)
                f.chunks.advanceWater(step);
        }
        for (int y = bottom; y <= bed - 2; ++y)
            EQUAL(int(f.tile({exitX, y, site.y}).liquidLevel), 255,
                  "the cavern fills above its submerged entrance at y=" +
                      std::to_string(y) +
                      (fast ? " in bulk" : " in fixed steps"));
        CHECK(f.tile(ceiling).isSolid());
        EQUAL(before - water.volume(lake.body) +
                  water.exchanged(ReservoirExchange::Input),
              8 * WaterUnitsPerBlock,
              "the lake pays only for confirmed receiving volume");
    }
}

TEST(hydrology_split_lake_drains_channel_at_7200) {
    auto world = basinWorld();
    world.hydrology = GeneratedHydrology::build(world, {}, false);
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
    auto& water = *world.reservoirs;
    WaterEditFixture f(world);
    const Vec2i site = center(First);
    const auto [ground, lake] = world.hydrology->sampleColumn(site.x, site.y);
    CHECK(lake.body > GeneratedHydrology::Sea && lake.depth(ground) > 0);
    // Open a receiving tunnel below the lake, then wall off the 5x5 section
    // once the original lake has already started feeding the outlet.
    const TilePos mouth{site.x, ground, site.y};
    std::vector<TilePos> wall;
    int floor = ground;
    for (int dz = -3; dz <= 3; ++dz)
        for (int dx = -3; dx <= 3; ++dx) {
            const int x = site.x + dx, z = site.y + dz;
            const auto [bed, s] = world.hydrology->sampleColumn(x, z);
            EQUAL(s.body, lake.body, "wall is inside the original lake");
            floor = std::min(floor, bed);
            for (int y = bed; y < lake.surfaceY; ++y) {
                const TilePos p{x, y, z};
                f.load(p);
                if (y > bed && (std::abs(dx) == 3 || std::abs(dz) == 3))
                    wall.push_back(p);
            }
        }
    const int tunnelY = floor - 8;
    const auto dig = [&](TilePos p) {
        f.load(p);
        CHECK(f.editor.removeBlock(p) == EditStatus::Applied);
    };
    for (int y = ground - 1; y > tunnelY; --y) dig({site.x, y, site.y});
    for (int i = 0; i < 160; ++i)
        for (int dz = 0; dz < 5; ++dz) dig({site.x + i, tunnelY, site.y + dz});
    dig(mouth);
    const auto original = water.volume(lake.body);
    f.chunks.advanceWater(1);
    CHECK(water.snapshot()->pools.empty());
    const auto before = water.volume(lake.body);
    CHECK(before < original);
    CHECK(!f.tile({site.x + 8, tunnelY, site.y}).isLiquid());
    for (const auto p : wall)
        CHECK(f.editor.placeBlock(p, 1) == EditStatus::Applied);
    f.chunks.commitWaterEdits();
    const auto split = water.snapshot();
    EQUAL(split->pools.size(), 1u, "the wall creates a separate reservoir");
    const auto id = split->pools.begin()->first;
    EQUAL(split->pools.at(id).footprint->columns.size(), 25u,
          "only the enclosed 5 by 5 is detached");
    const auto initial = water.volume(id);
    EQUAL(water.volume(lake.body) + initial, before,
          "splitting moves existing water rather than creating it");

    WorldClock clock;
    clock.setOfflineSpeed(7200);
    clock.advance(1.0 / 60);
    const uint64_t target = uint64_t(clock.days() * 86400);
    CHECK(target > ChunkManager::MaxWaterStepsPerUpdate);
    f.chunks.advanceWater(target, std::chrono::seconds::zero());
    EQUAL(water.step(), 2u, "a single fixed step fits the zero frame budget");
    while (water.step() < target)
        f.chunks.advanceWater(target,
                              std::chrono::steady_clock::duration::max());
    CHECK(water.volume(id) < initial);
    CHECK(water.snapshot()->pools.at(id).level <= mouth.y);
    CHECK(f.tile({site.x + 8, tunnelY, site.y}).isLiquid());
    EQUAL(water.exchanged(ReservoirExchange::Input), 0,
          "isolated lake receives no automatic refill");
    EQUAL(water.volume(lake.body), before - initial,
          "the cut cannot draw from the other side of the wall");
    WaterVolume delivered = 0;
    water.snapshot()->cells.forEach(
        [&](TilePos, uint8_t fill) { delivered += fill; });
    EQUAL(delivered + water.volume(id),
          initial + original - before +
              water.exchanged(ReservoirExchange::Evaporation),
          "the fast-forward keeps all the drained water in the channel");
    Reservoirs restored(world.hydrology);
    restored.restore(water.encode());
    EQUAL(restored.volume(id), water.volume(id),
          "the isolated volume survives reload");
    CHECK(!restored.snapshot()
               ->projectStanding(world.hydrology.get(), site.x, site.y, ground,
                                 lake)
               .wet());
}

TEST(hydrology_reopens_detached_lake_on_reload) {
    auto world = basinWorld();
    world.hydrology = GeneratedHydrology::build(world, {}, false);
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
    auto& water = *world.reservoirs;
    WaterEditFixture f(world);
    const auto site = center(First);
    const auto [bed, lake] = world.hydrology->sampleColumn(site.x, site.y);
    const TilePos pocket{site.x, bed + 1, site.y};
    const TilePos cut{site.x, bed, site.y};
    const TilePos landing{site.x, bed - 1, site.y};
    const ChunkCoord pocketChunk{unsigned(pocket.x / Chunk::SIZE_X),
                                 unsigned(pocket.y / Chunk::SIZE_Y),
                                 unsigned(pocket.z / Chunk::SIZE_Z)};
    std::optional<TilePos> gate;
    for (const auto d :
         std::array<Vec2i, 4>{{{-1, 0}, {1, 0}, {0, -1}, {0, 1}}}) {
        const int x = site.x + d.x, z = site.y + d.y;
        const auto [ground, neighbor] = world.hydrology->sampleColumn(x, z);
        EQUAL(neighbor.body, lake.body, "the wall is inside the lake");
        for (int y = ground + 1; y < lake.surfaceY; ++y) {
            const TilePos p{x, y, z};
            f.load(p);
            CHECK(f.editor.placeBlock(p, 1) == EditStatus::Applied);
            if (!gate && y == pocket.y &&
                x / Chunk::SIZE_X == int(pocketChunk.x) &&
                z / Chunk::SIZE_Z == int(pocketChunk.z))
                gate = p;
        }
    }
    CHECK(gate);
    f.load(pocket);
    f.load(cut);
    CHECK(f.editor.removeBlock(cut) == EditStatus::Applied);
    f.chunks.advanceWater(1);
    const auto detached = water.snapshot();
    EQUAL(detached->pools.size(), 1u, "sealed water detaches");
    const auto body = detached->pools.begin()->first;
    const auto parentBefore = water.volume(lake.body);
    const auto pocketBefore = water.volume(body);
    CHECK(pocketBefore > 0);

    // A restored slab may open onto a saved compartment before the next
    // simulation step. The stored volume must follow the loaded geometry.
    CHECK(f.editor.removeBlock(*gate) == EditStatus::Applied);
    const auto blob = std::make_shared<const Bytes>(
        chunk_codec::encode(*f.chunks.getChunk(pocketChunk)));
    f.chunks.unregister(pocketChunk);
    f.load(pocket, blob);
    f.chunks.commitWaterEdits();
    CHECK(water.snapshot()->pools.empty());
    EQUAL(water.volume(lake.body), parentBefore + pocketBefore,
          "reopening returns the remaining water to the lake");
    EQUAL(int(f.tile(pocket).liquidLevel), 255,
          "the lake projects water into the old footprint");
    f.load(landing);
    CHECK(f.editor.removeBlock(landing) == EditStatus::Applied);
    f.chunks.advanceWater(8);
    EQUAL(int(f.tile(landing).liquidLevel), 255,
          "the reopened lake supplies the receiving hole");

    Reservoirs restored(world.hydrology);
    restored.restore(water.encode());
    CHECK(restored.snapshot()->pools.empty());
    EQUAL(restored.volume(lake.body), water.volume(lake.body),
          "the joined volume survives saving");
}

TEST(hydrology_river_fractional_top_matches_detail) {
    auto world = riverLodScene(32);
    world.hydrology = GeneratedHydrology::build(world, {}, true, true, true);
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
    WaterEditFixture f(world);
    const auto head = world.hydrology->riverReaches().front().spring.tile;
    SurfaceSampler surface(world, f.assets);
    bool checkedBank = false;
    for (int i = 4; i < 18; ++i) {
        const auto s = surface.waterAt(head.x - i, head.y);
        if (!s.reach) continue;
        CHECK(s.topFill > 0 && s.topFill < 255);
        CHECK(s.flow.x != 0 || s.flow.y != 0);
        const TilePos p{head.x - i, s.topTile(), head.y};
        int low = 255, high = 0;
        for (int second = 0; second < 8; ++second) {
            const int fill = s.surfaceFill(p.x + .5f, p.z + .5f, float(second));
            low = std::min(low, fill);
            high = std::max(high, fill);
        }
        CHECK(high - low >= 5);
        f.load(p);
        EQUAL(f.tile(p).liquidLevel, s.topFill,
              "the loaded top matches the terrain water sampler");
        ReservoirSnapshot reduced;
        reduced.riverStages[s.reach].percent = 99;
        const int centerGround = surface.height(p.x, p.z);
        const auto centerStage =
            reduced.projectStanding(nullptr, p.x, p.z, centerGround, s);
        for (int dz = -8; dz <= 8; ++dz) {
            const auto bank = surface.waterAt(p.x, p.z + dz);
            const int bankGround = surface.height(p.x, p.z + dz);
            if (bank.reach != s.reach || bank.surfaceY != s.surfaceY ||
                bankGround <= centerGround)
                continue;
            // This headwater stretch has a flat longitudinal grade.
            EQUAL(bank.topFill, s.topFill,
                  "cross-channel bed depth does not tilt the water surface");
            const auto bankStage = reduced.projectStanding(
                nullptr, p.x, p.z + dz, bankGround, bank);
            EQUAL(bankStage.height(), centerStage.height(),
                  "reduced flow lowers both sides of the river equally");
            checkedBank = true;
        }
    }
    CHECK(checkedBank);
}

TEST(hydrology_thin_films_park_until_evaporation) {
    Reservoirs water(nullptr);
    auto access = [](TilePos) { return Reservoirs::CellAccess::Open; };
    for (int i = 0; i < 200; ++i)
        water.creditLocal({i, 0, 0}, 1, ReservoirExchange::Input);
    CHECK(water.hasActiveLocalWater());
    // One sweep finds nowhere lower to go and parks every thin film instead
    // of revisiting it on every one-second budget step.
    water.flow(512, access, 0, {});
    CHECK(!water.hasActiveLocalWater());
    CHECK(water.snapshot()->cells.size() == 200);
    water.advanceTo(301, {}, access, 0);
    water.flow(512, access, 0, {});
    CHECK(water.snapshot()->cells.empty());
    CHECK(!water.hasActiveLocalWater());
}

TEST(hydrology_standing_body_never_raises_a_local_column) {
    ReservoirSnapshot snapshot;
    constexpr uint32_t body = 0x40000001u;
    const WaterSurface natural{500, body};
    // A drained wetland keeps one representative level for its whole mosaic.
    // A pool on lower ground must stay at its own waterline instead of being
    // filled up to a level taken from a higher pool.
    snapshot.levels[body] = 510;
    snapshot.surfaceFills[body] = 100;
    const auto raised = snapshot.projectStanding(nullptr, 0, 0, 470, natural);
    EQUAL(raised.surfaceY, natural.surfaceY,
          "a body level cannot raise a column above its generated waterline");
    EQUAL(int(raised.topFill), int(natural.topFill),
          "a capped column keeps its own resting fill");
    snapshot.levels[body] = 480;
    const auto lowered = snapshot.projectStanding(nullptr, 0, 0, 470, natural);
    EQUAL(lowered.surfaceY, 480, "the body level still lowers the column");
    EQUAL(int(lowered.topFill), 100,
          "the receding top carries the body's fill");
}

TEST(hydrology_natural_marsh_bank_does_not_drain) {
    World world{};
    world.width = world.height = 5;
    world.genSettings.width = world.genSettings.height = 5;
    world.genSettings.height_seed = 1234;
    world.genSettings.humidity_seed = 1235;
    world.genSettings.temperature_seed = 1236;
    world.genSettings.feature_seed = 5678;
    // The version before the closed-rim shape still has marsh pockets; the
    // shoreline guard must keep an untouched bank from draining them.
    world.generatorVersion = WorldMeta::LandformsVersion;
    world.regions.resize(25);
    for (int z = 0; z < 5; ++z)
        for (int x = 0; x < 5; ++x) {
            auto& region = world.regions[z * 5 + x];
            region = test::regionAt(SEA_LEVEL_Y + 60);
            region.coord = {unsigned(x), unsigned(z)};
            region.land = LandType::PLAINS;
            region.vegetation = VegetationType::FOREST;
            region.humidity = .8f;
            region.temperature_c = 18;
        }
    world.regions[12].addFeature(FeatureMask::MARSH);
    world.hydrology = GeneratedHydrology::build(world);
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);

    int px = -1, pz = -1, py = -1;
    WaterSurface pocket;
    for (int z = 2 * TerrainTuning::RegionZ;
         z < 3 * TerrainTuning::RegionZ && px < 0; ++z)
        for (int x = 2 * TerrainTuning::RegionX;
             x < 3 * TerrainTuning::RegionX && px < 0; ++x) {
            const auto water = world.hydrology->waterAt(x, z);
            if (water.wet() && water.body >= landforms::LandmarkBodyBase) {
                px = x;
                pz = z;
                py = water.surfaceY - 1;
                pocket = water;
            }
        }
    CHECK(px >= 0);
    WaterEditFixture f(world);
    for (int dy = -2; dy <= 1; ++dy) f.load({px, py + dy * Chunk::SIZE_Y, pz});
    const auto before = world.reservoirs->volume(pocket.body);
    f.chunks.advanceWater(1);
    f.chunks.advanceWater(2);
    CHECK(world.reservoirs->snapshot()->cells.empty());
    EQUAL(world.reservoirs->volume(pocket.body), before,
          "a natural marsh bank does not drain its pocket");
}

TEST(hydrology_partial_lake_edge_generates_liquid) {
    auto world = basinWorld();
    world.generatorVersion = WorldMeta::GeneratorVersion;
    world.hydrology = GeneratedHydrology::build(world, {}, false);
    test::Assets assets;
    const auto data = TerrainNeighborhood::capture(world, {3, 4}, assets);
    TerrainSampler sampler(data);
    int firstX = -1, firstZ = -1, firstY = -1;
    for (unsigned cz = 26; cz < 46 && firstX < 0; ++cz)
        for (unsigned cx = 18; cx < 38 && firstX < 0; ++cx) {
            const auto columns = sampler.columns(cx, cz);
            for (int z = 0; z < Chunk::SIZE_Z && firstX < 0; ++z)
                for (int x = 0; x < Chunk::SIZE_X && firstX < 0; ++x) {
                    const auto& c = columns.columns[z * Chunk::SIZE_X + x];
                    const double h = c.water.height();
                    if (!c.water.wet() || !c.groundShape.code() ||
                        !(h > c.surface_y && h < c.surface_y + 1.0))
                        continue;
                    firstX = int(cx) * Chunk::SIZE_X + x;
                    firstZ = int(cz) * Chunk::SIZE_Z + z;
                    firstY = c.surface_y;
                }
        }
    CHECK(firstX >= 0);
    const auto columns = sampler.columns(firstX / 16, firstZ / 16);
    Chunk chunk;
    const std::vector<RegionLayer> layers = {
        {RegionLayerType::Rock, 1, 2048, 0, 0, 1}};
    const unsigned cy = firstY / Chunk::SIZE_Y;
    LocationGenerator{}.generateChunk(
        chunk, {unsigned(firstX / 16), cy, unsigned(firstZ / 16)}, {},
        world.regions[4 * world.width + 3], layers, {}, &columns);
    const auto& tile = chunk.tiles[firstZ % 16][firstY % 16][firstX % 16];
    CHECK(tile.block_id != 0);
    CHECK(tile.liquid == LiquidType::Water);
    CHECK(tile.liquidLevel > 0);

    // The streamed chunk path reconciles the same cell with the reservoir
    // ledger; the generated partial water must survive it.
    world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
    WaterEditFixture fixture(world);
    fixture.load({firstX, firstY, firstZ});
    const auto* streamed = fixture.chunks.tileAt(firstX, firstY, firstZ);
    CHECK(streamed);
    CHECK(streamed->liquid == LiquidType::Water);
    CHECK(streamed->liquidLevel > 0);

    // The partial cell must reach the rendered water, not just the tile data.
    const auto baseline = [&](int x, int y, int z) -> const Tile* {
        const int lx = x % 16, lz = z % 16, ly = y - int(cy) * Chunk::SIZE_Y;
        if (lx < 0 || lx >= 16 || lz < 0 || lz >= 16 || ly < 0 || ly >= 16)
            return nullptr;
        return &chunk.tiles[lz][ly][lx];
    };
    const auto waterColumn = [&](int x, int z) {
        const auto ground = sampler.sample(x, z);
        return std::pair{ground.surface_y,
                         sampler.water(x, z, ground.surface_y)};
    };
    const auto mesh = ChunkMesher(assets).build(
        chunk, {unsigned(firstX / 16), cy, unsigned(firstZ / 16)}, baseline, {},
        baseline, waterColumn);
    const int localX = firstX % 16, localZ = firstZ % 16;
    const int baseY = int(cy) * Chunk::SIZE_Y;
    bool waterTop = false;
    for (const auto& v : mesh.water.vertices)
        waterTop |= v.ny > .999f && v.x >= localX && v.x <= localX + 1 &&
                    v.z >= localZ && v.z <= localZ + 1 &&
                    v.y > firstY - baseY && v.y < firstY - baseY + 1;
    CHECK(waterTop);
}

TEST(hydrology_editor_drains_removed_partial_shore) {
    for (const auto shape : {WorldShape::Torus, WorldShape::SphereOctahedral}) {
        auto world = basinWorld();
        test::FloraAssets sphereAssets;
        world.generatorVersion = WorldMeta::TorusGeneratorVersion;
        if (shape == WorldShape::SphereOctahedral) {
            test::loadAllContent(sphereAssets);
            auto settings = WorldGenSettings::fromSeed(4242);
            settings.width = settings.height = 32;
            settings.setShape(shape);
            world = WorldGenerator{}.generate(settings, &sphereAssets,
                                              [] { return false; });
        } else {
            world.hydrology = GeneratedHydrology::build(world, {}, false);
        }
        CHECK(world.hydrology);
        world.reservoirs = std::make_shared<Reservoirs>(world.hydrology);
        WaterEditFixture f(world, false,
                           world.isSphere() ? &sphereAssets : nullptr);
        const TilePos partial = world.isSphere() ? TilePos{895, SEA_LEVEL_Y, 66}
                                                 : TilePos{15, SEA_LEVEL_Y, 33};
        const TilePos bank = world.isSphere() ? TilePos{894, SEA_LEVEL_Y, 66}
                                              : TilePos{15, SEA_LEVEL_Y, 32};
        f.load(partial);
        f.load(bank);
        CHECK(f.tile(partial).isSolid());
        CHECK(f.tile(partial).liquid == LiquidType::Water);
        CHECK(f.tile(bank).isSolid());
        CHECK(!f.tile(bank).isLiquid());
        if (world.isSphere()) {
            const auto solid = f.chunks.solidCellAt(partial);
            CHECK(solid);
            const auto pieces = solid->cell.pieces();
            EQUAL(pieces.size(), 1u, "the shoreline has one natural piece");
            CHECK(f.editor.removePiece(partial, solid->revision,
                                       pieces.front().geometry.id) ==
                  CellPieceEdit::Applied);
        } else {
            CHECK(f.editor.removeBlock(partial) == EditStatus::Applied);
        }
        f.chunks.advanceWater(1);
        CHECK(!f.tile(partial).isSolid());
        CHECK(f.tile(partial).liquid == LiquidType::Water);
        CHECK(f.tile(bank).isSolid());
        const ChunkCoord slab{unsigned(partial.x / Chunk::SIZE_X),
                              unsigned(partial.y / Chunk::SIZE_Y),
                              unsigned(partial.z / Chunk::SIZE_Z)};
        const auto saved = std::make_shared<const Bytes>(
            chunk_codec::encode(*f.chunks.getChunk(slab)));
        f.chunks.unregister(slab);
        f.load(partial, saved);
        CHECK(f.tile(partial).liquid == LiquidType::Water);
        const auto standingLevel = f.tile(partial).liquidLevel;
        const auto initialInput =
            world.reservoirs->exchanged(ReservoirExchange::Input);
        CHECK(f.editor.removeBlock(bank) == EditStatus::Applied);
        for (uint64_t step = 2; step <= 20 && !f.tile(bank).isLiquid(); ++step)
            f.chunks.advanceWater(step);
        CHECK(f.tile(bank).liquid == LiquidType::Water);
        CHECK(world.reservoirs->exchanged(ReservoirExchange::Input) >
              initialInput);
        EQUAL(f.tile(partial).liquidLevel, standingLevel,
              "the sea keeps its waterline after the bank opens");
    }
}

TEST(hydrology_lod_snow_reaches_dry_shore) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    test::Assets fixtureAssets;
    for (const auto shape : {WorldShape::Torus, WorldShape::SphereOctahedral}) {
        auto world = basinWorld();
        world.generatorVersion = WorldMeta::TorusGeneratorVersion;
        if (shape == WorldShape::SphereOctahedral) {
            auto settings = WorldGenSettings::fromSeed(4242);
            settings.width = settings.height = 32;
            settings.setShape(shape);
            world = WorldGenerator{}.generate(settings, &assets,
                                              [] { return false; });
        } else {
            world.hydrology = GeneratedHydrology::build(world, {}, false);
        }
        for (auto& region : world.regions) {
            region.temperature_c = -26.f;
            region.humidity = .9f;
        }
        world.min_temp_c = -30.f;
        world.max_temp_c = -22.f;

        auto snow = std::make_shared<snow::polar::SurfaceSnapshot>();
        snow->block = 1;
        auto& terrainAssets =
            world.isSphere() ? static_cast<IAssets&>(assets) : fixtureAssets;
        SurfaceSampler lod(world, terrainAssets);
        lod.setSnow(snow);
        SurfaceSampler fallback(world, terrainAssets, nullptr, nullptr,
                                SurfaceSampler::WaterDetail::CertifiedSea);
        fallback.setSnow(snow);
        snow::polar::Baselines detailed(world);
        const Vec2i beach = world.isSphere() ? Vec2i{895, 66} : Vec2i{15, 33};
        bool found = false;
        for (int cz = beach.y / 16 - 1; cz <= beach.y / 16 + 1; ++cz)
            for (int cx = std::max(0, beach.x / 16 - 1); cx <= beach.x / 16 + 1;
                 ++cx) {
                const auto data = TerrainNeighborhood::capture(
                    world, {unsigned(cx / 8), unsigned(cz / 8)}, terrainAssets);
                const auto columns = TerrainSampler(data).columns(cx, cz);
                for (int lz = 0; lz < Chunk::SIZE_Z; ++lz)
                    for (int lx = 0; lx < Chunk::SIZE_X; ++lx) {
                        const int x = cx * Chunk::SIZE_X + lx;
                        const int z = cz * Chunk::SIZE_Z + lz;
                        const auto& column =
                            columns.columns[lz * Chunk::SIZE_X + lx];
                        if (column.generatedWet ||
                            column.surface_y != SEA_LEVEL_Y ||
                            !world.hydrology->waterAt(x, z, column.surface_y)
                                 .wet())
                            continue;
                        const auto pack = detailed.at(x, z, column, snow->day);
                        if (!pack) continue;
                        found = true;
                        const float top =
                            float(double(snow::projectedPackTop(*pack)) /
                                  snow::UnitsPerCubicMetre);
                        EQUAL(lod.packTop(x, z), top,
                              "the detailed pack remains visible at distance");
                        EQUAL(fallback.packTop(x, z), top,
                              "the early LOD patch retains the shore pack");
                    }
            }
        CHECK(found);
    }
}
