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
#include "selector_fixture.hpp"
#include "utils/feature_labels.hpp"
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
                cell.features = TerrainOp::Cone;
                cell.landHeightM = 420;
            }
            if (!sphere && x == 10 && z == 10) {
                cell.features = TerrainOp::Cone;
                cell.landHeightM = 620;
                cell.temperatureC = -25.0f;
            }
            if (!sphere && x == 12 && z == 3) {
                cell = atlasWaterCell(0.35f);
                cell.features = TerrainOp::Cone;
                cell.landHeightM = 420;
            }
            if (sphere && x == 0 && (z == 6 || z == 25)) {
                cell.height = 0.75f;
                cell.features = TerrainOp::Cone;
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
    request.featureContext = test::selectorContext();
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

#include <algorithm>
#include <cmath>

#include "test_assets.hpp"
#include "world/generation/features/context.hpp"
#include "world/preview/preview_build.hpp"
#include "world/preview/preview_symbols.hpp"
#include "world/save/world_map_codec.hpp"
#include "world/world.hpp"

namespace {

features::Definition atlasModFeature(const std::string& key, Json atlas) {
    Json doc = Json::parse(R"({
      "schema_version": 1,
      "id": "mod:unused",
      "placement": [{
        "topology": "torus", "stage": "regional", "strategy": "per_region",
        "when": {"all": [{"field": "land", "in": ["plains"]}]}
      }]
    })");
    doc["id"] = key;
    doc["atlas"] = std::move(atlas);
    return features::parse(key + ".json", doc.dump());
}

Json textureView(const std::string& texture, Json pivot, int minPx, int maxPx) {
    return Json{{"texture", texture},
                {"pivot", std::move(pivot)},
                {"min_px", minPx},
                {"max_px", maxPx}};
}

std::vector<uint8_t> spriteA() {
    return {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255,
            255, 0, 0, 128, 0, 255, 0, 128, 0, 0, 255, 128, 0,   0,   0,   0};
}

std::vector<uint8_t> spriteB() {
    return {255, 0,   255, 255, 255, 255, 0, 255, 0,   255, 255,
            255, 255, 128, 0,   255, 128, 0, 255, 255, 0,   255,
            128, 255, 255, 0,   0,   255, 0, 0,   255, 255};
}

features::Context modContext(std::shared_ptr<const features::Catalog> catalog,
                             features::Pool pool) {
    features::Context context;
    context.catalog = std::move(catalog);
    context.shape = WorldShape::Torus;
    context.seed = 90;
    context.pool = std::move(pool);
    return context;
}

struct ModPool {
    features::Pool pool;
    features::Set add(std::initializer_list<const char*> keys) {
        features::Members members;
        for (const char* key : keys) members.push_back(features::token(key));
        std::sort(members.begin(), members.end());
        const uint32_t index = uint32_t(pool.sets.size());
        pool.sets.push_back(std::move(members));
        features::Set set;
        set.overflow = index;
        return set;
    }
};

Color atlasPixel(const preview_raster::Image& image, int x, int y) {
    const size_t index = size_t(y) * image.width + size_t(x);
    return {image.rgba[index * 4 + 0], image.rgba[index * 4 + 1],
            image.rgba[index * 4 + 2], image.rgba[index * 4 + 3]};
}

bool sameColor(const Color& a, const Color& b) {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

std::vector<PreviewCell> atlasCells(int regions, int width, int height) {
    std::vector<PreviewCell> cells(size_t(width) * size_t(height),
                                   atlasLandCell());
    for (int z = 0; z < height; ++z)
        for (int x = 0; x < width; ++x) {
            PreviewCell& cell = cells[size_t(z) * width + x];
            cell.landHeightM = 180;
            cell.temperatureC = 12.0f;
            cell.humidity = .3f;
            (void)regions;
        }
    return cells;
}

preview_raster::Request atlasRequest(
    int regions, int pixels, const std::vector<PreviewCell>& cells,
    const features::Catalog* catalog,
    std::shared_ptr<const features::Context> context) {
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
    request.outline = false;
    request.drawSymbols = true;
    request.featureSeed = 90;
    request.presentation = catalog;
    request.featureContext = std::move(context);
    request.cellAt = [cells, regions](int x, int z) {
        const int cx = int(WorldWrap::mod(x, regions));
        const int cz = int(WorldWrap::mod(z, regions));
        return cells[size_t(cz) * regions + cx];
    };
    return request;
}

int channelBlend(int base, int target, double alpha) {
    return int(std::lround(base + (target - base) * alpha));
}

int changedWidth(const preview_raster::Image& with,
                 const preview_raster::Image& bare, int x0, int x1) {
    int minX = 1 << 30, maxX = -1;
    for (int y = 0; y < with.height; ++y)
        for (int x = x0; x < x1; ++x) {
            const size_t i = (size_t(y) * with.width + size_t(x)) * 4;
            if (with.rgba[i] == bare.rgba[i] &&
                with.rgba[i + 1] == bare.rgba[i + 1] &&
                with.rgba[i + 2] == bare.rgba[i + 2])
                continue;
            minX = std::min(minX, x);
            maxX = std::max(maxX, x);
        }
    return maxX >= minX ? maxX - minX + 1 : 0;
}

}  // namespace

TEST(feature_atlas_texture_sprite_orientation_and_alpha) {
    test::FloraAssets assets;
    assets.addTexture("features.a", 4, 2, spriteA());
    assets.addTexture("features.b", 2, 4, spriteB());
    Json atlas{
        {"anchor", "region"},
        {"top_down",
         textureView("features.a", Json::array({0.25, 0.25}), 8, 8)},
        {"side", textureView("features.b", Json::array({0.5, 0.75}), 8, 8)}};
    auto catalog =
        features::compile({atlasModFeature("mod:icon", atlas)}, &assets);
    ModPool pool;
    const auto selected = pool.add({"mod:icon"});
    auto context = std::make_shared<const features::Context>(
        modContext(catalog, std::move(pool.pool)));
    auto cells = atlasCells(4, 4, 4);
    cells[size_t(1) * 4 + 1].features = selected;

    auto request = atlasRequest(4, 128, cells, catalog.get(), context);
    auto top = request;
    top.overheadSymbols = true;
    request.drawSymbols = false;
    const auto bare = preview_raster::rasterize(request);
    CHECK(!bare.empty());
    const auto overhead = preview_raster::rasterize(top);
    CHECK(!overhead.empty());

    // Region (1,1) centre is pixel (48,48). The 4x2 sprite scales to 8x4.
    const int left = 46, topY = 47;
    CHECK(sameColor(atlasPixel(overhead, left, topY),
                    Color{255, 0, 0, 255}));  // "top-left opaque pixel"
    CHECK(sameColor(atlasPixel(overhead, left + 2, topY),
                    Color{0, 255, 0, 255}));  // "second source column"
    CHECK(sameColor(atlasPixel(overhead, left + 4, topY),
                    Color{0, 0, 255, 255}));  // "third source column"
    CHECK(sameColor(atlasPixel(overhead, left + 6, topY),
                    Color{255, 255, 255, 255}));  // "rightmost source column"
    const Color baseAlpha = atlasPixel(bare, left, topY + 2);
    const double alpha = 128.0 / 255.0;
    const Color expected{uint8_t(channelBlend(baseAlpha.r, 255, alpha)),
                         uint8_t(channelBlend(baseAlpha.g, 0, alpha)),
                         uint8_t(channelBlend(baseAlpha.b, 0, alpha)), 255};
    CHECK(sameColor(atlasPixel(overhead, left, topY + 2),
                    expected));  // "translucent source blends with terrain"
    CHECK(
        sameColor(atlasPixel(overhead, left + 7, topY + 3),
                  atlasPixel(bare, left + 7, topY + 3)));  // "transparent tail"

    // Side uses the independent 2x4 sprite at its own pivot.
    auto side = top;
    side.overheadSymbols = false;
    side.illustratedAtlas = false;
    const auto sideImage = preview_raster::rasterize(side);
    const int sideLeft = 44, sideTop = 36;
    CHECK(sameColor(atlasPixel(sideImage, sideLeft, sideTop),
                    Color{255, 0, 255, 255}));  // "side top-left"
    CHECK(sameColor(atlasPixel(sideImage, sideLeft + 4, sideTop),
                    Color{255, 255, 0, 255}));  // "side top-right"
    CHECK(sameColor(atlasPixel(sideImage, sideLeft, sideTop + 4),
                    Color{0, 255, 255, 255}));  // "side second row left"
    CHECK(sameColor(atlasPixel(sideImage, sideLeft, sideTop + 8),
                    Color{128, 0, 255, 255}));  // "side third row left"
    CHECK(sameColor(atlasPixel(sideImage, sideLeft + 4, sideTop + 12),
                    Color{0, 0, 255, 255}));  // "side bottom-right upright"
}

TEST(feature_atlas_single_view_ownerless_clamp_and_styles) {
    test::FloraAssets assets;
    assets.addTexture("features.a", 4, 2, spriteA());
    assets.addTexture("features.b", 2, 4, spriteB());
    Json topOnly{
        {"anchor", "owner"},
        {"top_down", textureView("features.a", Json::array({0.5, 0.5}), 8, 8)}};
    Json sideOnly{
        {"anchor", "region"},
        {"side", textureView("features.b", Json::array({0.5, 0.5}), 8, 8)}};
    Json clamp{{"anchor", "owner"},
               {"top_down",
                textureView("features.a", Json::array({0.5, 0.5}), 10, 20)}};
    Json caldera{{"anchor", "region"},
                 {"top_down", Json{{"style", "caldera"},
                                   {"pivot", {0.5, 0.5}},
                                   {"min_px", 6},
                                   {"max_px", 30}}}};
    Json mountain{{"anchor", "region"},
                  {"side", Json{{"style", "mountain_profile"},
                                {"pivot", {0.5, 0.66}},
                                {"min_px", 11},
                                {"max_px", 30}}}};
    auto noAtlas =
        features::parse("none.json",
                        R"({"schema_version":1,"id":"mod:none","placement":[{
          "topology":"torus","stage":"regional","strategy":"per_region",
          "when":{"all":[{"field":"land","in":["plains"]}]}}]})");
    auto catalog =
        features::compile({atlasModFeature("mod:top", topOnly),
                           atlasModFeature("mod:side", sideOnly),
                           atlasModFeature("mod:clamp", clamp),
                           atlasModFeature("mod:caldera", caldera),
                           atlasModFeature("mod:mountain", mountain), noAtlas},
                          &assets);

    ModPool pool;
    const auto topCell = pool.add({"mod:top"});
    const auto sideCell = pool.add({"mod:side"});
    const auto clampCell = pool.add({"mod:clamp"});
    const auto calderaCell = pool.add({"mod:caldera"});
    const auto mountainCell = pool.add({"mod:mountain"});
    const auto noneCell = pool.add({"mod:none"});
    auto context = std::make_shared<const features::Context>(
        modContext(catalog, std::move(pool.pool)));

    auto render = [&](std::vector<PreviewCell> cells, int pixels, bool overhead,
                      bool symbols) {
        auto request = atlasRequest(4, pixels, cells, catalog.get(), context);
        request.overheadSymbols = overhead;
        request.illustratedAtlas = false;
        request.drawSymbols = symbols;
        return preview_raster::rasterize(request);
    };
    auto changed = [](const preview_raster::Image& with,
                      const preview_raster::Image& bare) {
        int count = 0;
        for (size_t i = 0; i < with.rgba.size(); i += 4)
            if (with.rgba[i] != bare.rgba[i] ||
                with.rgba[i + 1] != bare.rgba[i + 1] ||
                with.rgba[i + 2] != bare.rgba[i + 2])
                ++count;
        return count;
    };
    auto withFeature = [&](int x, int z, features::Set set) {
        auto cells = atlasCells(4, 4, 4);
        cells[size_t(z) * 4 + x].features = set;
        return cells;
    };

    // Single-view declarations never substitute the other orientation.
    auto topCells = withFeature(1, 1, topCell);
    CHECK(changed(render(topCells, 128, true, true),
                  render(topCells, 128, true, false)) > 0);
    CHECK(changed(render(topCells, 128, false, true),
                  render(topCells, 128, false, false)) == 0);
    auto sideCells = withFeature(2, 1, sideCell);
    CHECK(changed(render(sideCells, 128, true, true),
                  render(sideCells, 128, true, false)) == 0);
    const auto sideImage = render(sideCells, 128, false, true);
    const auto sideBare = render(sideCells, 128, false, false);
    CHECK(changed(sideImage, sideBare) > 0);
    // Ownerless flags anchor on the region centre, here region (2,1) at
    // pixel (80,48).
    int sumX = 0, sumY = 0, count = 0;
    for (int y = 32; y < 64; ++y)
        for (int x = 64; x < 96; ++x) {
            if (sameColor(atlasPixel(sideImage, x, y),
                          atlasPixel(sideBare, x, y)))
                continue;
            sumX += x;
            sumY += y;
            ++count;
        }
    CHECK(count > 0);
    CHECK(std::abs(double(sumX) / count - 80.0) < 1.5);
    CHECK(std::abs(double(sumY) / count - 48.0) < 1.5);

    auto noneCells = withFeature(1, 2, noneCell);
    CHECK(changed(render(noneCells, 128, true, true),
                  render(noneCells, 128, true, false)) == 0);
    CHECK(changed(render(noneCells, 128, false, true),
                  render(noneCells, 128, false, false)) == 0);

    // Width clamps preserve aspect ratio at both ends.
    auto clampCells = withFeature(2, 2, clampCell);
    EQUAL(changedWidth(render(clampCells, 32, true, true),
                       render(clampCells, 32, true, false), 0, 32),
          10, "min width clamp");
    EQUAL(changedWidth(render(clampCells, 128, true, true),
                       render(clampCells, 128, true, false), 64, 96),
          20, "max width clamp");

    // A wet region suppresses land icons, matching the existing raster rule.
    auto wetCells = withFeature(1, 1, topCell);
    wetCells[1 * 4 + 1] = atlasWaterCell(.4f);
    wetCells[1 * 4 + 1].features = topCell;
    CHECK(changed(render(wetCells, 128, true, true),
                  render(wetCells, 128, true, false)) == 0);

    // Both procedural styles work under unrelated mod IDs.
    auto calderaCells = withFeature(2, 1, calderaCell);
    CHECK(changed(render(calderaCells, 128, true, true),
                  render(calderaCells, 128, true, false)) > 0);
    CHECK(changed(render(calderaCells, 128, false, true),
                  render(calderaCells, 128, false, false)) == 0);
    auto mountainCells = withFeature(3, 1, mountainCell);
    CHECK(changed(render(mountainCells, 128, false, true),
                  render(mountainCells, 128, false, false)) > 0);
    CHECK(changed(render(mountainCells, 128, true, true),
                  render(mountainCells, 128, true, false)) == 0);
}

