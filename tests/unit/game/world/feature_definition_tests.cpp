#include <algorithm>
#include <cmath>
#include <fstream>

#include "flora_assets.hpp"
#include "serialization/file_io.hpp"
#include "test.hpp"
#include "test_assets.hpp"
#include "world/generation/features/catalog.hpp"
#include "world/generation/features/context.hpp"
#include "world/generation/features/definition.hpp"
#include "world/generation/features/load.hpp"
#include "world/generation/features/soil_effects.hpp"
#include "world/generation/region.hpp"
#include "world/generation/soil_generator.hpp"
#include "world/generation/terrain_sampler.hpp"
#include "world/generation/world_generator.hpp"
#include "world/hydrology/generated_hydrology.hpp"

namespace {
const std::string valid = R"({
"schema_version":1,"id":"mod:shore",
"placement":[{"topology":"torus","stage":"regional","strategy":"per_region",
"priority":-32768,"when":{"all":[{"field":"land","in":["plains","shore"]},
{"field":"water_distance","eq":1},{"field":"temperature_c","gt":-5}]}}]})";

std::string replace(std::string old, std::string value) {
    auto result = valid;
    return result.replace(result.find(old), old.size(), value);
}
void rejects(std::string source, std::string reason) {
    try {
        features::parse("shore.json", source);
    } catch (const std::runtime_error& error) {
        std::string message = error.what();
        CHECK(message.starts_with("shore.json ["));
        CHECK(message.find(reason) != std::string::npos);
        return;
    }
    throw std::runtime_error("accepted invalid input: " + source);
}
}  // namespace
TEST(feature_schema) {
    auto d = features::parse("shore.json", valid);
    EQUAL(d.key, "mod:shore", "key");
    auto& p = d.placement.at(0);
    EQUAL(p.priority, -32768, "priority");
    CHECK(p.when.land->test(size_t(LandType::PLAINS)));
    CHECK(p.when.land->test(size_t(LandType::SHORE)));
    CHECK(!p.when.land->test(size_t(LandType::WATER)));
    CHECK(p.when.temperatureAbove == -5.f);
    CHECK(p.when.waterDistance == 1);
}
TEST(feature_humidity) {
    auto input = [](std::string limit) {
        return replace(R"("water_distance","eq":1)",
                       R"("humidity","lt":)" + limit);
    };
    auto catalog =
        features::compile({features::parse("humid.json", input("0.6"))});
    Region region{};
    region.land = LandType::PLAINS;
    region.humidity = .6f;
    CHECK(!catalog->torus[0].front().matchesFields(region, false));
    region.humidity = std::nextafter(.6f, 0.f);
    CHECK(catalog->torus[0].front().matchesFields(region, false));
    rejects(input("1.00000001"), "humidity limit");
    rejects(input("0"), "humidity limit");
    rejects(input("false"), "humidity fraction");
    rejects(input("0.2},{\"field\":\"humidity\",\"lt\":0.5"),
            "duplicate humidity");
}
TEST(feature_schema_errors) {
    rejects("{", "parse error");
    rejects(replace("mod:shore", "shore"), "$.id");
    rejects(replace("version\":1", "version\":2"), "$.schema_version");
    rejects(replace("torus", "flat"), "$.placement[0].topology");
    rejects(replace("\"stage\":\"regional\",", ""), ".stage");
    rejects(replace("priority", "extra"), "[mod:shore] $.placement[0].extra");
    rejects(replace("-32768", "32768"), ".priority");
    rejects(replace("-32768", "18446744073709551615"), ".priority");
    rejects(replace("-32768", "1.5"), ".priority");
    rejects(replace("-32768", "0,\"priority\":1"),
            "[mod:shore] $.placement[0].priority: duplicate key");
    rejects(replace("plains", "shore"), "duplicate land");
    rejects(replace("water_distance", "ocean"), "sphere only");
    rejects(replace("eq\":1", "eq\":-1"), ".eq");
    rejects(replace("-5", "1e100"), "float range");
    rejects(replace("-5", "false"), "degrees Celsius");
    rejects(replace("-5", "-5},{\"field\":\"temperature_c\",\"lt\":-6"),
            "empty temperature");
}

