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
