#include <cstdint>
#include <string>
#include <vector>

#include "flora_assets.hpp"
#include "serialization/file_io.hpp"
#include "test.hpp"
#include "world/generation/features/catalog.hpp"
#include "world/generation/features/definition.hpp"
#include "world/generation/features/load.hpp"

namespace {

const std::string featureBase = R"({
  "schema_version": 1,
  "id": "mod:atlas_test",
  "placement": [{
    "topology": "torus", "stage": "regional", "strategy": "per_region",
    "when": {"all": [{"field": "land", "in": ["plains"]}]}
  }]
})";

features::Definition withAtlas(const Json& atlas) {
    Json doc = Json::parse(featureBase);
    doc["atlas"] = atlas;
    return features::parse("atlas.json", doc.dump());
}

Json validAtlas() {
    return Json::parse(R"({
      "anchor": "region",
      "priority": 12,
      "layer": -2,
      "top_down": {
        "texture": "features.test_top", "pivot": [0.25, 0.75],
        "min_px": 4, "max_px": 18
      },
      "side": {
        "style": "mountain_profile", "pivot": [0.5, 0.66],
        "min_px": 8, "max_px": 24
      }
    })");
}

void rejectAtlasText(const std::string& atlas, const std::string& reason) {
    auto doc = featureBase;
    doc.insert(doc.rfind('}'), ",\"atlas\":" + atlas);
    try {
        (void)features::parse("atlas.json", doc);
    } catch (const std::runtime_error& error) {
        const std::string message = error.what();
        CHECK(message.find("atlas.json [mod:atlas_test] $.atlas") !=
              std::string::npos);
        CHECK(message.find(reason) != std::string::npos);
        return;
    }
    throw std::runtime_error("accepted invalid atlas: " + atlas);
}

void rejectAtlas(const Json& atlas, const std::string& reason) {
    rejectAtlasText(atlas.dump(), reason);
}

}  // namespace

TEST(feature_atlas_schema_and_revision) {
    auto def = withAtlas(validAtlas());
    CHECK(def.atlas.has_value());
    const auto& atlas = *def.atlas;
    CHECK(atlas.anchor == features::AtlasAnchor::Region);
    EQUAL(atlas.priority, int16_t(12), "atlas priority");
    EQUAL(atlas.layer, int16_t(-2), "atlas layer");
    CHECK(atlas.topDown &&
          atlas.topDown->source == features::AtlasViewSource::Texture);
    EQUAL(atlas.topDown->texture, std::string("features.test_top"),
          "top texture key");
    EQUAL(atlas.topDown->pivotX, 0.25, "pivot x");
    EQUAL(atlas.topDown->pivotY, 0.75, "pivot y");
    EQUAL(atlas.topDown->minPx, 4, "min px");
    EQUAL(atlas.topDown->maxPx, 18, "max px");
    CHECK(atlas.side &&
          atlas.side->source == features::AtlasViewSource::Procedural);
    CHECK(atlas.side->style == features::ProceduralStyle::MountainProfile);

    // Presentation is not part of the canonical generation snapshot.
    auto snapshot = Json::parse(def.snapshot);
    CHECK(!snapshot.contains("atlas"));
    auto copy = features::parse("copy.json", def.snapshot);
    CHECK(!copy.atlas);
    EQUAL(copy.snapshot, def.snapshot, "atlas excluded from snapshot");

    test::FloraAssets assets;
    std::vector<uint8_t> pixels(32, 200);
    pixels[0] = 255;
    assets.addTexture("features.test_top", 4, 2, pixels);
    auto catalog = features::compile({def}, &assets);
    CHECK(catalog->presentationRevision != 0);
    CHECK(catalog->atlases.size() == 1 && catalog->atlases[0]);
    const auto& compiled = *catalog->atlases[0];
    CHECK(compiled.anchor == features::AtlasAnchor::Region);
    EQUAL(compiled.priority, int16_t(12), "compiled priority");
    EQUAL(compiled.layer, int16_t(-2), "compiled layer");
    CHECK(compiled.topDown && compiled.topDown->image);
    EQUAL(compiled.topDown->image->width, 4, "image width");
    EQUAL(compiled.topDown->image->height, 2, "image height");
    EQUAL(compiled.topDown->image->rgba.size(), 32u, "image bytes");
    // Compiling copies the pixels into immutable catalog-owned storage.
    assets.fakeTextures["features.test_top"].rgba[0] = 9;
    EQUAL(compiled.topDown->image->rgba[0], uint8_t(255), "copied pixels");

    test::FloraAssets changedPixels;
    std::vector<uint8_t> changedPixelsBytes(32, 17);
    changedPixels.addTexture("features.test_top", 4, 2, changedPixelsBytes);
    auto changedCatalog = features::compile({def}, &changedPixels);
    CHECK(changedCatalog->presentationRevision !=
          catalog->presentationRevision);
    CHECK(changedCatalog->snapshot == catalog->snapshot);

    auto changedMeta = validAtlas();
    changedMeta["priority"] = 13;
    auto metaCatalog = features::compile({withAtlas(changedMeta)}, &assets);
    CHECK(metaCatalog->presentationRevision != catalog->presentationRevision);

    // Omitted views and default fields compile without an image.
    auto minimal = withAtlas(Json::parse(
        R"({"top_down":{"style":"caldera","min_px":6,"max_px":30}})"));
    auto minimalCatalog = features::compile({minimal}, &assets);
    CHECK(minimalCatalog->atlases[0] && minimalCatalog->atlases[0]->topDown);
    CHECK(!minimalCatalog->atlases[0]->side);
    EQUAL(minimalCatalog->atlases[0]->topDown->pivotX, 0.5, "default pivot");
    EQUAL(minimalCatalog->atlases[0]->topDown->image, nullptr,
          "no texture image");
    // Atlas-free catalogs keep the untouched revision.
    auto bare = features::parse("bare.json", featureBase);
    auto bareCatalog = features::compile({bare}, &assets);
    EQUAL(bareCatalog->presentationRevision, uint64_t(0), "bare revision");

    // The shipped volcano selects both procedural styles without an image.
    test::FloraAssets shippedAssets;
    test::loadFeatureContent(shippedAssets);
    features::loadCatalog(shippedAssets,
                          FileIO::readJson(ITEM_MANIFEST_PATH).at("data"),
                          ASSET_ROOT);
    auto shipped = shippedAssets.getCatalog<features::Catalog>();
    auto volcano = shipped->findFeature("base:volcano");
    CHECK(volcano && *volcano < shipped->atlases.size());
    const auto& shippedAtlas = shipped->atlases[*volcano];
    CHECK(shippedAtlas);
    CHECK(shippedAtlas->topDown &&
          shippedAtlas->topDown->style == features::ProceduralStyle::Caldera);
    CHECK(shippedAtlas->side && shippedAtlas->side->style ==
                                    features::ProceduralStyle::MountainProfile);
    CHECK(shipped->presentationRevision != 0);
}

