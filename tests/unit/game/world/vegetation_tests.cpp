#include <algorithm>
#include <cmath>
#include <string>

#include "flora_assets.hpp"
#include "serialization/file_io.hpp"
#include "test_assets.hpp"
#include "world/flora/flora_generator.hpp"
#include "world/generation/features/effects.hpp"
#include "world/generation/features/load.hpp"
#include "world/generation/soil_quality.hpp"
#include "world/generation/terrain_sampler.hpp"
#include "world/generation/vegetation_flags.hpp"
#include "world/generation/world_generator.hpp"
#include "world/save/world_meta.hpp"
#include "world/trees/tree_generator.hpp"
#include "world/trees/tree_skeleton.hpp"
#include "world/world.hpp"

namespace {
constexpr int RegionSize = WorldWrap::RegionSize;
constexpr int CentreTile = 2 * RegionSize + RegionSize / 2;

struct ShippedFeatures {
    test::FloraAssets assets;
    std::shared_ptr<const features::Catalog> catalog;

    ShippedFeatures() {
        test::loadFeatureContent(assets);
        features::loadCatalog(assets,
                              FileIO::readJson(ITEM_MANIFEST_PATH).at("data"),
                              ASSET_ROOT);
        catalog = assets.getCatalog<features::Catalog>();
    }
};

const ShippedFeatures& shippedFeatures() {
    static const ShippedFeatures value;
    return value;
}

float channelOf(const vegetation::Weights& weights, std::string_view key) {
    const auto& catalog = *shippedFeatures().catalog;
    const auto found = std::ranges::find(catalog.weightKeys, key);
    CHECK(found != catalog.weightKeys.end());
    return weights.channels[size_t(found - catalog.weightKeys.begin())];
}

World flagWorld(FeatureMask flag,
                int generatorVersion = WorldMeta::GeneratorVersion) {
    World world;
    world.genSettings.seed = 424242;
    world.genSettings.height_seed = 1234;
    world.genSettings.feature_seed = 5678;
    world.width = world.height = 5;
    world.generatorVersion = generatorVersion;
    world.regions.resize(25);
    for (int z = 0; z < 5; ++z)
        for (int x = 0; x < 5; ++x) {
            auto& region = world.regions[size_t(z) * 5 + x];
            region = test::regionAt(SEA_LEVEL_Y + 30);
            region.coord = {unsigned(x), unsigned(z)};
            region.land = LandType::PLAINS;
            region.vegetation = VegetationType::FOREST;
            region.humidity = .75f;
            region.temperature_c = 18;
            region.biome = BiomeType::TEMPERATE;
        }
    if (flag != FeatureMask::None)
        world.regions[size_t(2) * 5 + 2].addFeature(flag);
    world.featureContext = features::bindContext(shippedFeatures().catalog,
                                                 WorldShape::Torus, 5678);
    return world;
}

const Tree* findTree(const test::FloraAssets& assets, const char* name) {
    const auto& trees = assets.getStorage<Tree>();
    const auto found = trees.indexByName.find(name);
    return found == trees.indexByName.end() ? nullptr
                                            : &trees.items[found->second];
}
}  // namespace

TEST(vegetation_flags_quality_cap_floor_and_dead_core) {
    const int base = soil_quality::baseline(
        424242, WorldMeta::GeneratorVersion, CentreTile, CentreTile,
        WorldWrap::fromRegions(5, 5).tiles, WorldWrap::fromRegions(5, 5).depth);

    World dense = flagWorld(FeatureMask::DENSE_FOREST);
    const auto denseWeights = dense.vegetationAt(CentreTile, CentreTile);
    CHECK(channelOf(denseWeights, "base:dense_forest") > .9f);
    CHECK(dense.soilQualityAt(CentreTile, CentreTile) >= 75);
    CHECK(dense.treeFactor(denseWeights) > 1);
    CHECK(dense.floraFactor(denseWeights, false) > 1);

    World clearing = flagWorld(FeatureMask::CLEARING);
    const auto clearingWeights = clearing.vegetationAt(CentreTile, CentreTile);
    CHECK(channelOf(clearingWeights, "base:clearing") > .9f);
    CHECK(clearing.soilQualityAt(CentreTile, CentreTile) <= 50);
    CHECK(clearing.treeFactor(clearingWeights) < .5);
    CHECK(clearing.floraFactor(clearingWeights, false) >
          clearing.floraFactor(clearingWeights, true));

    World burned = flagWorld(FeatureMask::BURNED_AREA);
    const auto burnedWeights = burned.vegetationAt(CentreTile, CentreTile);
    CHECK(channelOf(burnedWeights, "base:burned_area") > .9f);
    // Ash is a surface change, not a fertility change.
    EQUAL(burned.soilQualityAt(CentreTile, CentreTile), base,
          "burned quality is unchanged");
    CHECK(burned.treeFactor(burnedWeights) < .2);
    CHECK(burned.floraFactor(burnedWeights, false) < .2);

    World dead = flagWorld(FeatureMask::DEAD_ZONE);
    const auto deadWeights = dead.vegetationAt(CentreTile, CentreTile);
    CHECK(channelOf(deadWeights, "base:dead_zone") > .9f);
    CHECK(dead.treeFactor(deadWeights) == 0);
    CHECK(dead.floraFactor(deadWeights, false) == 0);
    CHECK(dead.floraFactor(deadWeights, true) == 0);
    CHECK(dead.coverFactor(deadWeights) == 0);
    int zero = 0, total = 0;
    for (int z = -RegionSize / 3; z <= RegionSize / 3; ++z)
        for (int x = -RegionSize / 3; x <= RegionSize / 3; ++x) {
            ++total;
            zero += dead.soilQualityAt(CentreTile + x, CentreTile + z) == 0;
        }
    CHECK(zero * 10 >= total * 8);

    // A dead core fades toward the perimeter instead of ending at a region
    // border, and the isolated quality survivors never re-enable planting.
    const auto edge = dead.vegetationAt(2 * RegionSize + 1, CentreTile);
    CHECK(channelOf(edge, "base:dead_zone") > 0 &&
          channelOf(edge, "base:dead_zone") < .9f);

    World legacy = flagWorld(FeatureMask::DEAD_ZONE,
                             WorldMeta::VegetationFlagsVersion - 1);
    CHECK(!legacy.vegetationAt(CentreTile, CentreTile).any());
    EQUAL(legacy.soilQualityAt(CentreTile, CentreTile),
          soil_quality::baseline(
              legacy.genSettings.seed, legacy.generatorVersion, CentreTile,
              CentreTile, legacy.wrap().tiles, legacy.wrap().depth),
          "legacy quality ignores density flags");
}

