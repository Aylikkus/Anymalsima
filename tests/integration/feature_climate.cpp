// Compare compiled predicates at their original placement barriers. Hydrology
// may later reclassify land and remove the corresponding membership.
#include <algorithm>
#include <array>
#include <iostream>
#include <string_view>

#include "flora_assets.hpp"
#include "serialization/file_io.hpp"
#include "world/generation/feature_trace.hpp"
#include "world/generation/features/ice_profile.hpp"
#include "world/generation/features/load.hpp"
#include "world/generation/features/regional.hpp"
#include "world/generation/world_generator.hpp"
#include "world/hydrology/generated_hydrology.hpp"

namespace {
bool regionalChecked = false;
bool rareChecked = false;
bool sphereAbsentChecked = false;

struct Expected {
    const char* key;
    size_t torus;
    size_t sphere;
    bool rare = false;
};
constexpr Expected expected[] = {
    {"base:sea_ice", 781, 297},       {"base:ice_sheet", 227, 155},
    {"base:coral_reef", 1100, 394},   {"base:permafrost", 329, 524},
    {"base:beach", 300, 240},         {"base:desert_dunes", 12, 32},
    {"base:clearing", 6, 142},        {"base:dense_forest", 189, 443},
    {"base:burned_area", 1, 0, true}, {"base:dead_zone", 4, 0, true},
};

// Reconstruct the climate input before dune placement so a missing
// vegetation write cannot be hidden by the native result.
VegetationType baseline(const Region& r, bool sphere, bool ocean,
                        const features::PolarCap& cap) {
    const auto [x, z] = r.coord;
    bool polar =
        sphere ? cap.candidateSphereRegion(x, z, 64) : cap.candidateRow(z, 64);
    bool water = sphere ? ocean
                        : r.land == LandType::WATER ||
                              r.land == LandType::DEEP_WATER ||
                              r.land == LandType::SHORE;
    if ((polar && cap.suppress_vegetation && cap.eligible(r.temperature_c)) ||
        water || r.temperature_c < -10.f || r.humidity < .2f)
        return VegetationType::NONE;
    if (r.humidity < .4f) return VegetationType::GRASS;
    if (r.humidity < .6f) return VegetationType::SHRUB;
    if (r.humidity < .8f || r.temperature_c < 20.f)
        return VegetationType::FOREST;
    return VegetationType::RAINFOREST;
}

void verify(const World& world, const char* stage, bool includeRare) {
    const bool sphere = world.genSettings.shape == WorldShape::SphereOctahedral;
    EQUAL(world.regions.size(), 4096u, "region count");
    const auto ocean = sphere ? GeneratedHydrology::sphereOceanRegions(
                                    world, [] { return false; })
                              : std::vector<bool>{};
    CHECK(world.featureContext);
    const auto& catalog = world.featureContext->catalog;
    features::RegionalEvaluator evaluator(world);
    std::array<features::Id, std::size(expected)> ids{};
    std::array<size_t, std::size(expected)> hits{};
    for (size_t j = 0; j < ids.size(); ++j) {
        auto it = std::ranges::lower_bound(catalog->keys, expected[j].key);
        CHECK(it != catalog->keys.end() && *it == expected[j].key);
        ids[j] = features::Id(it - catalog->keys.begin());
    }
    for (size_t i = 0; i < world.regions.size(); ++i) {
        const auto& region = world.regions[i];
        const bool wet = sphere && ocean.at(i);
        auto input = region;
        input.features = TerrainOp::None;
        input.vegetation =
            baseline(input, sphere, wet, features::polarCap(world));
        CHECK(evaluator.evaluate(input, wet,
                                 includeRare ? features::LastStage
                                             : features::Stage::Regional) ==
              region.vegetation);
        for (size_t j = 0; j < ids.size(); ++j) {
            const auto& e = expected[j];
            const bool match = evaluator.contains(ids[j]);
            EQUAL(match,
                  region.hasFeature(catalog->references[ids[j]],
                                    world.featureContext.get()),
                  std::string(stage) + " " + e.key + " at " +
                      std::to_string(i % 64) + "," + std::to_string(i / 64));
            hits[j] += match;
        }
    }
    for (size_t j = 0; j < ids.size(); ++j) {
        const auto& e = expected[j];
        const size_t count =
            includeRare || !e.rare ? (sphere ? e.sphere : e.torus) : 0;
        EQUAL(hits[j], count, e.key);
    }
}
}  // namespace

void feature_trace::capture(const World& world, const char* stage,
                            std::span<const uint16_t>) {
    const bool sphere = world.genSettings.shape == WorldShape::SphereOctahedral;
    const std::string_view name(stage);
    if (!sphere && name == "regional") {
        CHECK(!regionalChecked);
        regionalChecked = true;
        verify(world, "regional", false);
    } else if (!sphere && name == "rare_vegetation") {
        CHECK(!rareChecked);
        rareChecked = true;
        verify(world, "rare_vegetation", true);
    } else if (sphere && name == "climate") {
        CHECK(!regionalChecked);
        regionalChecked = true;
        CHECK(world.featureContext->catalog->sphere[1].empty());
        verify(world, "climate", true);
    } else if (sphere && name == "standing_water") {
        CHECK(!sphereAbsentChecked);
        sphereAbsentChecked = true;
        for (size_t i = 0; i < world.regions.size(); ++i)
            for (auto key : {"base:burned_area", "base:dead_zone"})
                CHECK(!world.regions[i].hasFeature(features::Reference(key),
                                                   world.featureContext.get()));
    }
}

int main(int argc, char** argv) try {
    CHECK(argc == 2);
    std::string_view shape = argv[1];
    CHECK(shape == "torus" || shape == "sphere");
    test::FloraAssets assets;
    test::loadFeatureContent(assets);
    features::loadCatalog(
        assets,
        FileIO::readJson(ASSET_ROOT "/assets/definitions.json").at("data"),
        ASSET_ROOT);
    auto catalog = assets.getCatalog<features::Catalog>();
    auto settings = WorldGenSettings::fromSeed(20261212);
    settings.width = settings.height = 64;
    settings.setShape(shape == "sphere" ? WorldShape::SphereOctahedral
                                        : WorldShape::Torus);
    WorldGenerator{}.generate(
        settings, &assets, [] { return false; }, {}, std::move(catalog));
    CHECK(regionalChecked);
    if (shape == "sphere")
        CHECK(sphereAbsentChecked);
    else
        CHECK(rareChecked);
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