TEST(feature_atlas_errors) {
    rejectAtlas(Json::array(), "expected object");
    rejectAtlas(Json::parse(R"({})"), "expected top_down or side");
    rejectAtlas(Json::parse(R"({"extra":1})"), "unknown field");
    rejectAtlas(Json::parse(R"({"top_down":{"min_px":4,"max_px":8}})"),
                "expected exactly one of texture or style");
    rejectAtlas(Json::parse(R"({
      "top_down":{"texture":"a","style":"caldera","min_px":4,"max_px":8}
    })"),
                "expected exactly one of texture or style");
    rejectAtlas(Json::parse(R"({
      "top_down":{"style":"mountain_profile","min_px":4,"max_px":8}
    })"),
                "mountain_profile is side only");
    rejectAtlas(Json::parse(R"({
      "side":{"style":"caldera","min_px":4,"max_px":8}
    })"),
                "caldera is top_down only");
    rejectAtlas(Json::parse(R"({
      "top_down":{"style":"unknown","min_px":4,"max_px":8}
    })"),
                "unknown procedural style");
    rejectAtlas(Json::parse(R"({"anchor":"screen","top_down":{
      "style":"caldera","min_px":4,"max_px":8}})"),
                "expected owner or region");
    rejectAtlas(Json::parse(R"({
      "top_down":{"texture":"Bad Key","min_px":4,"max_px":8}
    })"),
                "expected texture key");
    rejectAtlas(Json::parse(R"({
      "top_down":{"texture":"features.a","min_px":0,"max_px":8}
    })"),
                "integer out of range");
    rejectAtlas(Json::parse(R"({
      "top_down":{"texture":"features.a","min_px":9,"max_px":8}
    })"),
                "width bounds out of order");
    rejectAtlas(Json::parse(R"({
      "top_down":{"texture":"features.a","min_px":4,"max_px":257}
    })"),
                "integer out of range");
    rejectAtlas(Json::parse(R"({
      "top_down":{"texture":"features.a","min_px":4,"max_px":8,
                  "pivot":[0.5]}
    })"),
                "expected two normalized coordinates");
    rejectAtlas(Json::parse(R"({
      "top_down":{"texture":"features.a","min_px":4,"max_px":8,
                  "pivot":[0.5,1.2]}
    })"),
                "number out of range");
    rejectAtlasText(R"({
      "top_down":{"texture":"features.a","min_px":4,"max_px":8},
      "top_down":{"texture":"features.b","min_px":4,"max_px":8}
    })",
                    "duplicate key");
    rejectAtlasText(R"({
      "top_down":{"texture":"features.a","texture":"features.b",
                  "min_px":4,"max_px":8}
    })",
                    "duplicate key");

    auto def = withAtlas(validAtlas());
    auto rejectsCompile = [&](test::FloraAssets& assets,
                              const std::string& reason) {
        try {
            features::compile({def}, &assets);
        } catch (const std::runtime_error& error) {
            const std::string message = error.what();
            CHECK(message.find("atlas.json [mod:atlas_test] $.atlas") !=
                  std::string::npos);
            CHECK(message.find(reason) != std::string::npos);
            return;
        }
        throw std::runtime_error("accepted invalid texture reference");
    };
    test::FloraAssets none;
    rejectsCompile(none, "unknown texture");
    try {
        (void)features::compile({def}, nullptr);
        throw std::runtime_error("accepted texture without assets");
    } catch (const std::runtime_error& error) {
        CHECK(std::string(error.what()).find("missing texture registry") !=
              std::string::npos);
    }
    test::FloraAssets empty;
    empty.addTexture("features.test_top", 0, 1);
    rejectsCompile(empty, "invalid texture size");
    test::FloraAssets large;
    large.addTexture("features.test_top", 513, 1);
    rejectsCompile(large, "exceeds 512");
    test::FloraAssets shortPixels;
    shortPixels.fakeTextures["features.test_top"] = {4, 2, {1, 2, 3}};
    rejectsCompile(shortPixels, "truncated texture pixels");
}