TEST(feature_atlas_owner_dedup_priority_layer_and_clipping) {
    test::FloraAssets assets;
    assets.addTexture("features.a", 4, 2, spriteA());
    const auto cliffBytes = FileIO::readBytes(
        std::string(ASSET_ROOT) + "/assets/data/features/landforms/cliff.json");
    Json cliffDoc = Json::parse(std::string(
        reinterpret_cast<const char*>(cliffBytes.data()), cliffBytes.size()));
    cliffDoc["id"] = "mod:cliff";
    cliffDoc["atlas"] =
        Json{{"anchor", "owner"},
             {"top_down",
              textureView("features.a", Json::array({0.5, 0.5}), 10, 10)}};
    auto cliffDef = features::parse("cliff.json", cliffDoc.dump());
    auto catalog = features::compile({cliffDef}, &assets);
    ModPool pool;
    auto context = std::make_shared<const features::Context>(
        modContext(catalog, std::move(pool.pool)));
    auto multiCells = atlasCells(6, 6, 6);
    for (const auto& [x, z] :
         {std::pair{0, 0}, std::pair{1, 0}, std::pair{2, 0}, std::pair{1, 1}})
        multiCells[size_t(z) * 6 + x].features =
            features::Set(TerrainOp::Ridge);
    auto singleCells = atlasCells(6, 6, 6);
    singleCells[0].features = features::Set(TerrainOp::Ridge);
    preview_raster::Request multi =
        atlasRequest(6, 192, multiCells, catalog.get(), context);
    multi.overheadSymbols = true;
    preview_raster::Request single =
        atlasRequest(6, 192, singleCells, catalog.get(), context);
    single.overheadSymbols = true;
    const auto multiImage = preview_raster::rasterize(multi);
    const auto singleImage = preview_raster::rasterize(single);
    CHECK(!multiImage.empty());
    CHECK(multiImage.rgba == singleImage.rgba);
    auto bare = multi;
    bare.drawSymbols = false;
    CHECK(multiImage.rgba != preview_raster::rasterize(bare).rgba);

    // Priority, layer and stable key tie-breaks with opaque flat sprites.
    test::FloraAssets flatAssets;
    flatAssets.addTexture("features.red", 1, 1, {255, 0, 0, 255});
    flatAssets.addTexture("features.blue", 1, 1, {0, 0, 255, 255});
    auto flat = [](const char* key, const char* texture, int priority,
                   int layer) {
        Json atlas{
            {"anchor", "region"},
            {"priority", priority},
            {"layer", layer},
            {"top_down", textureView(texture, Json::array({0.5, 0.5}), 8, 8)}};
        return atlasModFeature(key, atlas);
    };
    auto flatCatalog =
        features::compile({flat("mod:a_red", "features.red", 10, 0),
                           flat("mod:b_blue", "features.blue", 5, 0),
                           flat("mod:c_blue_early", "features.blue", 5, 0),
                           flat("mod:d_red_late", "features.red", 10, 1),
                           flat("mod:alpha_red", "features.red", 0, 0),
                           flat("mod:zulu_blue", "features.blue", 0, 0)},
                          &flatAssets);
    ModPool flatPool;
    auto pair1 = flatPool.add({"mod:a_red", "mod:b_blue"});
    auto pair2 = flatPool.add({"mod:c_blue_early", "mod:d_red_late"});
    auto pair3 = flatPool.add({"mod:alpha_red", "mod:zulu_blue"});
    auto flatContext = std::make_shared<const features::Context>(
        modContext(flatCatalog, std::move(flatPool.pool)));
    auto flatCells = atlasCells(4, 4, 4);
    flatCells[1 * 4 + 1].features = pair1;
    flatCells[1 * 4 + 2].features = pair2;
    flatCells[2 * 4 + 1].features = pair3;
    preview_raster::Request compare =
        atlasRequest(4, 128, flatCells, flatCatalog.get(), flatContext);
    compare.overheadSymbols = true;
    const auto ordered = preview_raster::rasterize(compare);
    CHECK(sameColor(atlasPixel(ordered, 48, 48),
                    Color{255, 0, 0, 255}));  // "higher priority draws first"
    CHECK(sameColor(atlasPixel(ordered, 80, 48),
                    Color{0, 0, 255, 255}));  // "lower layer draws first"
    CHECK(sameColor(atlasPixel(ordered, 48, 80),
                    Color{255, 0, 0, 255}));  // "stable key orders equal rank"

    // Clipping at the frame edge does not wrap a second copy.
    Json clipAtlas{{"anchor", "region"},
                   {"top_down", textureView("features.a",
                                            Json::array({0.5, 0.5}), 30, 30)}};
    auto clipCatalog =
        features::compile({atlasModFeature("mod:clip", clipAtlas)}, &assets);
    ModPool clipPool;
    auto clipSelected = clipPool.add({"mod:clip"});
    auto clipContext = std::make_shared<const features::Context>(
        modContext(clipCatalog, std::move(clipPool.pool)));
    auto clipCells = atlasCells(4, 4, 4);
    clipCells[0].features = clipSelected;
    preview_raster::Request clip =
        atlasRequest(4, 64, clipCells, clipCatalog.get(), clipContext);
    clip.overheadSymbols = true;
    clip.periodicAtlas = false;
    auto clipBare = clip;
    clipBare.drawSymbols = false;
    const auto clipped = preview_raster::rasterize(clip);
    const auto base = preview_raster::rasterize(clipBare);
    bool leftChanged = false;
    for (int y = 0; y < clipped.height; ++y) {
        const size_t i = (size_t(y) * clipped.width) * 4;
        leftChanged |= clipped.rgba[i] != base.rgba[i] ||
                       clipped.rgba[i + 1] != base.rgba[i + 1] ||
                       clipped.rgba[i + 2] != base.rgba[i + 2];
    }
    CHECK(leftChanged);
    bool rightEdgeChanged = false;
    for (int y = 0; y < clipped.height; ++y) {
        const size_t i = (size_t(y) * clipped.width + clipped.width - 1) * 4;
        rightEdgeChanged |= clipped.rgba[i] != base.rgba[i] ||
                            clipped.rgba[i + 1] != base.rgba[i + 1] ||
                            clipped.rgba[i + 2] != base.rgba[i + 2];
    }
    CHECK(!rightEdgeChanged);
}