namespace {
features::Definition dependent() {
    return features::parse(
        "a.json", replace("-32768", R"(2,"requires_feature":"mod:z")"));
}
features::Definition dependency() {
    return features::parse("z.json", replace("mod:shore", "mod:z"));
}
std::string failure(features::Definition a, features::Definition b) {
    try {
        features::compile({a, b});
    } catch (const std::runtime_error& e) {
        return e.what();
    }
    throw std::runtime_error("accepted invalid feature graph");
}
}  // namespace
TEST(feature_compile_order) {
    for (auto c : {features::compile({dependent(), dependency()}),
                   features::compile({dependency(), dependent()})}) {
        CHECK(c->sphere[0].empty());
        CHECK(c->sphere[1].empty());
        EQUAL(c->torus[0].size(), 2u, "writers");
        EQUAL(c->keys.at(0), "mod:shore", "stable lexical ID");
        EQUAL(c->torus[0].at(0).writer, 1, "priority before lexical ID");
        CHECK(c->torus[0].at(1).prerequisite == 1);
        Region region{};
        region.land = LandType::PLAINS;
        region.water_distance = 1;
        region.temperature_c = -5;
        CHECK(!c->torus[0].at(0).matchesFields(region, false));
        region.temperature_c = -4;
        CHECK(c->torus[0].at(0).matchesFields(region, false));
    }
}
TEST(feature_compile_errors) {
    auto a = dependent(), b = dependency();
    auto check = [&](std::string reason) {
        auto message = failure(a, b);
        EQUAL(message, failure(b, a), "order-independent diagnostics");
        CHECK(message.find(reason) != std::string::npos);
    };
    b.placement[0].requiresFeature = a.key;
    check("cycle");
    b.placement[0].requiresFeature.reset();
    b.placement[0].priority = 2;
    check("forward read");
    b.placement[0].topology = WorldShape::SphereOctahedral;
    check("no writer");
    b.key = "mod:other";
    check(
        "a.json [mod:shore] $.placement[0].requires_feature: unknown feature "
        "mod:z");
    b.key = a.key;
    check("z.json [mod:shore] $.id: duplicate feature");
}

TEST(feature_manifest) {
    auto data = FileIO::readJson(ITEM_MANIFEST_PATH).at("data");
    test::FloraAssets assets;
    test::loadAllContent(assets);
    for (int i = 0; i < 2; ++i) {
        features::loadCatalog(assets, data, ASSET_ROOT);
        auto catalog = assets.getCatalog<features::Catalog>();
        for (auto shape : {WorldShape::Torus, WorldShape::SphereOctahedral}) {
            const auto& schedule =
                shape == WorldShape::Torus ? catalog->torus : catalog->sphere;
            auto it = std::ranges::find_if(schedule[0], [&](const auto& rule) {
                return catalog->keys.at(rule.writer) == "base:beach";
            });
            CHECK(it != schedule[0].end());
            CHECK(!it->prerequisite);
            Region r{};
            r.land = LandType::PLAINS;
            r.water_distance = 1;
            r.temperature_c = -5.f;
            CHECK(!it->matchesFields(r, false));
            r.temperature_c = std::nextafter(-5.f, 0.f);
            CHECK(it->matchesFields(r, false));
            CHECK(it->matchesFields(r, true) == (shape == WorldShape::Torus));
            r.water_distance = 2;
            CHECK(!it->matchesFields(r, false));
            r.water_distance = 1;
            r.land = LandType::SHORE;
            CHECK(!it->matchesFields(r, false));
        }
        auto keyId = [&](std::string_view key) {
            auto it = std::ranges::lower_bound(catalog->keys, key);
            CHECK(it != catalog->keys.end() && *it == key);
            return features::Id(it - catalog->keys.begin());
        };
        auto vegetation = catalog->findTag("vegetation");
        auto disturbance = catalog->findTag("disturbance");
        auto water = catalog->findTag("water");
        CHECK(vegetation && disturbance && water);
        CHECK(!catalog->findTag("missing"));
        const auto tagged = catalog->taggedFeatures(*vegetation);
        const std::array expected{
            keyId("base:burned_area"), keyId("base:clearing"),
            keyId("base:dead_zone"), keyId("base:dense_forest")};
        EQUAL(tagged.size(), expected.size(), "vegetation tag members");
        for (size_t k = 0; k < expected.size(); ++k)
            EQUAL(tagged[k], expected[k], "tagged feature order");
        CHECK(catalog->hasTag(keyId("base:burned_area"), *disturbance));
        CHECK(catalog->hasTag(keyId("base:coral_reef"), *water));
        CHECK(!catalog->hasTag(keyId("base:beach"), *vegetation));
        std::reverse(data.begin(), data.end());
    }
}

