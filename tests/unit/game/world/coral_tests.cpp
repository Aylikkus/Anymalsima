#include "flora_assets.hpp"
#include "test_assets.hpp"
#include "world/flora/flora_generator.hpp"
#include "world/flora/flora_mesh_builder.hpp"
#include "world/generation/soil_quality.hpp"
#include "world/generation/world_generator.hpp"
#include "world/save/world_meta.hpp"

namespace {
const Flora* findFlora(const test::FloraAssets& assets, const char* name) {
    const auto& flora = assets.getStorage<Flora>();
    const auto found = flora.indexByName.find(name);
    return found == flora.indexByName.end() ? nullptr
                                            : &flora.items[found->second];
}
Region warmShelf() {
    auto region = test::regionAt(SEA_LEVEL_Y - 4);
    region.land = LandType::WATER;
    region.vegetation = VegetationType::NONE;
    region.humidity = 1;
    region.temperature_c = 26;
    return region;
}
}  // namespace

TEST(coral_aquatic_site_rules) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    const FloraSpeciesTable table(assets);
    const auto* coral = findFlora(assets, "flora.coral");
    CHECK(coral != nullptr);
    const auto* rule = table.find(coral->id);
    CHECK(rule != nullptr);
    CHECK(rule->water.required);
    CHECK(rule->water.kind == FloraWaterKind::Sea);
    CHECK(rule->water.depth_tiles.min >= 1 && rule->water.depth_tiles.max <= 6);
    CHECK(rule->allowRock);
    CHECK(rule->heightTiles < rule->water.depth_tiles.max);

    Region region = warmShelf();
    FloraSite site;
    site.surfaceY = SEA_LEVEL_Y - 4;
    site.region = &region;
    site.generatorVersion = WorldMeta::GeneratorVersion;
    site.submerged = true;
    site.sea = true;
    site.waterDepth = 3;
    site.soil = 0;  // bare shelf rock
    CHECK(floraSuits(table, *rule, site));

    auto dry = site;
    dry.submerged = false;
    CHECK(!floraSuits(table, *rule, dry));
    auto fresh = site;
    fresh.sea = false;
    CHECK(!floraSuits(table, *rule, fresh));
    auto deep = site;
    deep.waterDepth = 9;
    CHECK(!floraSuits(table, *rule, deep));
    auto frozen = site;
    frozen.frozen = true;
    CHECK(!floraSuits(table, *rule, frozen));
    auto legacy = site;
    legacy.generatorVersion = WorldMeta::VolcanoVersion;
    CHECK(!floraSuits(table, *rule, legacy));
    auto cold = site;
    Region coldRegion = region;
    coldRegion.temperature_c = 8;
    cold.region = &coldRegion;
    CHECK(!floraSuits(table, *rule, cold));

    // Sediment and rock both suit coral; an ordinary species keeps the soil
    // gate and refuses bare rock.
    auto sediment = site;
    const auto& soils = assets.getStorage<Soil>();
    const auto found = soils.indexByName.find("soils.sand");
    CHECK(found != soils.indexByName.end());
    sediment.soil = soils.items[found->second].id;
    sediment.topsoil = false;
    CHECK(floraSuits(table, *rule, sediment));
    const auto* grass = findFlora(assets, "flora.grass_tuft");
    CHECK(!table.find(grass->id));
    const auto* grassRule = &table.grass().front().site;
    auto bare = sediment;
    bare.soil = 0;
    CHECK(!floraSuits(table, *grassRule, bare));
}

TEST(coral_mesh_recipe) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    const auto* coral = findFlora(assets, "flora.coral");
    CHECK(coral != nullptr);
    FloraMeshBuilder builder(assets);
    const auto mesh = builder.build(coral->id, 0, FloraStage::Mature);
    CHECK(!mesh.vertices.empty());
    CHECK(mesh.height > .2f);
    CHECK(mesh.radius > .1f);
    // The species resolves both coral materials.
    const auto& foliage = assets.getStorage<FoliageMaterial>();
    CHECK(foliage.indexByName.contains("foliage.coral"));
    CHECK(foliage.indexByName.contains("foliage.coral_branch"));
}

