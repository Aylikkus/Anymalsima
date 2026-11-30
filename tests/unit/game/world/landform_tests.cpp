#include <algorithm>
#include <climits>
#include <cmath>

#include "flora_assets.hpp"
#include "world/climate/local_temperature.hpp"
#include "world/climate/thermal_source_tracker.hpp"
#include "world/climate/thermal_sources.hpp"
#include "world/editing/world_editor.hpp"
#include "world/generation/landforms.hpp"
#include "world/generation/location_generator.hpp"
#include "world/generation/surface_sampler.hpp"
#include "world/generation/terrain_sampler.hpp"
#include "world/generation/world_generator.hpp"
#include "world/save/chunk_codec.hpp"
#include "world/save/world_meta.hpp"
#include "world_fixture.hpp"

namespace {
World volcanoWorld(bool flagged, int width = 5, int height = 5,
                   uint32_t featureSeed = 5678) {
    World world{};
    world.width = width;
    world.height = height;
    world.genSettings.width = width;
    world.genSettings.height = height;
    world.genSettings.height_seed = 1234;
    world.genSettings.humidity_seed = 1235;
    world.genSettings.temperature_seed = 1236;
    world.genSettings.feature_seed = int(featureSeed);
    world.generatorVersion = WorldMeta::GeneratorVersion;
    world.regions.resize(size_t(width) * size_t(height));
    for (int z = 0; z < height; ++z)
        for (int x = 0; x < width; ++x) {
            auto& region = world.regions[size_t(z) * width + size_t(x)];
            region = test::regionAt(SEA_LEVEL_Y + 76);
            region.coord = {unsigned(x), unsigned(z)};
            region.land = LandType::PLAINS;
            region.vegetation = VegetationType::GRASS;
            region.humidity = .32f;
            region.temperature_c = 14;
            region.water_distance = 64;
            region.crust = CrustType::CONTINENTAL;
            region.river.flow = RiverFlowDirection::NO;
        }
    if (flagged)
        world.regions[size_t(2) * width + 2].addFeature(FeatureMask::VOLCANO);
    return world;
}

const std::vector<RegionLayer> Rocks = {
    {RegionLayerType::Rock, 1, 2048, 0, 0.f, 1}};

struct Peak {
    int y = INT_MIN;
    int x = 0;
    int z = 0;
};

Peak highest(const TerrainSampler& sampler, int x0, int z0, int x1, int z1) {
    Peak peak;
    for (int z = z0; z < z1; ++z)
        for (int x = x0; x < x1; ++x) {
            const int y = sampler.sample(x, z).surface_y;
            if (y > peak.y) peak = {y, x, z};
        }
    return peak;
}

int columnsAt(const ChunkColumnInputs& columns, int lx, int lz) {
    return columns.columns[lz * Chunk::SIZE_X + lx].surface_y;
}
}  // namespace