TEST(feature_atlas_spatial_scan_and_cancellation) {
    test::FloraAssets assets;
    assets.addTexture("features.a", 4, 2, spriteA());
    Json lakeAtlas{
        {"anchor", "region"},
        {"top_down", textureView("features.a", Json::array({0.5, 0.5}), 8, 8)}};
    Json doc = Json::parse(R"({
      "schema_version": 1,
      "id": "base:lake",
      "placement": [{
        "topology": "torus", "stage": "regional", "strategy": "per_region",
        "when": {"all": [{"field": "land", "in": ["plains"]}]}
      }]
    })");
    doc["atlas"] = lakeAtlas;
    auto lake = features::parse("lake.json", doc.dump());
    auto catalog = features::compile({lake}, &assets);
    ModPool pool;
    auto lakeSet = pool.add({"base:lake"});
    auto context = std::make_shared<const features::Context>(
        modContext(catalog, std::move(pool.pool)));
    World world;
    world.width = world.height = 8;
    world.genSettings = WorldGenSettings::fromSeed(90);
    world.genSettings.width = world.genSettings.height = 8;
    world.generatorVersion = WorldMeta::GeneratorVersion;
    world.setShape(WorldShape::Torus);
    world.featureContext = context;
    world.regions.resize(64);
    for (int z = 0; z < 8; ++z)
        for (int x = 0; x < 8; ++x) {
            Region& region = world.regions[size_t(z) * 8 + size_t(x)];
            region = test::regionAt(SEA_LEVEL_Y + 60);
            region.coord = {unsigned(x), unsigned(z)};
            region.land = LandType::PLAINS;
            region.vegetation = VegetationType::GRASS;
            region.temperature_c = 12.f;
            region.humidity = .3f;
        }
    for (const auto& [x, z] :
         {std::pair{1, 1}, std::pair{3, 2}, std::pair{7, 7}})
        world.regions[size_t(z) * 8 + size_t(x)].features = lakeSet;

    const auto collected =
        preview_symbols::collectFeatureSymbols(world, catalog.get());
    EQUAL(collected.size(), 3u, "one symbol per marked region");
    auto cellAt = [&](int x, int z) {
        const Region& region = world.regions[size_t(WorldWrap::mod(z, 8)) * 8 +
                                             size_t(WorldWrap::mod(x, 8))];
        PreviewCell cell;
        cell.features = region.features;
        cell.landHeightM = region.land_height_m;
        cell.landHeightSeaM = region.land_height_sea_m;
        cell.height = region.height;
        cell.humidity = region.humidity;
        cell.temperatureC = region.temperature_c;
        cell.land = int8_t(region.land);
        cell.vegetation = int8_t(region.vegetation);
        return cell;
    };
    const auto scanned = preview_symbols::scanFeatureSymbols(
        catalog.get(), context.get(), uint32_t(world.genSettings.feature_seed),
        8, 8, false, world.wrap(), cellAt, 0.0, 0.0, 8.0, 8.0, 1);
    EQUAL(scanned.size(), collected.size(), "stage and world symbol count");
    auto owners = [](const std::vector<preview_symbols::FeatureSymbol>& marks) {
        std::vector<uint64_t> keys;
        for (const auto& mark : marks) keys.push_back(mark.owner);
        std::sort(keys.begin(), keys.end());
        return keys;
    };
    CHECK(owners(scanned) == owners(collected));
    CHECK(preview_symbols::collectFeatureSymbols(world, catalog.get(), [] {
              return true;
          }).empty());
    CHECK(preview_symbols::scanFeatureSymbols(
              catalog.get(), context.get(),
              uint32_t(world.genSettings.feature_seed), 8, 8, false,
              world.wrap(), cellAt, 0.0, 0.0, 8.0, 8.0, 1, [] { return true; })
              .empty());

    preview_symbols::Data data;
    data.featureSymbols = collected;
    data.featureSymbolMaxExtentPx =
        preview_symbols::symbolMaxExtentPx(*catalog);
    data.buildSpatialIndex(previewMapWrap(false, world.wrap()));
    CHECK(data.featureSymbolIndex.valid());
    auto cells = atlasCells(8, 8, 8);
    std::vector<PreviewCell> exact;
    exact.reserve(64);
    for (int z = 0; z < 8; ++z)
        for (int x = 0; x < 8; ++x) exact.push_back(cellAt(x, z));
    preview_raster::Request request =
        atlasRequest(8, 128, exact, catalog.get(), world.featureContext);
    request.overheadSymbols = true;
    request.symbols = &data;
    request.spatialSymbols = false;
    const auto full = preview_raster::rasterize(request);
    request.spatialSymbols = true;
    const auto indexed = preview_raster::rasterize(request);
    CHECK(!full.empty());
    CHECK(full.rgba == indexed.rgba);
    request.symbols = nullptr;
    request.spatialSymbols = false;
    const auto staged = preview_raster::rasterize(request);
    CHECK(staged.rgba == full.rgba);
}

