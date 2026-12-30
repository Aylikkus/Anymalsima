#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

#include "flora_assets.hpp"
#include "serialization/file_io.hpp"
#include "test.hpp"
#include "world/generation/features/catalog.hpp"
#include "world/generation/features/definition.hpp"
#include "world/generation/features/load.hpp"
#include "world/generation/features/soil_effects.hpp"
#include "world/generation/terrain_sampler.hpp"
#include "world/generation/world_generator.hpp"
#include "world/preview/preview_build.hpp"
#include "world/preview/preview_symbols.hpp"
#include "world/save/world_map_codec.hpp"

namespace {
std::vector<features::Definition> readFeatureDefinitions(
    const std::filesystem::path& root, const std::string& extra = {}) {
    std::vector<features::Definition> definitions;
    auto manifest = FileIO::readJson(root / "assets/definitions.json");
    for (const auto& group : manifest.at("data")) {
        if (group.at("type") != features::Catalog::TypeName) continue;
        for (const auto& path : group.at("files")) {
            const auto file = path.get<std::string>();
            definitions.push_back(
                features::parse(file, FileIO::readJson(root / file).dump()));
        }
    }
    if (!extra.empty())
        definitions.push_back(
            features::parse("tests/fixtures/features/test_only_mod.json",
                            FileIO::readJson(root / extra).dump()));
    return definitions;
}

World generate(const WorldGenSettings& settings, test::FloraAssets& assets,
               const std::shared_ptr<const features::Catalog>& catalog) {
    return WorldGenerator{}.generate(
        settings, &assets, [] { return false; }, {}, catalog);
}

bool anyModRegion(const World& world) {
    const features::Reference key("mod:terraced_ash");
    for (const auto& region : world.regions)
        if (region.hasFeature(key, world.featureContext.get())) return true;
    return false;
}

}  // namespace