TEST(volcano_shape_and_control) {
    test::Assets assets;
    const auto flagged = volcanoWorld(true, 5, 5, 5681);
    const auto control = volcanoWorld(false, 5, 5, 5681);
    const auto hot = TerrainNeighborhood::capture(flagged, {2, 2}, assets);
    const auto cold = TerrainNeighborhood::capture(control, {2, 2}, assets);
    TerrainSampler volcano(hot), plain(cold);

    const int regionX = 2 * TerrainTuning::RegionX;
    const int regionZ = 2 * TerrainTuning::RegionZ;
    const Peak peak =
        highest(volcano, regionX, regionZ, regionX + TerrainTuning::RegionX,
                regionZ + TerrainTuning::RegionZ);
    CHECK(peak.y > SEA_LEVEL_Y + 180);
    // A mountain-sized but wide edifice; it is not a narrow spike.
    CHECK(peak.y < SEA_LEVEL_Y + 420);
    CHECK(peak.y <= HeightProfile::PeakY);

    const int cx = regionX + TerrainTuning::RegionX / 2;
    const int cz = regionZ + TerrainTuning::RegionZ / 2;
    const int floor = volcano.sample(cx, cz).surface_y;
    int rim = INT_MIN;
    for (int dz = -18; dz <= 18; ++dz)
        for (int dx = -18; dx <= 18; ++dx) {
            const int d = std::max(std::abs(dx), std::abs(dz));
            if (d < 11 || d > 16) continue;
            rim = std::max(rim, volcano.sample(cx + dx, cz + dz).surface_y);
        }
    CHECK(rim > floor + 15);
    CHECK(volcano.sample(cx + 70, cz).surface_y < rim);
    CHECK(plain.sample(cx, cz).surface_y < floor - 80);

    // Point and batched sampling share one height field, including the
    // wrapped edge owners.
    const auto forward = volcano.columns(18, 19);
    const auto reverse = TerrainSampler(hot).columns(18, 19);
    for (int z = 0; z < Chunk::SIZE_Z; ++z)
        for (int x = 0; x < Chunk::SIZE_X; ++x) {
            const int wx = 18 * Chunk::SIZE_X + x;
            const int wz = 19 * Chunk::SIZE_Z + z;
            EQUAL(columnsAt(forward, x, z), volcano.sample(wx, wz).surface_y,
                  "batched point sample");
            EQUAL(columnsAt(forward, x, z), columnsAt(reverse, x, z),
                  "reverse owner order");
        }

    // Two adjacent chunk owners, evaluated in reverse order and with cold
    // caches, still agree cell for cell.
    {
        TerrainSampler forwardOwner(hot), reverseOwner(hot);
        const auto firstA = forwardOwner.columns(18, 19);
        const auto secondA = forwardOwner.columns(19, 19);
        const auto secondB = reverseOwner.columns(19, 19);
        const auto firstB = reverseOwner.columns(18, 19);
        for (int z = 0; z < Chunk::SIZE_Z; ++z)
            for (int x = 0; x < Chunk::SIZE_X; ++x) {
                EQUAL(columnsAt(firstA, x, z), columnsAt(firstB, x, z),
                      "first owner in reverse order");
                EQUAL(columnsAt(secondA, x, z), columnsAt(secondB, x, z),
                      "second owner in reverse order");
            }
    }

    // The edifice reaches the surrounding ring: a neighbouring region with
    // no VOLCANO flag still gets a raised ceiling and higher ground.
    const auto& ringRegion = flagged.regions[size_t(2) * flagged.width + 3];
    CHECK(landforms::regionCeiling(flagged, 3, 2, true) >
          landforms::regionCeiling(ringRegion, flagged.genSettings.feature_seed,
                                   false));
    const auto ringData = TerrainNeighborhood::capture(flagged, {3, 2}, assets);
    TerrainSampler ring(ringData);
    CHECK(ring.sample(400, 320).surface_y >
          plain.sample(400, 320).surface_y + 10);
    // The broad foot and the region border must not form a vertical rock
    // step; adjacent columns stay within a gentle walkable rise.
    for (int x = 370; x <= 400; ++x)
        CHECK(std::abs(ring.sample(x, 320).surface_y -
                       ring.sample(x + 1, 320).surface_y) <= 4);
    int maxStep = 0, previous = volcano.sample(cx + 10, cz).surface_y;
    for (int d = 11; d <= 195; ++d) {
        const int current = volcano.sample(cx + d, cz).surface_y;
        maxStep = std::max(maxStep, std::abs(current - previous));
        previous = current;
    }
    CHECK(maxStep <= 6);

    // The summit also survives the distant sampler used for the silhouette.
    SurfaceSampler distant(flagged, assets);
    EQUAL(distant.height(cx, cz), volcano.sample(cx, cz).surface_y,
          "distant height");
    CHECK(distant.height(peak.x, peak.z) > SEA_LEVEL_Y + 120);
    const auto flank = distant.column(cx + 18, cz);
    CHECK(flank.soil.rockExposed);
    EQUAL(flank.material, flank.rockMaterial,
          "LOD flank uses the basalt edifice");
    const auto [surface, rock] = distant.surfaceMaterials(cx + 18, cz);
    EQUAL(surface, rock, "LOD material map uses one basalt layer");
    // The wider lower apron keeps ordinary soil so vegetation can climb the
    // flank; only the upper cone is bare.
    CHECK(!distant.column(cx + 130, cz).soil.rockExposed);
}