TEST(feature_catalog_replacement) {
    auto root = std::filesystem::path(TEST_SCRATCH_DIR) / "feature_catalog";
    std::filesystem::create_directories(root);
    auto write = [&](std::string file, std::string contents) {
        std::ofstream out(root / file);
        out << contents;
        out.close();
        CHECK(out.good());
    };
    write("a.json", valid);
    write("z.json", replace("mod:shore", "mod:z"));
    test::Assets assets;
    Json data =
        Json::parse(R"([{"type":"features","files":["z.json","a.json"]}])");
    features::loadCatalog(assets, data, root);
    auto first = assets.getCatalog<features::Catalog>();
    EQUAL(first->keys.size(), 2u, "both files");
    auto failureMessage = [&]() {
        try {
            features::loadCatalog(assets, data, root);
        } catch (const std::runtime_error& e) {
            CHECK(assets.getCatalog<features::Catalog>() == first);
            return std::string(e.what());
        }
        throw std::runtime_error("published invalid catalog");
    };
    write("z.json", valid);
    CHECK(failureMessage().find("duplicate feature") != std::string::npos);
    write("a.json", replace("per_region", "unsupported"));
    write("z.json", "{}");
    auto message = failureMessage();
    CHECK(message.starts_with("a.json [mod:shore] $.placement[0].strategy"));
    auto& files = data.at(0).at("files");
    std::reverse(files.begin(), files.end());
    EQUAL(failureMessage(), message, "stable parse errors");
    files = Json::array({"missing.json"});
    CHECK(failureMessage().find("missing.json") != std::string::npos);
    files = Json::array({"a.json"});
    write("a.json", valid);
    features::loadCatalog(assets, data, root);
    EQUAL(assets.getCatalog<features::Catalog>()->keys.size(), 1u,
          "replacement");
    EQUAL(first->keys.at(1), "mod:z", "retained old snapshot");
}

// The generation path remains independent of the new catalog throughout B.
// Compare the first shipped predicate with actual T64 and S64 memberships.
TEST(feature_beach_parity) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    features::loadCatalog(
        assets, FileIO::readJson(ITEM_MANIFEST_PATH).at("data"), ASSET_ROOT);
    auto catalog = assets.getCatalog<features::Catalog>();
    for (auto shape : {WorldShape::Torus, WorldShape::SphereOctahedral}) {
        auto settings = WorldGenSettings::fromSeed(20261212);
        settings.width = settings.height = 64;
        settings.setShape(shape);
        auto neverCancel = [] { return false; };
        auto world = WorldGenerator{}.generate(settings, &assets, neverCancel);
        EQUAL(world.regions.size(), 4096u, "generated region count");
        const bool sphere = shape == WorldShape::SphereOctahedral;
        const auto& rules = sphere ? catalog->sphere[0] : catalog->torus[0];
        auto beach = std::ranges::find_if(rules, [&](const auto& rule) {
            return catalog->keys.at(rule.writer) == "base:beach";
        });
        CHECK(beach != rules.end());
        const auto ocean =
            sphere ? GeneratedHydrology::sphereOceanRegions(world, neverCancel)
                   : std::vector<bool>{};
        size_t hits = 0;
        for (size_t i = 0; i < world.regions.size(); ++i) {
            const auto& region = world.regions[i];
            const bool match =
                beach->matchesFields(region, sphere && ocean.at(i));
            EQUAL(match, region.hasFeature(FeatureMask::BEACH),
                  std::string(sphere ? "S64" : "T64") + " region " +
                      std::to_string(i));
            hits += match;
        }
        EQUAL(hits, sphere ? 240u : 300u, "Gate A beach count");
    }
}

namespace {
std::string withEffects(std::string effects) {
    return replace("\"placement\"",
                   "\"soil_effects\":[" + effects + "],\"placement\"");
}
const std::string substrate =
    R"({"op":"replace_substrate","block":"blocks.basalt","weight_gt":0.35})";
const std::string crust =
    R"({"op":"replace_dry_surface","block":"blocks.salt_crust","weight_gt":0.5})";
}  // namespace

