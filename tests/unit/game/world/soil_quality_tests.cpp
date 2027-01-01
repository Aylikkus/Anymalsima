#include <algorithm>
#include <cmath>

#include "flora_assets.hpp"
#include "test_assets.hpp"
#include "world/flora/flora.hpp"
#include "world/flora/flora_simulation.hpp"
#include "world/generation/ground_cover_generator.hpp"
#include "world/generation/soil_quality.hpp"
#include "world/generation/terrain_sampler.hpp"
#include "world/save/world_meta.hpp"
#include "world/world.hpp"

TEST(soil_quality_baseline_distribution) {
    // Older worlds keep the neutral rate and their generated cover.
    EQUAL(soil_quality::baseline(7, WorldMeta::VolcanoVersion, 10, 20), 50,
          "legacy quality");
    // The field is symmetric around the midpoint by construction. A
    // multi-seed histogram must show both tails; spatial correlation makes
    // one seed's small window uneven, so count across worlds.
    int low = 0, high = 0, interior = 0, total = 0;
    for (uint64_t seed = 2000; seed < 2016; ++seed)
        for (int z = 0; z < 512; ++z)
            for (int x = 0; x < 512; ++x) {
                const int q = soil_quality::baseline(
                    seed, WorldMeta::GeneratorVersion, x, z);
                CHECK(q >= 0 && q <= 100);
                low += q == 0;
                high += q == 100;
                interior += q > 0 && q < 100;
                ++total;
            }
    CHECK(low > 0);
    CHECK(high > 0);
    CHECK(std::abs(low - high) <= std::max(low, high));
    CHECK(interior * 10 >= total * 9);
    // The field repeats on both axes with the same periods as terrain.
    const int period = 512;
    for (int z = 0; z < 20; ++z)
        for (int x = 0; x < 20; ++x)
            EQUAL(
                soil_quality::baseline(99, WorldMeta::GeneratorVersion, x, z,
                                       period, period),
                soil_quality::baseline(99, WorldMeta::GeneratorVersion,
                                       x + period, z + period, period, period),
                "quality wraps");
    // Mirror mapping: paired values on opposite sides of the midpoint add to
    // 100, including points in the endpoint tail and rounding ties.
    for (double v : {0.0, 0.05, 0.1, 0.15, 0.199, 0.2, 0.25, 0.3, 0.35, 0.4,
                     0.45, 0.5, 0.55, 0.6, 0.7, 0.8, 0.95, 1.0})
        EQUAL(soil_quality::percentFromValue(v) +
                  soil_quality::percentFromValue(1 - v),
              100, "mirror percent");
    EQUAL(soil_quality::percentFromValue(.5), 50, "midpoint");
    EQUAL(soil_quality::percentFromValue(.5 - .30), 0, "low endpoint");
    EQUAL(soil_quality::percentFromValue(.5 + .30), 100, "high endpoint");
}

TEST(soil_quality_depth_and_horizons) {
    World world{};
    world.width = world.height = 16;
    world.genSettings.seed = 734;
    world.generatorVersion = WorldMeta::GeneratorVersion;
    const int n = world.wrap().tiles;
    bool pocket = false, independent = false;
    for (int x = 0; x < 256; ++x) {
        const auto q = [&](int y) {
            return soil_quality::natural(100, 734, x, y, 19, 400, n, n, false);
        };
        EQUAL(q(400), 100, "surface retained");
        CHECK(q(399) < 100 && q(399) >= 72);
        CHECK(q(395) <= 70);
        pocket |= q(-32) != q(-64);
        const int layer = world.naturalSoilQuality({x, -32, 19}, -32, 1);
        independent |= layer != world.soilQualityAt(x, 19);
        EQUAL(world.naturalSoilQuality({x, 396, 19}, 400),
              world.naturalSoilQuality({x + n, 396, 19}, 400), "subsoil wrap");
    }
    CHECK(pocket && independent);
    EQUAL(soil_quality::placed(.7f), 35, "placed loam");
    EQUAL(soil_quality::placed(.1f), 5, "placed sand");
}