#include <iostream>
#include <span>

#include "feature_atlas.hpp"
#include "utils/sha256.hpp"
#include "world/preview/preview_raster.hpp"

namespace {

std::string rasterDigest(const std::vector<uint8_t>& bytes) {
    return anym::sha256::hexDigest(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

PreviewCell atlasLandCell(float height = 0.55f) {
    PreviewCell cell;
    cell.height = height;
    cell.humidity = 0.3f;
    cell.temperatureC = 12.0f;
    cell.land = int8_t(LandType::PLAINS);
    cell.vegetation = int8_t(VegetationType::GRASS);
    return cell;
}

PreviewCell atlasWaterCell(float height = 0.3f) {
    PreviewCell cell;
    cell.height = height;
    cell.humidity = 0.5f;
    cell.temperatureC = 10.0f;
    cell.land = int8_t(LandType::DEEP_WATER);
    cell.flags |= PreviewCell::Wet;
    return cell;
}

std::vector<PreviewCell> baselineCells(int regions, bool sphere) {
    const int n = regions * regions;
    std::vector<PreviewCell> cells(size_t(n), PreviewCell{});
    for (int z = 0; z < regions; ++z)
        for (int x = 0; x < regions; ++x) {
            PreviewCell cell = atlasLandCell(0.62f);
            cell.landHeightM = 180;
            if (!sphere && x == 5 && z == 5) {
                cell.features = uint32_t(FeatureMask::VOLCANO);
                cell.landHeightM = 420;
            }
            if (!sphere && x == 10 && z == 10) {
                cell.features = uint32_t(FeatureMask::VOLCANO);
                cell.landHeightM = 620;
                cell.temperatureC = -25.0f;
            }
            if (!sphere && x == 12 && z == 3) {
                cell = atlasWaterCell(0.35f);
                cell.features = uint32_t(FeatureMask::VOLCANO);
                cell.landHeightM = 420;
            }
            if (sphere && x == 0 && (z == 6 || z == 25)) {
                cell.height = 0.75f;
                cell.features = uint32_t(FeatureMask::VOLCANO);
                cell.landHeightM = 420;
            }
            cells[size_t(z) * regions + x] = cell;
        }
    return cells;
}

preview_raster::Request baselineRequest(int regions, int pixels,
                                        const std::vector<PreviewCell>& cells) {
    preview_raster::Request request;
    request.regionsX = regions;
    request.regionsZ = regions;
    request.wrap = WorldWrap::fromRegions(regions, regions);
    request.x0 = 0.0;
    request.z0 = 0.0;
    request.x1 = regions;
    request.z1 = regions;
    request.pixelWidth = pixels;
    request.pixelHeight = pixels;
    request.maxRefinedPixels = 0;
    request.refineSamplesPerAxis = 3;
    request.outline = false;
    request.cellAt = [cells, regions](int x, int z) {
        const int cx = int(WorldWrap::mod(x, regions));
        const int cz = int(WorldWrap::mod(z, regions));
        return cells[size_t(cz) * regions + cx];
    };
    request.presentation = test::volcanoPresentation();
    return request;
}

}  // namespace

TEST(feature_atlas_base_raster_parity) {
    {
        constexpr int regions = 16;
        constexpr int pixels = 512;
        const auto cells = baselineCells(regions, false);
        auto request = baselineRequest(regions, pixels, cells);
        request.drawSymbols = true;
        request.featureSeed = 90;
        request.illustratedAtlas = true;
        request.smoothSurface = true;
        std::vector<uint8_t> terrain;
        request.terrainRgba = &terrain;
        const auto illustrated = preview_raster::rasterize(request);
        EQUAL(rasterDigest(illustrated.rgba),
              std::string("2838eafe3b588f463a0157af082dc3b3e00710b12064a1ecf5ba"
                          "07696a768516"),
              "illustrated side atlas pixels");
        EQUAL(rasterDigest(terrain),
              std::string("a15c74337c430382580e73d2f77130cc2f65861b2d50287f7fbb"
                          "ec1de719cdf2"),
              "pre-migration terrain buffer");

        request.drawSymbols = false;
        request.terrainRgba = nullptr;
        const auto bare = preview_raster::rasterize(request);
        EQUAL(rasterDigest(bare.rgba),
              std::string("a15c74337c430382580e73d2f77130cc2f65861b2d50287f7fbb"
                          "ec1de719cdf2"),
              "terrain-only output");

        request = baselineRequest(regions, pixels, cells);
        request.drawSymbols = true;
        request.featureSeed = 90;
        request.illustratedAtlas = false;
        request.smoothSurface = true;
        const auto simple = preview_raster::rasterize(request);
        EQUAL(rasterDigest(simple.rgba),
              std::string("9a91f4975def6b511130f7961c0bfd562bff5ce537f4c2b9b5ef"
                          "54cd3f19e9d9"),
              "simple side atlas pixels");
        request.overheadSymbols = true;
        const auto overhead = preview_raster::rasterize(request);
        EQUAL(rasterDigest(overhead.rgba),
              std::string("d5859486def8440b9be40cf87471e083783201a62d7654b83789"
                          "52d31f9a3447"),
              "overhead atlas pixels");
    }
    {
        constexpr int regions = 16;
        constexpr int pixels = 512;
        const auto cells = baselineCells(regions, false);
        auto request = baselineRequest(regions, pixels, cells);
        request.drawSymbols = true;
        request.featureSeed = 90;
        request.illustratedAtlas = true;
        request.smoothSurface = true;
        request.periodicAtlas = true;
        request.planetSymbols = true;
        request.overheadSymbols = true;
        std::vector<uint8_t> planet;
        request.planetRgba = &planet;
        CHECK(!preview_raster::rasterize(request).empty());
        EQUAL(rasterDigest(planet),
              std::string("f36d19bf0ea8468a920d6d15298973ef61d3300782c44e01c291"
                          "79745ed940d7"),
              "torus planet pixels");
    }
    {
        constexpr int regions = 32;
        constexpr int pixels = 128;
        const auto cells = baselineCells(regions, true);
        auto request = baselineRequest(regions, pixels, cells);
        request.wrap = {};
        request.sphere = true;
        request.illustratedAtlas = true;
        request.periodicAtlas = false;
        request.drawSymbols = true;
        request.featureSeed = 90;
        std::vector<uint8_t> terrain, planet;
        request.terrainRgba = &terrain;
        request.planetRgba = &planet;
        CHECK(!preview_raster::rasterize(request).empty());
        EQUAL(rasterDigest(planet),
              std::string("7164c56fd5412deaeff7067d1674f84a1c1af3f8dd5183cbf3c4"
                          "915f50b249ab"),
              "sphere planet pixels");
        EQUAL(rasterDigest(terrain),
              std::string("4ed3a8a428258f745000856bc73281ee8704dfd63a682d91a7b8"
                          "4511f49ea5b1"),
              "pre-migration sphere terrain");
    }
}