TEST(feature_soil_binding) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto mod =
        features::parse("mod.json", withEffects(substrate + "," + crust));
    auto result = features::compile({mod}, &assets);
    auto& effects = result->soilEffects.at(0);
    EQUAL(effects.size(), 2u, "two ordered operations");
    CHECK(effects[0].operation == features::SoilOperation::ReplaceSubstrate);
    CHECK(effects[1].operation == features::SoilOperation::ReplaceDrySurface);
    CHECK(effects[0].weightAbove == .35);
    const auto& blocks = assets.getStorage<Block>();
    EQUAL(effects[0].blockId, blocks.get("blocks.basalt").id, "alternate rock");
    EQUAL(effects[1].blockId, blocks.get("blocks.salt_crust").id, "surface");
    features::loadCatalog(
        assets, FileIO::readJson(ITEM_MANIFEST_PATH).at("data"), ASSET_ROOT);
    auto shipped = assets.getCatalog<features::Catalog>();
    auto key = std::ranges::find(shipped->keys, "base:permafrost");
    CHECK(key != shipped->keys.end());
    auto& frozen = shipped->soilEffects.at(key - shipped->keys.begin());
    EQUAL(frozen.size(), 1u, "frozen profile");
    CHECK(frozen.front().operation ==
          features::SoilOperation::ReplaceSubstrate);
    CHECK(frozen.front().weightAbove == .35);
    CHECK(frozen.front().topology == WorldShape::Torus);
    SoilColumn soil;
    soil.count = 1;
    soil.layers[0].thickness_m = 4;
    features::applySoilEffects(frozen, WorldShape::SphereOctahedral, 1, false,
                               soil);
    EQUAL(soil.count, 1, "sphere skips even a positive weight");
    EQUAL(frozen.front().blockId, blocks.get("blocks.permafrost").id,
          "frozen substrate");
}

TEST(feature_soil_errors) {
    rejects(withEffects(substrate + "," + substrate), "duplicate soil write");
    rejects(withEffects(""), "$.soil_effects");
    auto invalid = Json::parse(substrate);
    invalid["topology"] = "sphere";
    rejects(withEffects(invalid.dump()), "no placement");
    invalid["topology"] = "torus";
    rejects(withEffects(invalid.dump() + "," + substrate),
            "duplicate soil write");
    invalid.erase("topology");
    for (auto value : {Json(-0.01), Json(1), Json("0.5"), Json(false)}) {
        invalid["weight_gt"] = value;
        rejects(withEffects(invalid.dump()), ".weight_gt");
    }
    invalid["op"] = "unsupported";
    rejects(withEffects(invalid.dump()), ".op");
    auto mod = features::parse("mod.json", withEffects(substrate));
    test::Assets assets;
    auto rejectsBlock = [&](std::string reason) {
        try {
            features::compile({mod}, &assets);
        } catch (const std::runtime_error& e) {
            std::string error = e.what();
            CHECK(
                error.starts_with("mod.json [mod:shore] "
                                  "$.soil_effects[0].block: blocks.basalt: "));
            CHECK(error.find(reason) != std::string::npos);
            return;
        }
        throw std::runtime_error("accepted invalid soil block");
    };
    assets.setData<Block>({});
    rejectsBlock("unknown block");
    Block rock;
    rock.id = 1;
    rock.name = "blocks.basalt";
    rock.material = "materials.basalt";
    rock.target_tags = {"rock"};
    assets.setData<Block>({rock});
    rejectsBlock("missing material");
    Material material;
    material.name = rock.material;
    assets.setData<Material>({material});
    auto incompatible = [&](auto change) {
        auto bad = rock;
        change(bad);
        assets.setData<Block>({bad});
        rejectsBlock("inert opaque terrain rock");
    };
    incompatible([](Block& b) { b.id = 0; });
    incompatible([](Block& b) { b.properties.opacity = 14; });
    incompatible([](Block& b) { b.properties.natural_growth = true; });
    incompatible([](Block& b) { b.properties.flammable = true; });
    incompatible(
        [](Block& b) { b.renderCategory = BlockRenderCategory::VEGETATION; });
    incompatible([](Block& b) { b.thermal.emplace(); });
    incompatible([](Block& b) { b.iceStrength.emplace(); });
    incompatible([](Block& b) { b.light.emplace(); });
    incompatible([](Block& b) { b.target_tags.clear(); });
}

