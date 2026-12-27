#include <algorithm>
#include <limits>
#include <string>

#include "test.hpp"
#include "test_assets.hpp"
#include "world/generation/world_generator.hpp"
#include "world/generation/world_seed.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/save/world_map_codec.hpp"
#include "world/world.hpp"

TEST(dimension_settings_lattice_and_square_defaults) {
    // The single world-size slider uses one legal lattice for both axes.
    EQUAL(WorldGenSettings::MinRegions, 128, "minimum");
    EQUAL(WorldGenSettings::MaxRegions, 6128, "maximum");
    EQUAL(WorldGenSettings::RegionStep, 16, "step");
    EQUAL(WorldGenSettings::snapRegions(0), 128, "clamp below");
    EQUAL(WorldGenSettings::snapRegions(128), 128, "first value");
    EQUAL(WorldGenSettings::snapRegions(143), 144, "nearest step up");
    EQUAL(WorldGenSettings::snapRegions(144), 144, "adjacent step");
    EQUAL(WorldGenSettings::snapRegions(272), 272, "non-power-of-two");
    EQUAL(WorldGenSettings::snapRegions(6127), 6128, "nearest maximum");
    EQUAL(WorldGenSettings::snapRegions(6128), 6128, "last value");
    EQUAL(WorldGenSettings::snapRegions(9999), 6128, "clamp above");

    const auto defaults = WorldGenSettings::fromSeed(90);
    EQUAL(defaults.width, 512, "default width");
    EQUAL(defaults.height, 512, "default height");
    EQUAL(defaults.width, defaults.height, "defaults are square");
    EQUAL(defaults.seed, uint64_t(90), "master seed");
    EQUAL(defaults.height_seed, int(-431370554), "derived height seed");
}

TEST(dimension_single_size_slider_stays_square_on_lattice) {
    // Every slider step produces one square side length for both shapes.
    for (int size = WorldGenSettings::MinRegions;
         size <= WorldGenSettings::MaxRegions;
         size += WorldGenSettings::RegionStep) {
        const int snapped = WorldGenSettings::snapRegions(size);
        const std::string step = std::to_string(size);
        EQUAL(snapped, size, step + ": on the lattice");
        EQUAL(WorldGenSettings::snapRegions(snapped), snapped,
              step + ": snapping is idempotent");

        for (WorldShape shape :
             {WorldShape::Torus, WorldShape::SphereOctahedral}) {
            WorldGenSettings settings = WorldGenSettings::fromSeed(90);
            settings.shape = shape;
            settings.width = snapped;
            settings.height = snapped;
            settings.applyShape();
            EQUAL(settings.width, snapped, step + ": width keeps size");
            EQUAL(settings.height, settings.width, step + ": square height");
            CHECK(validWorldDimensions(shape, settings.width, settings.height));
        }
    }

    // Non-lattice slider positions round to the nearest step.
    EQUAL(WorldGenSettings::snapRegions(1512), 1520, "half-step rounding");

    // A sphere still squares a rectangular legacy input when shape is applied.
    WorldGenSettings sphere = WorldGenSettings::fromSeed(90);
    sphere.width = 1024;
    sphere.height = 512;
    sphere.setShape(WorldShape::SphereOctahedral);
    EQUAL(sphere.width, 1024, "sphere keeps width");
    EQUAL(sphere.height, 1024, "sphere squares height");
}

TEST(dimension_seed_field_parses_reproducible_values) {
    CHECK(!world_seed::fromText("").has_value());
    EQUAL(*world_seed::fromText("hello"), 0xa430d84680aabd0bULL,
          "FNV-1a reference vector");
    EQUAL(*world_seed::fromText("\xc3\xa9"), 0x0ac21707b7181e01ULL,
          "UTF-8 bytes are unsigned");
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
    EQUAL(*world_seed::fromText(world_seed::format(seed)), seed,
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