TEST(volcano_height_classes_and_cluster_core) {
    uint32_t clustered = 0;
    for (uint32_t seed = 1; seed < 200000 && !clustered; ++seed)
        if (landforms::volcanoProvinceActive(2, 2, seed)) clustered = seed;
    CHECK(clustered != 0);

    int high = 0, medium = 0, low = 0;
    for (int z = 0; z < 6; ++z)
        for (int x = 0; x < 6; ++x) {
            const auto size = landforms::volcanoSizeAt(x, z, clustered);
            const bool core = (x == 2 || x == 3) && (z == 2 || z == 3);
            const bool ring = x >= 1 && x <= 4 && z >= 1 && z <= 4;
            if (core)
                EQUAL(int(size), int(landforms::VolcanoSize::High),
                      "cluster centre is high");
            else if (ring)
                EQUAL(int(size), int(landforms::VolcanoSize::Medium),
                      "cluster ring is medium");
            else
                EQUAL(int(size), int(landforms::VolcanoSize::Low),
                      "cluster edge is low");
            high += core;
            medium += ring && !core;
            low += !ring;
        }
    EQUAL(high, 4, "four high core regions");
    EQUAL(medium, 12, "twelve medium ring regions");
    EQUAL(low, 20, "twenty low edge regions");

    // A standalone province uses all three classes at random.
    uint32_t randomSeed = 1;
    while (landforms::volcanoProvinceActive(0, 0, randomSeed)) ++randomSeed;
    int counts[3] = {};
    for (int z = 0; z < 60; ++z)
        for (int x = 0; x < 60; ++x)
            ++counts[int(landforms::volcanoSizeAt(x, z, randomSeed))];
    CHECK(counts[0] > 0 && counts[1] > 0 && counts[2] > 0);

    // The actual peak order follows the class for a synthetic cluster.
    test::Assets assets;
    auto world = volcanoWorld(true);
    world.regions[size_t(2) * world.width + 1].addFeature(FeatureMask::VOLCANO);
    world.regions[size_t(2) * world.width + 0].addFeature(FeatureMask::VOLCANO);
    const auto peak = [&](int x, int z) {
        return landforms::regionCeiling(
            world.regions[size_t(z) * world.width + x], clustered, true);
    };
    CHECK(peak(2, 2) > peak(1, 2));
    CHECK(peak(1, 2) > peak(0, 2));
}

TEST(volcano_lower_flank_keeps_real_soil) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    assets.loadContent<Block>("blocks/weather.json");
    const auto world = volcanoWorld(true);
    const auto data = TerrainNeighborhood::capture(world, {2, 2}, assets);
    TerrainSampler sampler(data);
    const int cx = 320, cz = 320;
    const auto lowerTerrain = sampler.sample(cx + 130, cz);
    const auto lower = sampler.soil(cx + 130, cz, lowerTerrain);
    CHECK(!lower.rockExposed);
    CHECK(lower.count > 0);
    CHECK(lower.cover > 0);
    const auto upperTerrain = sampler.sample(cx + 18, cz);
    const auto upper = sampler.soil(cx + 18, cz, upperTerrain);
    CHECK(upper.rockExposed);
    EQUAL(int(upper.cover), 0, "bare basalt summit");
}

TEST(volcano_natural_seed_sites) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    assets.loadContent<Block>("blocks/weather.json");
    auto settings = WorldGenSettings::fromSeed(90);
    settings.width = 6;
    settings.height = 6;
    WorldGenerator generator;
    const World world =
        generator.generate(settings, &assets, [] { return false; });
    int flagged = 0, active = 0;
    int sampleX = -1, sampleZ = -1;
    for (int z = 0; z < world.height; ++z)
        for (int x = 0; x < world.width; ++x) {
            const auto& region = world.regions[size_t(z) * world.width + x];
            if (!region.hasFeature(FeatureMask::VOLCANO)) continue;
            ++flagged;
            if (!landforms::siteEligible(region)) continue;
            ++active;
            if (sampleX < 0) sampleX = x, sampleZ = z;
        }
    std::cout << "seed 90: flagged=" << flagged << " active=" << active
              << " region=" << sampleX << "," << sampleZ
              << " version=" << WorldMeta::GeneratorVersion << "\n";
    CHECK(flagged >= 1);
    CHECK(active >= 1);
    CHECK(flagged >= active);
}

TEST(volcano_wrapped_columns_match) {
    test::Assets assets;
    const auto world = volcanoWorld(false);
    const int W = world.wrap().tiles;
    const int D = world.wrap().depth;
    EQUAL(W, 5 * 128, "world X period");
    EQUAL(D, 5 * 128, "world Z period");

    const auto east = TerrainNeighborhood::capture(world, {4, 2}, assets);
    const auto west = TerrainNeighborhood::capture(world, {0, 2}, assets);
    for (unsigned cz : {0u, 3u, 9u}) {
        const auto a = TerrainSampler(east).columns(W / Chunk::SIZE_X, cz);
        const auto b = TerrainSampler(west).columns(0, cz);
        for (int z = 0; z < Chunk::SIZE_Z; ++z)
            for (int x = 0; x < Chunk::SIZE_X; ++x)
                EQUAL(columnsAt(a, x, z), columnsAt(b, x, z), "X seam columns");
    }

    const auto south = TerrainNeighborhood::capture(world, {2, 4}, assets);
    const auto north = TerrainNeighborhood::capture(world, {2, 0}, assets);
    for (unsigned cx : {0u, 5u, 12u}) {
        const auto a = TerrainSampler(south).columns(cx, D / Chunk::SIZE_Z);
        const auto b = TerrainSampler(north).columns(cx, 0);
        for (int z = 0; z < Chunk::SIZE_Z; ++z)
            for (int x = 0; x < Chunk::SIZE_X; ++x)
                EQUAL(columnsAt(a, x, z), columnsAt(b, x, z), "Z seam columns");
    }
}