TEST(feature_atlas_preview_build_stage_world_and_save_roundtrip) {
    auto makeAssets = [](bool changedIcon) {
        auto assets = std::make_unique<test::FloraAssets>();
        std::vector<uint8_t> rgba = spriteA();
        if (changedIcon) rgba[0] = 12;
        assets->addTexture("features.a", 4, 2, std::move(rgba));
        return assets;
    };
    auto makeCatalog = [&](test::FloraAssets& assets) {
        Json lakeAtlas{
            {"anchor", "region"},
            {"top_down",
             textureView("features.a", Json::array({0.5, 0.5}), 8, 8)}};
        Json doc = Json::parse(R"({
          "schema_version": 1,
          "id": "base:lake",
          "placement": [{
            "topology": "torus", "stage": "regional",
            "strategy": "per_region",
            "when": {"all": [{"field": "land", "in": ["plains"]}]}
          }]
        })");
        doc["atlas"] = lakeAtlas;
        auto def = features::parse("lake.json", doc.dump());
        return features::compile({def}, &assets);
    };
    auto assetsOld = makeAssets(false);
    auto catalogOld = makeCatalog(*assetsOld);
    auto assetsNew = makeAssets(true);
    auto catalogNew = makeCatalog(*assetsNew);
    CHECK(catalogOld->presentationRevision != catalogNew->presentationRevision);
    CHECK(catalogOld->snapshot == catalogNew->snapshot);
    assetsOld->registerCatalog(catalogOld);

    World world;
    world.width = world.height = 8;
    world.genSettings = WorldGenSettings::fromSeed(90);
    world.genSettings.width = world.genSettings.height = 8;
    world.generatorVersion = WorldMeta::GeneratorVersion;
    world.setShape(WorldShape::Torus);
    ModPool pool;
    auto lakeSet = pool.add({"base:lake"});
    auto context = std::make_shared<features::Context>(
        modContext(catalogOld, std::move(pool.pool)));
    context->seed = uint32_t(world.genSettings.feature_seed);
    world.featureContext = context;
    world.regions.resize(64);
    for (int z = 0; z < 8; ++z)
        for (int x = 0; x < 8; ++x) {
            Region& region = world.regions[size_t(z) * 8 + size_t(x)];
            region = test::regionAt(SEA_LEVEL_Y + 60);
            region.coord = {unsigned(x), unsigned(z)};
            region.land = LandType::PLAINS;
            region.vegetation = VegetationType::GRASS;
            region.temperature_c = 12.f;
            region.humidity = .3f;
        }
    for (const auto& [x, z] :
         {std::pair{1, 1}, std::pair{3, 2}, std::pair{7, 7}})
        world.regions[size_t(z) * 8 + size_t(x)].features = lakeSet;

    preview_build::AtlasInput worldInput;
    worldInput.capture(&world, {});
    worldInput.assets = assetsOld.get();
    preview_atlas::Input build;
    build.pixelWidth = build.pixelHeight = 256;
    const auto finished =
        preview_build::buildAtlasFrame(worldInput, build, [] { return false; });
    CHECK(finished.success && finished.image && finished.symbols);
    EQUAL(finished.symbols->featureSymbols.size(), size_t(3),
          "completed world symbols");
    CHECK(finished.symbols->featureSymbolIndex.valid());

    auto stage = std::make_shared<PreviewStage>(
        preview_stage::capture(world, PreviewStageKind::Final));
    preview_build::AtlasInput stageInput;
    stageInput.capture(nullptr, stage);
    const auto staged =
        preview_build::buildAtlasFrame(stageInput, build, [] { return false; });
    CHECK(staged.success && staged.image);
    // Completed worlds index their symbols while staged frames scan cells;
    // both produce the same atlas pixels for the same staged content.
    CHECK(staged.image->rgba == finished.image->rgba);

    // Swapping only icon pixels changes presentation identity but not the
    // generation snapshot, saved map bytes, or reloaded region membership.
    World changed = world;
    auto changedContext = std::make_shared<features::Context>(
        modContext(catalogNew, context->pool));
    changedContext->seed = context->seed;
    changed.featureContext = changedContext;
    const Bytes oldBytes = world_map_codec::encode(world);
    const Bytes newBytes = world_map_codec::encode(changed);
    CHECK(oldBytes == newBytes);
    test::FloraAssets noIcons;
    auto reloaded = world_map_codec::decode(oldBytes, &noIcons);
    CHECK(reloaded.regions[1 * 8 + 1].hasFeature(
        features::Reference("base:lake"), reloaded.featureContext.get()));
    CHECK(reloaded.regions[2 * 8 + 3].hasFeature(
        features::Reference("base:lake"), reloaded.featureContext.get()));
    CHECK(reloaded.regions[7 * 8 + 7].hasFeature(
        features::Reference("base:lake"), reloaded.featureContext.get()));
    CHECK(!reloaded.regions[0].hasFeature(features::Reference("base:lake"),
                                          reloaded.featureContext.get()));
}