TEST(vegetation_flags_mangrove_water_habitat_and_roots) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    const auto* mangrove = findTree(assets, "trees.mangrove");
    CHECK(mangrove != nullptr);
    CHECK(mangrove->form == TreeForm::Mangrove);
    const TreeSpeciesTable table(assets);
    const auto* rule = table.find(mangrove->id);
    CHECK(rule != nullptr);
    CHECK(rule->site.water.required);
    CHECK(rule->site.water.depth_tiles.min == 0);
    CHECK(rule->site.water.depth_tiles.max <= 3);
    EQUAL(rule->site.minimumGeneratorVersion, WorldMeta::VegetationFlagsVersion,
          "mangrove generator gate");

    TreeSkeletonInput input;
    input.seed = 77;
    const auto skeleton = buildTreeSkeleton(*mangrove, input);
    CHECK(skeleton != nullptr);
    bool stilt = false;
    for (const auto& segment : skeleton->segments)
        stilt = stilt ||
                (segment.live() && (segment.flags & TreeSegment::StiltRoot));
    CHECK(stilt);

    Region shore = test::regionAt(SEA_LEVEL_Y + 2);
    shore.land = LandType::SHORE;
    shore.biome = BiomeType::TROPICAL;
    shore.vegetation = VegetationType::NONE;
    shore.temperature_c = 28;
    shore.humidity = .9f;
    const auto& soils = assets.getStorage<Soil>();
    const uint8_t sand = soils.items[soils.indexByName.at("soils.sand")].id;

    FloraSite site;
    site.surfaceY = SEA_LEVEL_Y - 1;
    site.region = &shore;
    site.generatorVersion = WorldMeta::GeneratorVersion;
    site.submerged = true;
    site.sea = true;
    site.waterDepth = 2;
    site.soil = sand;
    site.topsoil = false;
    CHECK(floraSuits(table.sites(), rule->site, site));

    auto margin = site;
    margin.submerged = false;
    margin.sea = false;
    margin.waterDepth = 0;
    CHECK(floraSuits(table.sites(), rule->site, margin));

    auto deep = site;
    deep.waterDepth = 5;
    CHECK(!floraSuits(table.sites(), rule->site, deep));

    Region cold = shore;
    cold.temperature_c = 8;
    auto coldSite = site;
    coldSite.region = &cold;
    CHECK(!floraSuits(table.sites(), rule->site, coldSite));
}

