// Compare compiled predicates at their original placement barrier. Hydrology
// may later reclassify land and remove the corresponding membership.
#include <algorithm>
#include <iostream>
#include <string_view>

#include "flora_assets.hpp"
#include "serialization/file_io.hpp"
#include "world/generation/feature_trace.hpp"
#include "world/generation/features/context.hpp"
#include "world/generation/features/load.hpp"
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
};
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
    for (const auto& e : expected) {
        auto rule = std::ranges::find_if(rules, [&](const auto& r) {
            return catalog->keys.at(r.writer) == e.key;
        });
        CHECK(rule != rules.end());
        CHECK(!rule->prerequisite);
        size_t hits = 0;
        for (size_t i = 0; i < world.regions.size(); ++i) {
            const auto& region = world.regions[i];
            const bool match =
                rule->matchesFields(region, sphere && ocean.at(i));
            EQUAL(match, region.hasFeature(e.flag),
                  std::string(stage) + " " + e.key + " at " +
                      std::to_string(i % 64) + "," + std::to_string(i / 64));
            hits += match;
        }
        EQUAL(hits, sphere ? e.sphere : e.torus, e.key);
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