TEST(soil_quality_cover_curve) {
    EQUAL(soil_quality::coverDensity(0), 0, "bare");
    EQUAL(soil_quality::coverDensity(25), 8, "half potential");
    EQUAL(soil_quality::coverDensity(49), 15, "almost full");
    EQUAL(soil_quality::coverDensity(50), 15, "full at 50");
    EQUAL(soil_quality::coverDensity(75), 15, "full at 75");
    EQUAL(soil_quality::coverDensity(100), 15, "full at 100");
    CHECK(soil_quality::growthRate(50) == 1.0);
    CHECK(soil_quality::growthRate(75) > soil_quality::growthRate(50));
    CHECK(soil_quality::growthRate(100) > soil_quality::growthRate(75));
    CHECK(std::abs(soil_quality::growthRate(100) - 1.5) < 1e-9);

    GroundCoverProfile profile;
    profile.cover_id = 1;
    profile.max_slope = 1;
    for (int q : {0, 25, 49, 50, 75, 100})
        EQUAL(int(GroundCoverGenerator::densityFromQuality(profile, q, 0)),
              soil_quality::coverDensity(q), "quality cover");
    // Slope stays effective, and the 50/75/100 outputs stay identical.
    CHECK(GroundCoverGenerator::densityFromQuality(profile, 60, .5) <
          GroundCoverGenerator::densityFromQuality(profile, 50, 0));
    EQUAL(int(GroundCoverGenerator::densityFromQuality(profile, 50, .3)),
          int(GroundCoverGenerator::densityFromQuality(profile, 100, .3)),
          "saturated cover");
}

TEST(soil_quality_world_lookup_and_wrap) {
    World world;
    world.genSettings.seed = 1234567;
    world.width = 4;
    world.height = 3;
    world.generatorVersion = WorldMeta::VolcanoVersion;
    for (int z = 0; z < 4; ++z)
        for (int x = 0; x < 4; ++x)
            EQUAL(world.soilQualityAt(x, z), 50, "legacy world neutral");

    world.generatorVersion = WorldMeta::GeneratorVersion;
    int low = 100, high = 0;
    for (int z = 0; z < 32; ++z)
        for (int x = 0; x < 32; ++x) {
            low = std::min(low, world.soilQualityAt(x, z));
            high = std::max(high, world.soilQualityAt(x, z));
        }
    CHECK(low < 50 && high > 50);
    const int W = world.wrap().tiles, D = world.wrap().depth;
    CHECK(W > 0 && D > 0);
    for (int z = 0; z < 8; ++z)
        for (int x = 0; x < 8; ++x) {
            const int q = world.soilQualityAt(x, z);
            EQUAL(world.soilQualityAt(x + W, z), q, "world X wraps");
            EQUAL(world.soilQualityAt(x, z + D), q, "world Z wraps");
        }
}