TEST(feature_mod_roundtrip) {
    const auto root = std::filesystem::path(ASSET_ROOT);
    const std::vector<uint8_t> topPixels{
        255, 0,   0,   255, 0,   255, 0,   255, 0,   0,   255,
        255, 255, 255, 0,   255, 0,   255, 255, 255, 255, 0,
        255, 255, 128, 0,   128, 255, 255, 128, 0,   255};
    const std::vector<uint8_t> sidePixels{
        10,  20,  30,  255, 40,  50,  60,  255, 70,  80,  90,
        255, 100, 110, 120, 255, 130, 140, 150, 255, 160, 170,
        180, 255, 190, 200, 210, 255, 220, 230, 240, 255};
    auto makeAssets = [&] {
        auto assets = std::make_unique<test::FloraAssets>();
        test::loadFeatureContent(*assets);
        assets->addTexture("features.mod_top", 4, 2, topPixels);
        assets->addTexture("features.mod_side", 2, 4, sidePixels);
        return assets;
    };
    auto assets = makeAssets();

    const auto baseDefinitions = readFeatureDefinitions(root);
    const auto modDefinitions = readFeatureDefinitions(
        root, "tests/fixtures/features/test_only_mod.json");
    auto baseCatalog = features::compile(baseDefinitions, assets.get());
    auto modCatalog = features::compile(modDefinitions, assets.get());
    const auto modId = modCatalog->findFeature("mod:terraced_ash");
    CHECK(modId.has_value());
    const auto modRef = modCatalog->references[*modId];
    CHECK(modCatalog->findFeature("mod:terraced_ash") ==
          modCatalog->findFeature("mod:terraced_ash"));
    const auto ash =
        modCatalog->materialBlock(*modId, features::MaterialRole::Ash);
    EQUAL(int(ash), int(assets->getStorage<Block>().get("blocks.sand").id),
          "mod alternate ash material");
    CHECK(modCatalog->atlases[*modId]);
    const auto& atlas = *modCatalog->atlases[*modId];
    CHECK(atlas.topDown && atlas.side);
    CHECK(atlas.topDown->image && atlas.side->image);
    EQUAL(atlas.topDown->image->width, 4, "top icon width");
    EQUAL(atlas.topDown->image->height, 2, "top icon height");
    EQUAL(atlas.side->image->width, 2, "side icon width");
    EQUAL(atlas.side->image->height, 4, "side icon height");
    CHECK(atlas.topDown->image->rgba == topPixels);
    CHECK(atlas.side->image->rgba == sidePixels);
    EQUAL(atlas.topDown->pivotX, 0.25, "top pivot x");
    EQUAL(atlas.topDown->pivotY, 0.75, "top pivot y");
    EQUAL(atlas.side->pivotX, 0.5, "side pivot x");
    EQUAL(atlas.side->pivotY, 0.9, "side pivot y");
    EQUAL(atlas.topDown->minPx, 6, "top min px");
    EQUAL(atlas.topDown->maxPx, 24, "top max px");
    EQUAL(atlas.side->minPx, 8, "side min px");
    EQUAL(atlas.side->maxPx, 28, "side max px");
    // Presentation metadata stays outside the canonical generation snapshot.
    CHECK(modCatalog->snapshot.size() == baseCatalog->snapshot.size() + 1);

    for (const auto shape : {WorldShape::Torus, WorldShape::SphereOctahedral}) {
        auto settings = WorldGenSettings::fromSeed(20261212);
        settings.width = settings.height = 8;
        settings.setShape(shape);
        auto base = generate(settings, *assets, baseCatalog);
        auto removed =
            generate(settings, *assets,
                     features::compile(baseDefinitions, assets.get()));
        CHECK(world_map_codec::encode(base) ==
              world_map_codec::encode(removed));
        auto withMod = generate(settings, *assets, modCatalog);
        CHECK(anyModRegion(withMod));
        CHECK(world_map_codec::encode(withMod) !=
              world_map_codec::encode(base));

        features::Reference key("mod:terraced_ash");
        size_t modRegions = 0;
        int baseSurface = 0, modSurface = 0;
        bool compositeChanged = false, effectChanged = false;
        bool materialApplied = false;
        const uint8_t sand = ash;
        for (size_t i = 0; i < withMod.regions.size(); ++i) {
            const auto& region = withMod.regions[i];
            if (!region.hasFeature(key, withMod.featureContext.get())) continue;
            ++modRegions;
            const auto dataBase =
                TerrainNeighborhood::capture(base, region.coord, *assets);
            const auto dataMod =
                TerrainNeighborhood::capture(withMod, region.coord, *assets);
            const int centerX = int(region.coord.x) * TerrainTuning::RegionX +
                                TerrainTuning::RegionX / 2;
            const int centerZ = int(region.coord.y) * TerrainTuning::RegionZ +
                                TerrainTuning::RegionZ / 2;
            const double baseY =
                TerrainSampler(dataBase).surface(centerX, centerZ);
            const double modY =
                TerrainSampler(dataMod).surface(centerX, centerZ);
            CHECK(std::isfinite(modY));
            if (modY != baseY) compositeChanged = true;
            if (!baseSurface) baseSurface = int(std::floor(baseY));
            if (!modSurface) modSurface = int(std::floor(modY));
            const auto weights = withMod.vegetationAt(centerX, centerZ);
            const auto channel =
                std::ranges::find(modCatalog->weightKeys, "mod:terraced_ash");
            CHECK(channel != modCatalog->weightKeys.end());
            CHECK(weights.channels[size_t(
                      channel - modCatalog->weightKeys.begin())] > 0.f);
            if (withMod.soilQualityAt(centerX, centerZ) <=
                base.soilQualityAt(centerX, centerZ))
                effectChanged = true;
            if (!materialApplied) {
                TerrainSampler sampler(dataMod);
                const auto columns = sampler.columns(
                    region.coord.x * CHUNKS_PER_REGION + CHUNKS_PER_REGION / 2,
                    region.coord.y * CHUNKS_PER_REGION + CHUNKS_PER_REGION / 2);
                for (const auto& column : columns.columns)
                    if (column.soil.count > 0 &&
                        column.soil.layers[0].block_id == sand)
                        materialApplied = true;
            }
        }
        CHECK(modRegions > 0);
        CHECK(compositeChanged || baseSurface != modSurface);
        CHECK(effectChanged);
        CHECK(materialApplied);

        const auto bytes = world_map_codec::encode(withMod);
        auto loaded = world_map_codec::decode(bytes, assets.get());
        CHECK(loaded.featureContext->catalog->findFeature("mod:terraced_ash"));
        CHECK(anyModRegion(loaded));
        CHECK(world_map_codec::encode(loaded) == bytes);

        // Both authored texture views are present on the generated symbol and
        // the creation atlas succeeds against the test-only presentation.
        preview_build::AtlasInput input;
        input.world = &withMod;
        input.assets = assets.get();
        input.featureSeed = settings.feature_seed;
        input.featureContext = withMod.featureContext;
        preview_atlas::Input request;
        request.pixelWidth = request.pixelHeight = 128;
        const auto atlasImage = preview_build::buildAtlasFrame(
            input, request, [] { return false; });
        CHECK(atlasImage.success && atlasImage.symbols);
        const auto found = std::ranges::find_if(
            atlasImage.symbols->featureSymbols, [](const auto& symbol) {
                return symbol.featureKey == "mod:terraced_ash";
            });
        CHECK(found != atlasImage.symbols->featureSymbols.end());
        CHECK(found->hasTopDown && found->hasSide);
        CHECK(found->topDown.image && found->side.image);
        CHECK(found->topDown.image->rgba == topPixels);
        CHECK(found->side.image->rgba == sidePixels);
    }
}