TEST(volcano_version_gate_keeps_legacy_surface) {
    test::Assets assets;
    auto legacy = volcanoWorld(true);
    legacy.generatorVersion = WorldMeta::VolcanoVersion - 1;
    const auto control = volcanoWorld(false);
    const auto oldData = TerrainNeighborhood::capture(legacy, {2, 2}, assets);
    const auto plainData =
        TerrainNeighborhood::capture(control, {2, 2}, assets);
    TerrainSampler oldSurface(oldData), plain(plainData);
    for (int z = 300; z < 340; z += 3)
        for (int x = 300; x < 340; x += 3)
            EQUAL(oldSurface.sample(x, z).surface_y,
                  plain.sample(x, z).surface_y,
                  "legacy generator ignores flag");
    const auto& region = legacy.regions[size_t(2) * legacy.width + 2];
    const int enabled =
        landforms::regionCeiling(region, legacy.genSettings.feature_seed, true);
    const int disabled = landforms::regionCeiling(
        region, legacy.genSettings.feature_seed, false);
    CHECK(enabled > disabled);
    EQUAL(disabled, TerrainTuning::surfaceCeiling(region.land_height_m),
          "legacy ceiling stays the macro cap");
}

TEST(volcano_lava_pool_and_vent_column) {
    test::Assets assets;
    const auto world = volcanoWorld(true);
    const auto data = TerrainNeighborhood::capture(world, {2, 2}, assets);
    TerrainSampler sampler(data);
    const auto& blocks = assets.getStorage<Block>();
    const uint8_t basalt = blocks.get("blocks.basalt").id;
    const uint8_t vent = blocks.get("blocks.volcanic_vent").id;

    int lavaColumns = 0;
    int ventColumns = 0;
    int basaltColumns = 0;
    int lavaTop = -1;
    int ventY = -1;
    unsigned ventCX = 0, ventCZ = 0;
    int ventLX = 0, ventLZ = 0;
    for (unsigned cz = 16; cz < 24; ++cz)
        for (unsigned cx = 16; cx < 24; ++cx) {
            const auto columns = sampler.columns(cx, cz);
            for (int z = 0; z < Chunk::SIZE_Z; ++z)
                for (int x = 0; x < Chunk::SIZE_X; ++x) {
                    const auto& column = columns.columns[z * Chunk::SIZE_X + x];
                    if (column.soil.count &&
                        column.soil.layers[0].block_id == basalt)
                        ++basaltColumns;
                    if (column.lavaTopY >= 0) {
                        ++lavaColumns;
                        lavaTop = std::max(lavaTop, column.lavaTopY);
                    }
                    if (column.ventBlockId) {
                        ++ventColumns;
                        EQUAL(int(column.ventBlockId), int(vent), "vent id");
                        EQUAL(int(column.soil.cover), 0, "bare vent bed");
                        ventY = column.surface_y;
                        ventCX = cx;
                        ventCZ = cz;
                        ventLX = x;
                        ventLZ = z;
                    }
                }
        }
    CHECK(lavaColumns > 10);
    CHECK(lavaColumns < 260);
    CHECK(basaltColumns > lavaColumns);
    EQUAL(ventColumns, 1, "one vent block per volcano");
    CHECK(lavaTop > ventY);

    // The vent column's generated slabs carry the block and lava above it,
    // and every slab survives the codec unchanged.
    const auto columns = sampler.columns(ventCX, ventCZ);
    const unsigned firstSlab = unsigned(ventY / Chunk::SIZE_Y);
    const unsigned lastSlab = unsigned(lavaTop / Chunk::SIZE_Y);
    std::vector<Chunk> generated;
    for (unsigned slab = firstSlab; slab <= lastSlab; ++slab) {
        generated.emplace_back();
        LocationGenerator{}.generateChunk(
            generated.back(), {ventCX, slab, ventCZ}, {}, world.regions[12],
            Rocks, {}, &columns);
    }
    const auto tileAt = [&](int worldY) -> const Tile& {
        const unsigned slab = unsigned(worldY / Chunk::SIZE_Y);
        return generated[slab - firstSlab]
            .tiles[ventLZ][worldY % Chunk::SIZE_Y][ventLX];
    };
    EQUAL(int(tileAt(ventY).block_id), int(vent), "generated vent block");
    for (int y = ventY + 1; y <= lavaTop; ++y)
        EQUAL(int(tileAt(y).liquid), int(LiquidType::Lava),
              "lava above the bed");
    for (size_t i = 0; i < generated.size(); ++i) {
        Chunk decoded;
        chunk_codec::decode(chunk_codec::encode(generated[i]), decoded);
        const int base = int(firstSlab + i) * Chunk::SIZE_Y;
        if (ventY / Chunk::SIZE_Y == int(firstSlab + i))
            EQUAL(int(decoded.tiles[ventLZ][ventY - base][ventLX].block_id),
                  int(vent), "vent persists");
        for (int y = ventY + 1; y <= lavaTop; ++y) {
            if (y / Chunk::SIZE_Y != int(firstSlab + i)) continue;
            EQUAL(int(decoded.tiles[ventLZ][y % Chunk::SIZE_Y][ventLX].liquid),
                  int(LiquidType::Lava), "lava persists");
        }
    }
    CHECK(basalt != 0);
}