TEST(feature_atlas_inspection_labels_keep_legacy_order) {
    auto placementDoc = [](const std::string& id) {
        Json doc = Json::parse(R"({
          "schema_version": 1,
          "id": "mod:unused",
          "placement": [{
            "topology": "torus", "stage": "regional",
            "strategy": "per_region",
            "when": {"all": [{"field": "land", "in": ["plains"]}]}
          }]
        })");
        doc["id"] = id;
        return doc;
    };
    auto doc = placementDoc("example:lagoon");
    doc["label"] = "Lake";
    doc["display_order"] = 5;
    auto lake = features::parse("lake.json", doc.dump());
    doc["id"] = "example:beach";
    doc["label"] = "Beach";
    doc["display_order"] = 10;
    auto beach = features::parse("beach.json", doc.dump());
    auto extra =
        features::parse("extra.json", placementDoc("mod:extra").dump());
    auto catalog = features::compile({extra, lake, beach});
    ModPool pool;
    auto set = pool.add({"mod:extra", "example:lagoon", "example:beach"});
    features::Context context;
    context.catalog = catalog;
    context.pool = std::move(pool.pool);
    const auto labels = feature_labels::active(set, &context);
    CHECK(labels.size() == 3);
    EQUAL(labels[0], std::string("Lake"), "lower display order first");
    EQUAL(labels[1], std::string("Beach"), "authored display order");
    EQUAL(labels[2], std::string("mod:extra"), "mod key fallback");
    CHECK(feature_labels::active(set, nullptr).empty());
    const auto cliffBytes = FileIO::readBytes(
        std::string(ASSET_ROOT) + "/assets/data/features/landforms/cliff.json");
    Json cliffDoc = Json::parse(std::string(
        reinterpret_cast<const char*>(cliffBytes.data()), cliffBytes.size()));
    cliffDoc["id"] = "mod:cliff";
    auto cliff = features::parse("cliff.json", cliffDoc.dump());
    auto replacement = features::compile({cliff});
    ModPool empty;
    features::Context replacementContext;
    replacementContext.catalog = replacement;
    features::Set cliffSet;
    cliffSet.operations.add(TerrainOp::Ridge);
    const auto replacementLabels =
        feature_labels::active(cliffSet, &replacementContext);
    CHECK(replacementLabels.size() == 1);
    EQUAL(replacementLabels[0], std::string("Cliff"),
          "label follows the definition");
}
