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

TEST(dimension_settings_lattice_and_independent_axes) {
    // The two sliders share one legal lattice; the pair rule constrains their
    // combination but each axis still has its own value.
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

    // The companion interval is rounded up to the shared lattice.
    const auto pocket = WorldGenSettings::companionRange(128);
    EQUAL(pocket.first, 128, "pocket companion minimum");
    EQUAL(pocket.second, 256, "pocket companion maximum");
    const auto wide = WorldGenSettings::companionRange(1040);
    EQUAL(wide.first, 528, "odd half step rounds up");
    EQUAL(wide.second, 2080, "wide companion maximum");
    const auto planet = WorldGenSettings::companionRange(6128);
    EQUAL(planet.first, 3072, "planet companion minimum");
    EQUAL(planet.second, 6128, "planet companion maximum");

    const auto defaults = WorldGenSettings::fromSeed(90);
    EQUAL(defaults.width, 512, "default width");
    EQUAL(defaults.height, 512, "default height");
    EQUAL(defaults.seed, uint64_t(90), "master seed");
    EQUAL(defaults.height_seed, int(-431370554), "derived height seed");

    auto rectangular = defaults;
    const auto resolved = WorldGenSettings::resolveRegions(
        WorldGenSettings::snapRegions(144), WorldGenSettings::snapRegions(272),
        true);
    rectangular.width = resolved.first;
    rectangular.height = resolved.second;
    EQUAL(rectangular.width, 144, "width keeps its value");
    EQUAL(rectangular.height, 272, "a legal rectangular companion survives");
    EQUAL(rectangular.seed, defaults.seed, "seed is not an axis");
    EQUAL(rectangular.height_seed, defaults.height_seed,
          "dimensions do not replace derived seeds");
}

TEST(dimension_pair_rule_matches_creation_gestures) {
    // 512 x 512 drag width to 1024 keeps height at 512.
    auto pair = WorldGenSettings::resolveRegions(1024, 512, true);
    EQUAL(pair.first, 1024, "width 1024");
    EQUAL(pair.second, 512, "height 512 at 2:1");

    // Continuing to 1040, then 1504, raises height to the rounded half.
    pair = WorldGenSettings::resolveRegions(1040, pair.second, true);
    EQUAL(pair.first, 1040, "width 1040");
    EQUAL(pair.second, 528, "height 528");
    pair = WorldGenSettings::resolveRegions(1504, pair.second, true);
    EQUAL(pair.first, 1504, "width 1504");
    EQUAL(pair.second, 752, "height 752");

    // A pointer at about 1512 snaps to 1520 and raises height to 768.
    EQUAL(WorldGenSettings::snapRegions(1512), 1520, "half-step rounding");
    pair = WorldGenSettings::resolveRegions(1512, 752, true);
    EQUAL(pair.first, 1520, "snapped width");
    EQUAL(pair.second, 768, "rounded companion");

    // 2048 x 1024 drag height down to 512 brings width to 1024.
    pair = WorldGenSettings::resolveRegions(2048, 512, false);
    EQUAL(pair.first, 1024, "width follows height down");
    EQUAL(pair.second, 512, "height 512");

    // 512 x 512 drag width down to 128 raises height to 256.
    pair = WorldGenSettings::resolveRegions(128, 512, true);
    EQUAL(pair.first, 128, "pocket width");
    EQUAL(pair.second, 256, "pocket companion");

    // The same rule applies with the axes reversed.
    pair = WorldGenSettings::resolveRegions(512, 1024, false);
    EQUAL(pair.first, 512, "reversed width");
    EQUAL(pair.second, 1024, "reversed height");
    pair = WorldGenSettings::resolveRegions(528, 1040, false);
    EQUAL(pair.first, 528, "reversed height edit clamps width");
    EQUAL(pair.second, 1040, "reversed height holds");
    pair = WorldGenSettings::resolveRegions(768, 1520, false);
    EQUAL(pair.first, 768, "reversed rounded width");
    EQUAL(pair.second, 1520, "reversed rounded height");
}

TEST(dimension_pair_rule_stays_legal_for_every_step) {
    const int companions[] = {128, 256, 512, 768, 1024, 1536, 2048, 3072, 6128};
    // Every active-axis step against representative companion values, then
    // the same sweep with the axes reversed.
    for (int edited = WorldGenSettings::MinRegions;
         edited <= WorldGenSettings::MaxRegions;
         edited += WorldGenSettings::RegionStep) {
        for (int previous : companions) {
            for (bool widthEdited : {true, false}) {
                const int width = widthEdited ? edited : previous;
                const int height = widthEdited ? previous : edited;
                const auto pair = WorldGenSettings::resolveRegions(
                    width, height, widthEdited);
                const int active = widthEdited ? pair.first : pair.second;
                const int companion = widthEdited ? pair.second : pair.first;
                const std::string step =
                    std::to_string(edited) + " with " +
                    std::to_string(previous) +
                    (widthEdited ? " (width)" : " (height)");

                EQUAL(active, edited, step + ": active axis keeps its value");
                CHECK(companion >= WorldGenSettings::MinRegions);
                CHECK(companion <= WorldGenSettings::MaxRegions);
                EQUAL((companion - WorldGenSettings::MinRegions) %
                          WorldGenSettings::RegionStep,
                      0, step + ": companion is on the lattice");
                CHECK(std::max(pair.first, pair.second) <=
                      2 * std::min(pair.first, pair.second));
                const auto range = WorldGenSettings::companionRange(edited);
                CHECK(companion >= range.first && companion <= range.second);

                // Re-resolving an already legal pair is idempotent, so a
                // release or repeated Generate cannot drift the labels.
                const auto again = WorldGenSettings::resolveRegions(
                    pair.first, pair.second, widthEdited);
                EQUAL(again.first, pair.first, step + ": stable width");
                EQUAL(again.second, pair.second, step + ": stable height");

                // Reversing the axis is symmetric for the same pair.
                const auto reversed = WorldGenSettings::resolveRegions(
                    pair.first, pair.second, !widthEdited);
                EQUAL(reversed.first, pair.first,
                      step + ": reversed width stays legal");
                EQUAL(reversed.second, pair.second,
                      step + ": reversed height stays legal");
            }
        }
    }

    // Rapid reversal through the 2:1 boundary never lingers out of ratio.
    int width = 512;
    int height = 512;
    for (int i = 0; i < 8; ++i) {
        width = (i % 2 == 0) ? WorldGenSettings::MaxRegions : 128;
        const auto pair = WorldGenSettings::resolveRegions(width, height, true);
        width = pair.first;
        height = pair.second;
        CHECK(std::max(width, height) <= 2 * std::min(width, height));
    }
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