TEST(volcano_lava_mesh_exposes_top_and_sides) {
    test::Assets assets;
    ChunkMesher mesher(assets);
    Chunk chunk{};
    chunk.tiles[5][1][5].liquid = LiquidType::Lava;
    chunk.tiles[5][1][5].liquidLevel = 255;
    static const Tile air{};
    const auto mesh = mesher.build(chunk, {0, 0, 0}, [](int, int, int) {
        return ChunkMesher::Neighbour{&air};
    });
    int lava = 0, top = 0, sides = 0;
    for (const auto& v : mesh.water.vertices) {
        if (v.layer > -4.5f) continue;
        ++lava;
        if (v.ny > .5f) {
            ++top;
            CHECK(std::abs(v.y - 2.f) < 1e-5f);
        } else if (std::abs(v.ny) < .5f) {
            ++sides;
        }
    }
    EQUAL(top, 4, "one exposed lava top quad");
    EQUAL(sides, 16, "four exposed lava side quads");
    CHECK(lava >= 20);
    CHECK(mesh.lakeSurface.body == 0);
    CHECK(mesh.waterTops.empty());
}

TEST(volcano_vent_heat_is_local) {
    test::Assets assets;
    const auto world = volcanoWorld(true);
    const auto& vent = assets.getStorage<Block>().get("blocks.volcanic_vent");
    CHECK(vent.thermal.has_value());
    const TilePos tile{320, 788, 320};
    ThermalSourceRegistry warm;
    warm.setBlockThermal(tile, vent.id, *vent.thermal);
    ThermalSourceRegistry cold;
    thermal::Query hot(world, warm), plain(world, cold);
    const std::array<double, 3> near{320.5, 790.5, 320.5};
    const std::array<double, 3> far{325.5, 790.5, 320.5};
    const auto warmNear = hot.at(near, 120);
    const auto coldNear = plain.at(near, 120);
    CHECK(warmNear.temperatureC > coldNear.temperatureC + 5);
    EQUAL(warmNear.detailedSources, size_t(1), "vent source present");
    const auto warmFar = hot.at(far, 120);
    CHECK(warmFar.temperatureC < warmNear.temperatureC);
}

TEST(volcano_vent_registers_and_removes_thermal_source) {
    test::SunlightFixture f;
    Chunk& chunk = f.load({0, 0, 0});
    const uint8_t vent =
        f.assets.getStorage<Block>().get("blocks.volcanic_vent").id;
    chunk.tiles[4][5][6].block_id = vent;

    ThermalSourceRegistry registry;
    ThermalSourceTracker tracker{f.chunks, f.assets.getStorage<Block>(),
                                 registry};
    EQUAL(registry.size(), size_t(1), "streamed vent registers once");

    // Re-scanning the same ready chunk must not duplicate the source.
    {
        ThermalSourceTracker second{f.chunks, f.assets.getStorage<Block>(),
                                    registry};
        EQUAL(registry.size(), size_t(1), "one source after a second scan");
    }

    WorldEditor editor{f.chunks, &f.sunlight, f.assets.getStorage<Block>()};
    tracker.watch(editor);
    editor.removeBlock({6, 5 + test::SunlightFixture::BASE_Y, 4});
    EQUAL(registry.size(), size_t(0), "edited vent removes its source");
}