namespace {
struct ReefFixture {
    TerrainNeighborhood terrain;
    ChunkColumnInputs columns;
    uint8_t sand = 0;
};
ReefFixture reefFixture(const test::FloraAssets& assets, bool wet = true,
                        int depth = 4, int body = 0, int temperature = 26) {
    ReefFixture f;
    const auto& soils = assets.getStorage<Soil>();
    const auto& sand = soils.items[soils.indexByName.at("soils.sand")];
    const auto& blocks = assets.getStorage<Block>();
    const auto block = blocks.indexByName.find("blocks.sand");
    CHECK(block != blocks.indexByName.end());
    const uint8_t sandBlock = blocks.items[block->second].id;
    f.sand = sand.id;
    f.terrain.width = f.terrain.height = 1;
    f.terrain.center = {0, 0};
    f.terrain.generatorVersion = WorldMeta::GeneratorVersion;
    f.terrain.worldSeed = 424242;
    f.terrain.height_seed = 1234;
    f.terrain.feature_seed = 5678;
    for (auto& region : f.terrain.regions) {
        region.region.coord = {0, 0};
        region.region.land = LandType::WATER;
        region.region.land_height_m = SEA_LEVEL_Y - depth;
        region.region.vegetation = VegetationType::NONE;
        region.region.humidity = 1;
        region.region.temperature_c = temperature;
        region.soil.soil_id = f.sand;
        region.soil.block_id = sandBlock;
        region.soil.depth_m = {2, 2};
        region.cover.cover_id = 0;
    }
    for (auto& column : f.columns.columns) {
        column.surface_y = SEA_LEVEL_Y - depth;
        column.soil.layers[0] = {
            RegionLayerType::Soil, sandBlock, 2, 0, 0, sand.id, false};
        column.soil.count = 1;
        column.soil.depth_m = 2;
        column.slope = 0;
        column.iceDepth = 0;
        if (wet) {
            column.water = WaterSurface{SEA_LEVEL_Y + 1, uint32_t(body)};
        }
    }
    return f;
}
int coralCount(const test::FloraAssets& assets, ReefFixture& f) {
    const FloraSpeciesTable table(assets);
    const unsigned slab =
        unsigned(f.columns.columns[0].surface_y / Chunk::SIZE_Y);
    const FloraGenerationInput input{
        &table, &f.terrain, &f.columns, {0, slab, 0}, 777, nullptr, 777};
    const auto layer = generateFlora(input);
    int count = 0;
    for (const auto& plant : layer.instances)
        if (plant.species ==
            assets.getStorage<Flora>()
                .items[assets.getStorage<Flora>().indexByName.at("flora.coral")]
                .id)
            ++count;
    return count;
}
}  // namespace

TEST(coral_generation_accepts_shallow_sea_and_rejects_controls) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto sea = reefFixture(assets, true, 4, 0);
    CHECK(coralCount(assets, sea) > 0);

    auto dry = reefFixture(assets, false, 4, 0);
    EQUAL(coralCount(assets, dry), 0, "dry shelf");
    auto deep = reefFixture(assets, true, 8, 0);
    EQUAL(coralCount(assets, deep), 0, "deep shelf");
    auto fresh = reefFixture(assets, true, 4, 3);
    EQUAL(coralCount(assets, fresh), 0, "freshwater lake");
    auto cold = reefFixture(assets, true, 4, 0, 8);
    EQUAL(coralCount(assets, cold), 0, "cold shelf");
}

TEST(coral_natural_seed_probe) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto settings = WorldGenSettings::fromSeed(90);
    settings.width = 6;
    settings.height = 6;
    WorldGenerator generator;
    const World world =
        generator.generate(settings, &assets, [] { return false; });
    const auto& coral =
        assets.getStorage<Flora>()
            .items[assets.getStorage<Flora>().indexByName.at("flora.coral")];
    const FloraSpeciesTable table(assets);
    int flagged = 0, count = 0;
    for (const auto& region : world.regions)
        if (region.hasOperation(TerrainOp::Reef))
            CHECK(region.land == LandType::WATER ||
                  region.land == LandType::DEEP_WATER ||
                  region.land == LandType::SHORE);
    for (int rz = 0; rz < world.height && count == 0; ++rz)
        for (int rx = 0; rx < world.width && count == 0; ++rx) {
            const auto& region = world.regions[size_t(rz) * world.width + rx];
            if (!region.hasOperation(TerrainOp::Reef) ||
                region.temperature_c <= 20)
                continue;
            ++flagged;
            const Vec2u site{unsigned(rx), unsigned(rz)};
            const auto terrain =
                TerrainNeighborhood::capture(world, site, assets);
            for (unsigned cz = site.y * CHUNKS_PER_REGION;
                 cz < (site.y + 1) * CHUNKS_PER_REGION && count == 0; ++cz)
                for (unsigned cx = site.x * CHUNKS_PER_REGION;
                     cx < (site.x + 1) * CHUNKS_PER_REGION && count == 0;
                     ++cx) {
                    TerrainSampler sampler(terrain);
                    const auto columns = sampler.columns(cx, cz);
                    const unsigned slab =
                        unsigned(columns.columns[0].surface_y / Chunk::SIZE_Y);
                    const FloraGenerationInput input{
                        &table, &terrain, &columns, {cx, slab, cz},
                        9001,   nullptr,  9001};
                    for (const auto& plant : generateFlora(input).instances)
                        if (plant.species == coral.id) ++count;
                }
        }
    std::cout << "coral natural seed 90 flagged " << flagged << " plants "
              << count << " version " << WorldMeta::GeneratorVersion << "\n";
    CHECK(flagged > 0);
    CHECK(count > 0);
}
