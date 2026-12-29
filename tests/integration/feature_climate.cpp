// Compare compiled predicates at their original placement barrier. Hydrology
// may later reclassify land and remove the corresponding membership.
#include <algorithm>
#include <array>
#include <iostream>
#include <string_view>

#include "flora_assets.hpp"
#include "serialization/file_io.hpp"
#include "world/generation/feature_trace.hpp"
#include "world/generation/features/load.hpp"
#include "world/generation/features/regional.hpp"
#include "world/generation/ice_grave.hpp"
#include "world/generation/world_generator.hpp"
#include "world/hydrology/generated_hydrology.hpp"

namespace {
bool captured = false;

struct Expected {
    const char* key;
    FeatureMask flag;
    size_t torus;
    size_t sphere;
};
constexpr Expected expected[] = {
    {"base:sea_ice", FeatureMask::SEA_ICE, 781, 297},
    {"base:ice_sheet", FeatureMask::ICE_SHEET, 227, 155},
    {"base:coral_reef", FeatureMask::CORAL_REEF, 1100, 394},
    {"base:permafrost", FeatureMask::PERMAFROST, 329, 524},
    {"base:beach", FeatureMask::BEACH, 300, 240},
    {"base:desert_dunes", FeatureMask::DESERT_DUNES, 12, 32},
    {"base:clearing", FeatureMask::CLEARING, 6, 142},
    {"base:dense_forest", FeatureMask::DENSE_FOREST, 189, 443},
};

// Reconstruct the climate input before dune placement so a missing
// vegetation write cannot be hidden by the native result.
VegetationType baseline(const Region& r, bool sphere, bool ocean) {
    const auto [x, z] = r.coord;
    bool polar = sphere ? ice_grave::candidateSphereRegion(x, z, 64)
                        : ice_grave::candidateRow(z, 64);
    bool water = sphere ? ocean
                        : r.land == LandType::WATER ||
                              r.land == LandType::DEEP_WATER ||
                              r.land == LandType::SHORE;
    if ((polar && ice_grave::eligible(r.temperature_c)) || water ||
        r.temperature_c < -10.f || r.humidity < .2f)
        return VegetationType::NONE;
    if (r.humidity < .4f) return VegetationType::GRASS;
    if (r.humidity < .6f) return VegetationType::SHRUB;
    if (r.humidity < .8f || r.temperature_c < 20.f)
        return VegetationType::FOREST;
    return VegetationType::RAINFOREST;
}
}  // namespace

void feature_trace::capture(const World& world, const char* stage,
                            std::span<const uint16_t>) {
    const bool sphere = world.genSettings.shape == WorldShape::SphereOctahedral;
    if (std::string_view(stage) != (sphere ? "climate" : "regional")) return;
    CHECK(!captured);
    captured = true;
    EQUAL(world.regions.size(), 4096u, "region count");
    const auto ocean = sphere ? GeneratedHydrology::sphereOceanRegions(
                                    world, [] { return false; })
                              : std::vector<bool>{};
    CHECK(world.featureContext);
    const auto& catalog = world.featureContext->catalog;
    const auto rules = world.featureContext->regionalRules();
    features::RegionalEvaluator evaluator(world);
    std::array<features::Id, std::size(expected)> ids{};
    std::array<size_t, std::size(expected)> hits{};
    for (size_t j = 0; j < ids.size(); ++j) {
        auto rule = std::ranges::find_if(rules, [&](const auto& r) {
            return catalog->keys.at(r.writer) == expected[j].key;
        });
        CHECK(rule != rules.end());
        ids[j] = rule->writer;
    }
    for (size_t i = 0; i < world.regions.size(); ++i) {
        const auto& region = world.regions[i];
        const bool wet = sphere && ocean.at(i);
        auto input = region;
        input.features = FeatureMask::None;
        input.vegetation = baseline(input, sphere, wet);
        CHECK(evaluator.evaluate(input, wet) == region.vegetation);
        for (size_t j = 0; j < ids.size(); ++j) {
            const auto& e = expected[j];
            const bool match = evaluator.contains(ids[j]);
            EQUAL(match, region.hasFeature(e.flag),
                  std::string(stage) + " " + e.key + " at " +
                      std::to_string(i % 64) + "," + std::to_string(i / 64));
            hits[j] += match;
        }
    }
    for (size_t j = 0; j < ids.size(); ++j) {
        const auto& e = expected[j];
        EQUAL(hits[j], sphere ? e.sphere : e.torus, e.key);
    }
}

int main(int argc, char** argv) try {
    CHECK(argc == 2);
    std::string_view shape = argv[1];
    CHECK(shape == "torus" || shape == "sphere");
    test::FloraAssets assets;
    test::loadAllContent(assets);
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
    CHECK(captured);
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
