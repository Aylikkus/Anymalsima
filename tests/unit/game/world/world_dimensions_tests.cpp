#include <limits>
#include <string>

#include "test.hpp"
#include "test_assets.hpp"
#include "world/generation/world_generator.hpp"
#include "world/generation/world_seed.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/save/world_map_codec.hpp"
#include "world/world.hpp"

TEST(dimension_settings_lattice_and_independent_axes) {
    // The two sliders share one legal lattice but never share a value.
    EQUAL(WorldGenSettings::MinRegions, 128, "minimum");
    EQUAL(WorldGenSettings::MaxRegions, 2048, "maximum");
    EQUAL(WorldGenSettings::RegionStep, 16, "step");
    EQUAL(WorldGenSettings::snapRegions(0), 128, "clamp below");
    EQUAL(WorldGenSettings::snapRegions(128), 128, "first value");
    EQUAL(WorldGenSettings::snapRegions(143), 144, "nearest step up");
    EQUAL(WorldGenSettings::snapRegions(144), 144, "adjacent step");
    EQUAL(WorldGenSettings::snapRegions(272), 272, "non-power-of-two");
    EQUAL(WorldGenSettings::snapRegions(2047), 2048, "nearest maximum");
    EQUAL(WorldGenSettings::snapRegions(2048), 2048, "last value");
    EQUAL(WorldGenSettings::snapRegions(9999), 2048, "clamp above");

    const auto defaults = WorldGenSettings::fromSeed(90);
    EQUAL(defaults.width, 512, "default width");
    EQUAL(defaults.height, 512, "default height");
    EQUAL(defaults.seed, uint64_t(90), "master seed");
    EQUAL(defaults.height_seed, int(-431370554), "derived height seed");

    auto rectangular = defaults;
    rectangular.width = WorldGenSettings::snapRegions(144);
    rectangular.height = WorldGenSettings::snapRegions(272);
    EQUAL(rectangular.width, 144, "independent width");
    EQUAL(rectangular.height, 272, "independent height");
    EQUAL(rectangular.seed, defaults.seed, "seed is not an axis");
    EQUAL(rectangular.height_seed, defaults.height_seed,
          "dimensions do not replace derived seeds");
}

TEST(dimension_seed_field_parses_reproducible_values) {
    CHECK(world_seed::parse("90").has_value());
    EQUAL(*world_seed::parse("90"), uint64_t(90), "decimal");
    EQUAL(*world_seed::parse("  18446744073709551615\n"),
          std::numeric_limits<uint64_t>::max(), "trimmed maximum");
    EQUAL(*world_seed::parse("0x1F"), uint64_t(31), "hexadecimal");
    EQUAL(*world_seed::parse("0X10"), uint64_t(16), "uppercase hex prefix");
    CHECK(!world_seed::parse("").has_value());
    CHECK(!world_seed::parse("   ").has_value());
    CHECK(!world_seed::parse("12x").has_value());
    CHECK(!world_seed::parse("-1").has_value());
    CHECK(!world_seed::parse("18446744073709551616").has_value());

    const uint64_t seed = uint64_t(0xDEADBEEF12345678ull);
    EQUAL(*world_seed::parse(world_seed::format(seed)), seed,
          "shown value round trips");
    EQUAL(WorldGenSettings::fromSeed(seed).height_seed,
          WorldGenSettings::fromSeed(seed).height_seed,
          "the same seed reproduces the same world inputs");
}

TEST(dimension_generation_keeps_both_axes_independent) {
    test::Assets assets;
    // The synthetic fixture ships one continental rock. Give this rectangular
    // world every crust family so the shape of the map, not the fixture,
    // decides whether generation succeeds.
    Rock intrusive{};
    intrusive.id = 1;
    intrusive.name = "rect_intrusive";
    intrusive.block_name = "block1";
    intrusive.category = RockType::IGNEOUS_INTRUSIVE;
    intrusive.placement.allow_underwater = true;
    intrusive.body_size_m = {128, 128};
    Rock extrusive = intrusive;
    extrusive.id = 2;
    extrusive.name = "rect_extrusive";
    extrusive.category = RockType::IGNEOUS_EXTRUSIVE;
    Rock sedimentary = intrusive;
    sedimentary.id = 3;
    sedimentary.name = "rect_sedimentary";
    sedimentary.category = RockType::SEDIMENTARY;
    assets.setData<Rock>({intrusive, extrusive, sedimentary});

    auto settings = WorldGenSettings::fromSeed(90);
    // Small deliberate rectangle: the production generator accepts any
    // dimensions, so the pipeline's X/Z assumptions are exposed cheaply.
    settings.width = 8;
    settings.height = 12;

    WorldGenerator generator;
    const World world =
        generator.generate(settings, &assets, [] { return false; });
    EQUAL(world.width, 8, "generated width");
    EQUAL(world.height, 12, "generated height");
    EQUAL(world.regions.size(), size_t(8) * 12, "region count");
    EQUAL(world.previewWater.size(), size_t(8) * 12, "preview cells");
    CHECK(world.hydrology);
    EQUAL(world.hydrology->periodX(), 8 * WorldWrap::RegionSize,
          "tile period X");
    EQUAL(world.hydrology->periodZ(), 12 * WorldWrap::RegionSize,
          "tile period Z");
    const auto wrap = world.wrap();
    EQUAL(wrap.regions(), 8, "wrapped region columns");
    EQUAL(wrap.regionsZ(), 12, "wrapped region rows");
    EQUAL(wrap.tiles, 8 * WorldWrap::RegionSize, "wrapped tile period X");
    EQUAL(wrap.depth, 12 * WorldWrap::RegionSize, "wrapped tile period Z");

    // Row-major storage still uses width for X and height for Z.
    for (int z = 0; z < world.height; ++z)
        for (int x = 0; x < world.width; ++x) {
            const auto &region = world.regions[size_t(z) * world.width + x];
            EQUAL(int(region.coord.x), x, "region column");
            EQUAL(int(region.coord.y), z, "region row");
        }
}

TEST(dimension_world_map_round_trips_rectangular) {
    World world;
    world.genSettings = WorldGenSettings::fromSeed(92);
    world.width = 17;
    world.height = 5;
    world.genSettings.width = world.width;
    world.genSettings.height = world.height;
    world.regions.resize(size_t(world.width) * world.height);
    for (int z = 0; z < world.height; ++z)
        for (int x = 0; x < world.width; ++x) {
            auto &region = world.regions[size_t(z) * world.width + x];
            region.coord = {unsigned(x), unsigned(z)};
            region.height = 0.4f + 0.02f * float(x) + 0.03f * float(z);
            region.land_height_m = 200 + x * 3 + z * 5;
            region.land_height_sea_m = region.land_height_m - 256;
        }

    const auto decoded =
        world_map_codec::decode(world_map_codec::encode(world));
    EQUAL(decoded.width, 17, "decoded width");
    EQUAL(decoded.height, 5, "decoded height");
    EQUAL(decoded.genSettings.width, 17, "decoded settings width");
    EQUAL(decoded.genSettings.height, 5, "decoded settings height");
    EQUAL(decoded.regions.size(), size_t(17) * 5, "decoded region count");
    for (int z = 0; z < decoded.height; ++z)
        for (int x = 0; x < decoded.width; ++x) {
            const auto &region = decoded.regions[size_t(z) * decoded.width + x];
            EQUAL(int(region.coord.x), x, "decoded column");
            EQUAL(int(region.coord.y), z, "decoded row");
            EQUAL(region.land_height_m, 200 + x * 3 + z * 5, "decoded relief");
        }
}