TEST(soil_quality_growth_preserves_lifespan) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    const auto& species = assets.getStorage<Flora>();
    const auto& grass = species.get(std::string("flora.reed"));
    const uint16_t seed = 777;
    const double mature = flora_growth::maturityAge(grass, seed);
    CHECK(mature > 0);
    const double rate = 1.5;
    const double realMaturity = mature / rate;
    CHECK(std::abs(flora_growth::effectiveAge(grass, seed, realMaturity, rate) -
                   mature) < 1e-9);
    CHECK(std::abs(
              flora_growth::effectiveAge(grass, seed, realMaturity + 10, rate) -
              (mature + 10)) < 1e-9);
    CHECK(std::abs(flora_growth::chronologicalAge(grass, seed, mature, rate) -
                   realMaturity) < 1e-9);
    const auto early = flora_growth::at(
        grass, seed,
        flora_growth::effectiveAge(grass, seed, realMaturity - 1, rate));
    const auto matureNow = flora_growth::at(
        grass, seed,
        flora_growth::effectiveAge(grass, seed, realMaturity, rate));
    CHECK(early.stage != FloraStage::Mature);
    CHECK(matureNow.stage == FloraStage::Mature);

    // Death still follows the chronological lifespan.
    FloraLayer layer;
    FloraInstance plant{};
    plant.species = grass.id;
    plant.seed = seed;
    plant.birthDay = 0;
    layer.instances.push_back(plant);
    const double death = flora_growth::deathAge(grass, seed);
    CHECK(!advanceFlora(layer, species, death - .5,
                        [&](const FloraInstance&) { return rate; }));
    CHECK(advanceFlora(layer, species, death + .5,
                       [&](const FloraInstance&) { return rate; }));
    CHECK(layer.instances.empty());
}

TEST(soil_quality_regrowth_rate) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    const auto& species = assets.getStorage<Flora>();
    const Flora* bush = nullptr;
    for (const auto& f : species.items)
        if (f.growth.regrow_after_harvest_days) bush = &f;
    CHECK(bush != nullptr);
    const uint16_t seed = 4242;
    const double regrow = bush->growth.regrow_after_harvest_days->sample(
        flora_growth::unit(seed, 41));
    const double today = regrow / 1.5 + .25;
    FloraLayer normal, fast;
    FloraInstance plant{};
    plant.species = bush->id;
    plant.seed = seed;
    plant.birthDay = -10;
    plant.flags = FloraInstance::Harvested;
    normal.instances.push_back(plant);
    fast.instances.push_back(plant);
    advanceFlora(normal, species, today);
    advanceFlora(fast, species, today,
                 [](const FloraInstance&) { return 1.5; });
    CHECK(normal.instances[0].flags & FloraInstance::Harvested);
    CHECK(!(fast.instances[0].flags & FloraInstance::Harvested));
}

TEST(soil_quality_generated_cover) {
    test::FloraAssets assets;
    test::loadMeadow(assets);
    World world;
    world.width = world.height = 5;
    world.genSettings.width = world.genSettings.height = 5;
    world.genSettings.height_seed = 1234;
    world.genSettings.feature_seed = 5678;
    world.generatorVersion = WorldMeta::GeneratorVersion;
    world.regions.resize(25);
    for (int z = 0; z < 5; ++z)
        for (int x = 0; x < 5; ++x) {
            auto& region = world.regions[z * 5 + x];
            region = test::regionAt(SEA_LEVEL_Y + 30);
            region.coord = {unsigned(x), unsigned(z)};
            region.land = LandType::PLAINS;
            region.vegetation = VegetationType::GRASS;
            region.humidity = .6f;
            region.temperature_c = 15;
        }
    const auto data = TerrainNeighborhood::capture(world, {2, 2}, assets);
    const auto columns = TerrainSampler(data).columns(16, 16);
    int covered = 0;
    for (int z = 0; z < Chunk::SIZE_Z; ++z)
        for (int x = 0; x < Chunk::SIZE_X; ++x) {
            const auto& column = columns.columns[z * Chunk::SIZE_X + x];
            if (!column.soil.cover) continue;
            ++covered;
            const int tx = 16 * Chunk::SIZE_X + x;
            const int tz = 16 * Chunk::SIZE_Z + z;
            const auto& region = data.at(tx / TerrainTuning::RegionX,
                                         tz / TerrainTuning::RegionZ)
                                     .cover;
            EQUAL(int(column.soil.cover), int(region.cover_id),
                  "generated cover species");
            EQUAL(int(column.soil.coverDensity),
                  int(GroundCoverGenerator::densityFromQuality(
                      region, world.soilQualityAt(tx, tz), column.slope)),
                  "generated quality cover");
        }
    CHECK(covered > 100);
}