TEST(feature_soil_operations) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    auto compile = [&](std::string ops) {
        return features::compile(
            {features::parse("mod.json", withEffects(ops))}, &assets);
    };
    auto catalog = compile(substrate + "," + crust);
    const auto& effects = catalog->soilEffects.front();
    SoilColumn column;
    features::applySoilEffects(effects, WorldShape::Torus, 1, false, column);
    EQUAL(column.count, 0, "bare ground");
    column.layers[0] = {RegionLayerType::Soil, 1, 1, 0, .75f, 2, true};
    column.depth_m = column.count = 1;
    features::applySoilEffects(effects, WorldShape::Torus, .5, false, column);
    EQUAL(column.count, 1, "shallow ground");
    CHECK(column.layers[0].topsoil);
    column.depth_m = column.layers[0].thickness_m = 4;
    features::applySoilEffects(effects, WorldShape::Torus, .35, false, column);
    EQUAL(column.count, 1, "strict lower threshold");
    auto reversed = column;
    features::applySoilEffects(effects, WorldShape::Torus,
                               std::nextafter(.35, 1.), false, column);
    EQUAL(column.count, 2, "first representable weight above threshold");
    CHECK(column.layers[0].topsoil);
    EQUAL(column.layers[0].thickness_m, 1, "active layer");
    EQUAL(column.layers[1].depth_from_surface_m, 1, "depth");
    EQUAL(column.layers[1].thickness_m, 3, "remaining horizon");
    EQUAL(column.layers[1].block_id, effects[0].blockId, "substrate");
    CHECK(column.layers[1].aquifer_saturation == .75f);
    features::applySoilEffects(effects, WorldShape::Torus, 1, true, column);
    EQUAL(column.layers[0].block_id, 1, "submerged surface");
    features::applySoilEffects(effects, WorldShape::Torus, 1, false, column);
    EQUAL(column.layers[0].block_id, effects[1].blockId, "dry crust");
    CHECK(!column.layers[0].topsoil);
    CHECK(column.layers[1].topsoil);
    EQUAL(column.depth_m, 4, "unchanged total depth");
    auto other = compile(crust + "," + substrate);
    features::applySoilEffects(other->soilEffects.front(), WorldShape::Torus, 1,
                               false, reversed);
    CHECK(!reversed.layers[1].topsoil);
    EQUAL(reversed.layers[1].block_id, effects[0].blockId, "ordered split");
}

TEST(feature_world_context) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    features::loadCatalog(
        assets, FileIO::readJson(ITEM_MANIFEST_PATH).at("data"), ASSET_ROOT);
    std::weak_ptr<const features::Catalog> original =
        assets.getCatalog<features::Catalog>();
    TerrainNeighborhood retained;
    {
        WorldGenerator generator;
        auto settings = WorldGenSettings::fromSeed(20261212);
        settings.width = settings.height = 4;
        std::vector<PreviewStage> stages;
        PreviewStageSink sink;
        sink.publish = [&](PreviewStage&& stage) {
            stages.push_back(std::move(stage));
        };
        auto never = [] { return false; };
        auto first = generator.generate(settings, &assets, never,
                                        std::move(sink), original.lock());
        CHECK(first.featureContext);
        CHECK(first.featureContext->catalog == original.lock());
        EQUAL(first.featureContext->seed, uint32_t(settings.feature_seed),
              "feature seed bits");
        CHECK(first.featureContext->regionalRules().data() ==
              original.lock()->torus[0].data());
        CHECK(!stages.empty());
        for (const auto& stage : stages)
            CHECK(stage.featureContext == first.featureContext);
        assets.registerCatalog(
            features::compile({features::parse("shore.json", valid)}));
        retained = TerrainNeighborhood::capture(first, {0, 0}, assets);
        CHECK(retained.featureContext == first.featureContext);
        CHECK(TerrainNeighborhood::baseCapture(first, {0, 0}).featureContext ==
              first.featureContext);
        settings.setShape(WorldShape::SphereOctahedral);
        auto next = generator.generate(settings, &assets, never, {},
                                       assets.getCatalog<features::Catalog>());
        CHECK(next.featureContext &&
              next.featureContext != first.featureContext);
        CHECK(next.featureContext->catalog ==
              assets.getCatalog<features::Catalog>());
        CHECK(next.featureContext->regionalRules().empty());
        CHECK(next.featureContext->rules(features::Stage::RareVegetation)
                  .empty());
        CHECK(next.featureContext->shape == WorldShape::SphereOctahedral);
    }
    CHECK(!original.expired());
    CHECK(retained.featureContext->catalog == original.lock());
    retained.featureContext.reset();
    CHECK(original.expired());
}