TEST(vegetation_flags_burned_area_places_sparse_ash_and_bumps) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    const auto& blocks = assets.getStorage<Block>();
    const uint8_t ash = blocks.items[blocks.indexByName.at("blocks.ash")].id;

    World burned = flagWorld(FeatureMask::BURNED_AREA);
    World control = flagWorld(FeatureMask::None);
    const auto burnedTerrain =
        TerrainNeighborhood::capture(burned, {2, 2}, assets);
    const auto controlTerrain =
        TerrainNeighborhood::capture(control, {2, 2}, assets);
    const auto burnedColumns = TerrainSampler(burnedTerrain).columns(16, 16);
    const auto controlColumns = TerrainSampler(controlTerrain).columns(16, 16);

    int ashColumns = 0, bumps = 0, ashBumpGap = 0;
    for (int z = 0; z < Chunk::SIZE_Z; ++z)
        for (int x = 0; x < Chunk::SIZE_X; ++x) {
            const size_t i = size_t(z) * Chunk::SIZE_X + x;
            const auto& column = burnedColumns.columns[i];
            const auto& plain = controlColumns.columns[i];
            if (column.soil.count == 0) continue;
            if (column.soil.layers[0].block_id != ash) continue;
            ++ashColumns;
            if (column.surface_y == plain.surface_y + 1) {
                ++bumps;
            } else if (column.surface_y != plain.surface_y) {
                ++ashBumpGap;
            }
            CHECK(column.surface_y >= plain.surface_y);
        }
    TerrainSampler burnedSampler(burnedTerrain);
    TerrainSampler controlSampler(controlTerrain);
    int bumpCoords = 0, raised = 0;
    for (int z = 0; z < Chunk::SIZE_Z; ++z)
        for (int x = 0; x < Chunk::SIZE_X; ++x) {
            const int wx = 16 * Chunk::SIZE_X + x;
            const int wz = 16 * Chunk::SIZE_Z + z;
            const auto weights = burned.vegetationAt(wx, wz);
            const auto& patches = shippedFeatures().catalog->patches;
            const bool bump = std::ranges::any_of(patches, [&](const auto& p) {
                return features::patchBumpActive(
                    p, weights, wx, wz, burned.genSettings.seed,
                    burned.wrap().tiles, burned.wrap().depth);
            });
            if (!bump) continue;
            ++bumpCoords;
            const int b =
                int(std::floor(burnedSampler.surface(wx + .5, wz + .5)));
            const int c =
                int(std::floor(controlSampler.surface(wx + .5, wz + .5)));
            raised += b > c;
        }
    CHECK(ashColumns > 20);
    CHECK(ashBumpGap == 0);
    CHECK(bumps > 0);
    CHECK(bumpCoords > 0);
    CHECK(raised > 0);
}

TEST(vegetation_flags_change_tree_candidate_counts) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    const TreeSpeciesTable table(assets);
    const auto count = [&](FeatureMask flag) {
        World world = flagWorld(flag);
        const auto terrain =
            TerrainNeighborhood::capture(world, {2, 2}, assets);
        RegionTreesInput input{&table, &terrain, {2, 2}, 1234};
        const auto trees = generateRegionTrees(input);
        int total = 0;
        for (const auto& tree : trees) {
            if (std::abs(tree->anchor.x - CentreTile) <= RegionSize / 3 &&
                std::abs(tree->anchor.z - CentreTile) <= RegionSize / 3)
                ++total;
        }
        return total;
    };
    const int ordinary = count(FeatureMask::None);
    CHECK(ordinary > 0);
    CHECK(count(FeatureMask::DEAD_ZONE) == 0);
    const int burned = count(FeatureMask::BURNED_AREA);
    CHECK(burned < ordinary);
    const int dense = count(FeatureMask::DENSE_FOREST);
    CHECK(dense >= ordinary);
    const int clearing = count(FeatureMask::CLEARING);
    CHECK(clearing <= ordinary / 3);
}

TEST(vegetation_flags_natural_seed_mangrove) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto settings = WorldGenSettings::fromSeed(90);
    settings.width = settings.height = 128;
    WorldGenerator generator;
    const World world =
        generator.generate(settings, &assets, [] { return false; });
    const auto* mangrove = findTree(assets, "trees.mangrove");
    CHECK(mangrove != nullptr);
    const TreeSpeciesTable table(assets);
    int mangroves = 0;
    for (int rz = 0; rz < world.height && mangroves == 0; ++rz)
        for (int rx = 0; rx < world.width && mangroves == 0; ++rx) {
            const auto& region = world.regions[size_t(rz) * world.width + rx];
            if (region.water_distance > 1 || region.temperature_c < 18.f ||
                region.humidity < .65f)
                continue;
            const auto terrain = TerrainNeighborhood::capture(
                world, {unsigned(rx), unsigned(rz)}, assets);
            RegionTreesInput input{
                &table, &terrain, {unsigned(rx), unsigned(rz)}, 9001};
            for (const auto& tree : generateRegionTrees(input))
                if (tree->species == mangrove->id) ++mangroves;
        }
    CHECK(mangroves > 0);
}

TEST(liquid_revision_no_retired_features) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    CHECK(findTree(assets, "trees.mangrove"));
    constexpr auto retired = FeatureMask((1u << 14) | (1u << 15));
    for (const auto shape : {WorldShape::Torus, WorldShape::SphereOctahedral}) {
        auto settings = WorldGenSettings::fromSeed(90);
        settings.width = settings.height = 24;
        settings.setShape(shape);
        const auto world =
            WorldGenerator{}.generate(settings, &assets, [] { return false; });
        CHECK(world.shape == shape);
        CHECK(world.hydrology);
        CHECK(std::ranges::none_of(world.regions, [](const Region& region) {
            return region.hasFeature(retired);
        }));
    }
}
