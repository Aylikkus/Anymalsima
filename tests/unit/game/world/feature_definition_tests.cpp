#include <algorithm>
#include <cmath>
#include <fstream>

#include "flora_assets.hpp"
#include "render/ui_context.hpp"
#include "selector_fixture.hpp"
#include "serialization/file_io.hpp"
#include "test.hpp"
#include "test_assets.hpp"
#include "world/chunk/chunk_manager.hpp"
#include "world/chunk/chunk_mesher.hpp"
#include "world/generation/features/catalog.hpp"
#include "world/generation/features/context.hpp"
#include "world/generation/features/definition.hpp"
#include "world/generation/features/ice_profile.hpp"
#include "world/generation/features/landform_program.hpp"
#include "world/generation/features/load.hpp"
#include "world/generation/features/regional.hpp"
#include "world/generation/features/soil_effects.hpp"
#include "world/generation/region.hpp"
#include "world/generation/soil_generator.hpp"
#include "world/generation/terrain_sampler.hpp"
#include "world/generation/world_generator.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/hydrology/surface_ice.hpp"
#include "world/save/feature_codec.hpp"
#include "world/save/save_catalog.hpp"
#include "world/save/world_map_codec.hpp"
#include "world/weather/polar_snow.hpp"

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
    CHECK(p.when.children.at(0).mask.test(size_t(LandType::PLAINS)));
    CHECK(p.when.children.at(0).mask.test(size_t(LandType::SHORE)));
    CHECK(!p.when.children.at(0).mask.test(size_t(LandType::WATER)));
    CHECK(p.when.children.at(2).low == std::nextafter(-5.f, INFINITY));
    CHECK(p.when.children.at(1).low == 1 && p.when.children.at(1).high == 1);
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

TEST(feature_footprint_limits) {
    auto plain = features::parse("shore.json", valid);
    const auto& none = plain.placement.at(0).footprint;
    EQUAL(none.radiusRegions, uint8_t(0), "default footprint");
    EQUAL(none.haloRegions, uint8_t(0), "default halo");
    EQUAL(none.footprintSpan(), 1, "single region");
    EQUAL(none.haloSpan(), 1, "no halo");

    auto bounded = features::parse(
        "shore.json", replace("\"strategy\":\"per_region\",",
                              "\"strategy\":\"per_region\",\"footprint\":"
                              "{\"radius_regions\":10,\"halo_regions\":2},"));
    const auto& fp = bounded.placement.at(0).footprint;
    EQUAL(fp.radiusRegions, uint8_t(10), "footprint radius");
    EQUAL(fp.haloRegions, uint8_t(2), "halo radius");
    EQUAL(fp.footprintSpan(), 21, "21-region footprint");
    EQUAL(fp.haloSpan(), 5, "5-region halo");
    EQUAL(fp.footprintArea(), 441, "footprint area");
    auto catalog = features::compile({bounded});
    const auto& rule = catalog->torus.at(0).front();
    EQUAL(rule.footprint.radiusRegions, uint8_t(10), "compiled radius");
    EQUAL(rule.footprint.haloRegions, uint8_t(2), "compiled halo");
    auto compileRejects = [](features::Definition definition,
                             const std::string& reason) {
        try {
            features::compile({std::move(definition)});
        } catch (const std::runtime_error& e) {
            std::string message = e.what();
            CHECK(message.starts_with(
                "shore.json [mod:shore] $.placement[0].footprint."));
            CHECK(message.find(reason) != std::string::npos);
            return;
        }
        throw std::runtime_error("accepted out-of-range footprint");
    };
    auto badRadius = bounded;
    badRadius.placement[0].footprint.radiusRegions = 11;
    compileRejects(badRadius, "footprint radius exceeds 10 regions");
    auto badHalo = bounded;
    badHalo.placement[0].footprint.haloRegions = 3;
    compileRejects(badHalo, "halo radius exceeds 2 regions");

    auto rejectsFootprint = [&](std::string footprint, std::string reason) {
        rejects(replace("\"strategy\":\"per_region\",",
                        "\"strategy\":\"per_region\",\"footprint\":" +
                            footprint + ","),
                reason);
    };
    rejectsFootprint("1", "expected object");
    rejectsFootprint(R"({"radius_regions":11})", "integer out of range");
    rejectsFootprint(R"({"radius_regions":-1})", "integer out of range");
    rejectsFootprint(R"({"radius_regions":1.5})", "expected in-range integer");
    rejectsFootprint(R"({"halo_regions":3})", "integer out of range");
    rejectsFootprint(R"({"halo_regions":0,"extra":0})", "unknown field");
    rejectsFootprint(R"({"halo_regions":0,"halo_regions":1})", "duplicate key");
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
TEST(feature_terrain_role_binding) {
    auto doc = Json::parse(valid);
    doc["terrain_role"] = "dunes";
    auto dunes = features::parse("shore.json", doc.dump());
    doc["id"] = "base:desert_dunes";
    auto duplicate = features::parse("second.json", doc.dump());
    CHECK(failure(dunes, duplicate).find("conflicting operation owner") !=
          std::string::npos);
    doc["terrain_role"] = "unknown";
    rejects(doc.dump(), "unknown terrain role");
    doc.erase("terrain_role");
    auto ordinary = features::parse("ordinary.json", doc.dump());
    auto catalog = features::compile({ordinary, dunes});
    World world{};
    world.genSettings = WorldGenSettings::fromSeed(20261212);
    world.width = world.height = 1;
    world.regions.resize(1);
    auto& region = world.regions.front();
    region.land = LandType::PLAINS;
    region.water_distance = 1;
    region.temperature_c = 10;
    world.featureContext = features::bindContext(
        catalog, world.shape, world.genSettings.feature_seed);
    features::publishRegional(world, features::Stage::Regional,
                              [] { return false; });
    auto has = [&](std::string_view key) {
        return region.hasFeature(features::Reference(key),
                                 world.featureContext.get());
    };
    CHECK(has("mod:shore"));
    CHECK(has("base:desert_dunes"));
    CHECK(region.hasOperation(TerrainOp::Dunes));
    feature_codec::Table table;
    table.intern(region.features);
    auto snapshot = feature_codec::snapshot(world);
    auto members = feature_codec::memberships(world, table);
    auto restored = feature_codec::restore(world, snapshot, members, nullptr);
    region.features = restored.sets.front();
    CHECK(has("mod:shore"));
    CHECK(has("base:desert_dunes"));
    region.removeOperation(TerrainOp::Dunes);
    CHECK(!has("mod:shore"));
    CHECK(has("base:desert_dunes"));
    doc["display_order"] = 32768;
    rejects(doc.dump(), "integer out of range");
}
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
    test::loadFeatureContent(assets);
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
        const auto& blocks = assets.getStorage<Block>();
        EQUAL(catalog->materialBlock(keyId("base:burned_area"),
                                     features::MaterialRole::Ash),
              blocks.get("blocks.ash").id, "ash role");
        EQUAL(catalog->materialBlock(keyId("base:permafrost"),
                                     features::MaterialRole::Permafrost),
              blocks.get("blocks.permafrost").id, "permafrost role");
        CHECK(catalog->worldMaterials.has_value());
        EQUAL(catalog->worldMaterials->frozenWaterBlock,
              blocks.get("blocks.ice").id, "frozen water role");
        EQUAL(catalog->worldMaterials->snowDepositBlock,
              blocks.get("blocks.snow").id, "snow deposit role");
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
    const std::string worldMaterials = R"({
      "schema_version":1,"kind":"world_materials","id":"mod:materials",
      "materials":{"frozen_water":"blocks.ice","snow_deposit":"blocks.snow"}
    })";
    write("a.json", valid);
    write("z.json", replace("mod:shore", "mod:z"));
    write("materials.json", worldMaterials);
    test::FloraAssets assets;
    test::loadFeatureContent(assets);
    Json data = Json::parse(
        R"([{"type":"features","files":["z.json","a.json","materials.json"]}])");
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
    CHECK(failureMessage().find("expected one world_materials") !=
          std::string::npos);
    files = Json::array({"a.json", "materials.json"});
    features::loadCatalog(assets, data, root);
    EQUAL(assets.getCatalog<features::Catalog>()->keys.size(), 1u,
          "replacement");
    EQUAL(first->keys.at(1), "mod:z", "retained old snapshot");
}

// Compare the first shipped predicate with actual T64 and S64 memberships.
TEST(feature_beach_parity) {
    test::FloraAssets assets;
    test::loadFeatureContent(assets);
    features::loadCatalog(
        assets, FileIO::readJson(ITEM_MANIFEST_PATH).at("data"), ASSET_ROOT);
    auto catalog = assets.getCatalog<features::Catalog>();
    for (auto shape : {WorldShape::Torus, WorldShape::SphereOctahedral}) {
        auto settings = WorldGenSettings::fromSeed(20261212);
        settings.width = settings.height = 64;
        settings.setShape(shape);
        auto neverCancel = [] { return false; };
        auto world = WorldGenerator{}.generate(settings, &assets, neverCancel,
                                               {}, catalog);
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
            EQUAL(match, region.hasOperation(TerrainOp::SandyCoast),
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
    test::loadFeatureContent(assets);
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
    test::loadFeatureContent(assets);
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

TEST(feature_soil_surface_writes) {
    test::FloraAssets assets;
    test::loadFeatureContent(assets);
    const std::string surface =
        R"({"op":"replace_surface","block":"blocks.salt_crust","weight_gt":0.25})";
    auto catalog = features::compile(
        {features::parse("mod.json", withEffects(substrate + "," + surface))},
        &assets);
    const auto& effects = catalog->soilEffects.front();
    EQUAL(effects.size(), 2u, "ordered substrate and surface");
    CHECK(effects[1].operation == features::SoilOperation::ReplaceSurface);
    SoilColumn column;
    column.layers[0] = {RegionLayerType::Soil, 1, 4, 0, .75f, 2, true};
    column.depth_m = 4;
    column.count = 1;
    features::applySoilEffects(effects, WorldShape::Torus, .25, false, column);
    EQUAL(column.layers[0].block_id, 1, "strict lower weight");
    EQUAL(column.count, 1, "no layer split below both thresholds");
    CHECK(column.layers[0].topsoil);
    features::applySoilEffects(effects, WorldShape::Torus, .5, true, column);
    EQUAL(column.count, 2, "substrate split before surface");
    EQUAL(column.layers[0].block_id, effects[1].blockId,
          "surface write applies when submerged");
    CHECK(!column.layers[0].topsoil);
    EQUAL(column.layers[1].block_id, effects[0].blockId, "substrate write");
    CHECK(column.layers[1].topsoil);
    CHECK(column.layers[1].depth_from_surface_m == 1);

    const std::string dry =
        R"({"op":"replace_dry_surface","block":"blocks.salt_crust","weight_gt":0.5})";
    rejects(withEffects(surface + "," + dry), "duplicate soil write");
    rejects(withEffects(dry + "," + surface), "duplicate soil write");

    // Topology-scoped surface writes on disjoint maps do not overlap.
    auto both = Json::parse(valid);
    both["id"] = "mod:both";
    auto sphere = both["placement"][0];
    sphere["topology"] = "sphere";
    both["placement"].push_back(sphere);
    both["soil_effects"] = Json::parse(R"([
      {"op":"replace_surface","topology":"torus",
       "block":"blocks.salt_crust","weight_gt":0.2},
      {"op":"replace_surface","topology":"sphere",
       "block":"blocks.basalt","weight_gt":0.2}
    ])");
    auto split =
        features::compile({features::parse("mod.json", both.dump())}, &assets);
    EQUAL(split->soilEffects.front().size(), 2u, "disjoint map writes");
    both["soil_effects"].push_back(Json::parse(
        R"({"op":"replace_surface","block":"blocks.basalt","weight_gt":0.2})"));
    rejects(both.dump(), "duplicate soil write");
}

TEST(feature_world_context) {
    test::FloraAssets assets;
    test::loadFeatureContent(assets);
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
    CHECK(!original.expired());  // Hydrology retains its own halo binding.
    retained.hydrology.reset();
    CHECK(original.expired());
}

namespace {
features::Definition materialFeature(std::string materials) {
    return features::parse("roles.json",
                           R"({
        "schema_version":1,"id":"mod:roles","tags":["role_test"],
        "materials":)" + materials +
                               R"(,
        "placement":[{
          "topology":"torus","stage":"regional","strategy":"per_region",
          "when":{"all":[{"field":"land","in":["plains"]}]}
        }]
      })");
}

features::Definition worldMaterialDefinition(std::string materials) {
    return features::parse("world.json",
                           R"({
        "schema_version":1,"kind":"world_materials","id":"mod:materials",
        "materials":)" + materials +
                               "}");
}
}  // namespace

TEST(feature_material_roles) {
    test::FloraAssets assets;
    test::loadFeatureContent(assets);
    auto feature = materialFeature(R"({
      "ash":"blocks.ash","basalt":"blocks.basalt",
      "volcanic_vent":"blocks.volcanic_vent",
      "salt_crust":"blocks.salt_crust",
      "permafrost":"blocks.permafrost","glacier":"blocks.ice"
    })");
    auto world = worldMaterialDefinition(R"({
      "frozen_water":"blocks.ice","snow_deposit":"blocks.snow"
    })");
    for (auto catalog : {features::compile({feature, world}, &assets),
                         features::compile({world, feature}, &assets)}) {
        const auto& blocks = assets.getStorage<Block>();
        using R = features::MaterialRole;
        EQUAL(catalog->materialBlock(0, R::Ash), blocks.get("blocks.ash").id,
              "ash");
        EQUAL(catalog->materialBlock(0, R::Basalt),
              blocks.get("blocks.basalt").id, "basalt");
        EQUAL(catalog->materialBlock(0, R::VolcanicVent),
              blocks.get("blocks.volcanic_vent").id, "vent");
        EQUAL(catalog->materialBlock(0, R::SaltCrust),
              blocks.get("blocks.salt_crust").id, "salt crust");
        EQUAL(catalog->materialBlock(0, R::Permafrost),
              blocks.get("blocks.permafrost").id, "permafrost");
        EQUAL(catalog->materialBlock(0, R::Glacier),
              blocks.get("blocks.ice").id, "glacier");
        CHECK(catalog->materialBlock(99, R::Ash) == 0);
        CHECK(catalog->worldMaterials.has_value());
        EQUAL(catalog->worldMaterials->frozenWaterBlock,
              blocks.get("blocks.ice").id, "frozen water");
        EQUAL(catalog->worldMaterials->snowDepositBlock,
              blocks.get("blocks.snow").id, "snow deposit");
    }

    // Alternate compatible blocks are accepted for every role; a custom
    // phase block can replace the shared frozen-water role too.
    auto alternate = materialFeature(R"({
      "ash":"blocks.loam","basalt":"blocks.granite",
      "volcanic_vent":"blocks.heater","salt_crust":"blocks.sandstone",
      "permafrost":"blocks.shale","glacier":"blocks.ice"
    })");
    auto altCatalog = features::compile({alternate, world}, &assets);
    const auto& blocks = assets.getStorage<Block>();
    EQUAL(altCatalog->materialBlock(0, features::MaterialRole::Ash),
          blocks.get("blocks.loam").id, "alternate ash");
    EQUAL(altCatalog->materialBlock(0, features::MaterialRole::Basalt),
          blocks.get("blocks.granite").id, "alternate basalt");
    EQUAL(altCatalog->materialBlock(0, features::MaterialRole::VolcanicVent),
          blocks.get("blocks.heater").id, "alternate vent");
    EQUAL(altCatalog->materialBlock(0, features::MaterialRole::SaltCrust),
          blocks.get("blocks.sandstone").id, "alternate salt crust");
    EQUAL(altCatalog->materialBlock(0, features::MaterialRole::Permafrost),
          blocks.get("blocks.shale").id, "alternate permafrost");

    test::Assets custom;
    Material material;
    material.name = "materials.custom";
    custom.setData<Material>({material});
    Block ice;
    ice.id = 1;
    ice.name = "blocks.custom_ice";
    ice.material = "materials.custom";
    ice.renderCategory = BlockRenderCategory::TERRAIN_ROCK;
    ice.properties.opacity = 15;
    ice.iceStrength = IceStrength{10000.f, 40.f, 250.f};
    Block snow;
    snow.id = 2;
    snow.name = "blocks.custom_snow";
    snow.material = "materials.custom";
    snow.renderCategory = BlockRenderCategory::TERRAIN_ROCK;
    snow.properties.opacity = 15;
    custom.setData<Block>({ice, snow});
    auto customFeature = materialFeature(R"({"glacier":"blocks.custom_ice"})");
    auto customWorld = worldMaterialDefinition(
        R"({"frozen_water":"blocks.custom_ice",
            "snow_deposit":"blocks.custom_snow"})");
    auto customCatalog =
        features::compile({customFeature, customWorld}, &custom);
    EQUAL(customCatalog->materialBlock(0, features::MaterialRole::Glacier), 1,
          "custom glacier");
    EQUAL(customCatalog->worldMaterials->frozenWaterBlock, 1, "custom frozen");
    EQUAL(customCatalog->worldMaterials->snowDepositBlock, 2, "custom snow");
}

TEST(feature_material_errors) {
    auto rejectParse = [&](const char* source, std::string reason) {
        try {
            features::parse("roles.json", source);
        } catch (const std::runtime_error& e) {
            CHECK(std::string(e.what()).find(reason) != std::string::npos);
            return;
        }
        throw std::runtime_error(std::string("accepted invalid material") +
                                 source);
    };
    rejectParse(R"({"schema_version":1,"kind":"other","id":"mod:x"})",
                "$.kind: expected feature or world_materials");
    rejectParse(R"({"schema_version":1,"kind":"world_materials",
      "id":"mod:x","materials":{"frozen_water":"blocks.ice"}})",
                "$.materials.snow_deposit: required");
    rejectParse(R"({"schema_version":1,"kind":"world_materials",
      "id":"mod:x","materials":{"frozen_water":"blocks.ice",
      "snow_deposit":"blocks.snow","lava":"blocks.ash"}})",
                "unknown material role");
    rejectParse(R"({"schema_version":1,"id":"mod:x",
      "materials":{"lava":"blocks.ash"},
      "placement":[{"topology":"torus","stage":"regional",
      "strategy":"per_region","when":{"all":[{"field":"land",
      "in":["plains"]}]}}]})",
                "unknown material role");
    rejectParse(R"({"schema_version":1,"id":"mod:x","materials":{},
      "placement":[{"topology":"torus","stage":"regional",
      "strategy":"per_region","when":{"all":[{"field":"land",
      "in":["plains"]}]}}]})",
                "expected at least one material slot");
    rejectParse(R"({"schema_version":1,"id":"mod:x",
      "materials":{"ash":"blocks.ash","ash":"blocks.loam"},
      "placement":[{"topology":"torus","stage":"regional",
      "strategy":"per_region","when":{"all":[{"field":"land",
      "in":["plains"]}]}}]})",
                "duplicate key");

    test::FloraAssets assets;
    test::loadFeatureContent(assets);
    auto rejectsBlock = [&](std::string materials, std::string reason) {
        auto doc = materialFeature(materials);
        try {
            features::compile({doc}, &assets);
        } catch (const std::runtime_error& e) {
            std::string error = e.what();
            CHECK(error.starts_with("roles.json [mod:roles] $.materials."));
            CHECK(error.find(reason) != std::string::npos);
            return;
        }
        throw std::runtime_error("accepted invalid role " + materials);
    };
    rejectsBlock(R"({"ash":"blocks.salt_crust"})",
                 "expected inert opaque terrain soil");
    rejectsBlock(R"({"ash":"blocks.peat"})",
                 "expected inert opaque terrain soil");
    rejectsBlock(R"({"basalt":"blocks.ash"})",
                 "expected inert opaque terrain rock with rock tag");
    rejectsBlock(R"({"basalt":"blocks.volcanic_vent"})",
                 "expected inert opaque terrain rock with rock tag");
    rejectsBlock(R"({"volcanic_vent":"blocks.basalt"})",
                 "expected opaque emitting thermal vent rock");
    rejectsBlock(R"({"salt_crust":"blocks.ice"})",
                 "expected inert opaque terrain rock with rock tag");
    auto rejectsWorld = [&](std::string materials, std::string reason) {
        auto doc = worldMaterialDefinition(materials);
        try {
            features::compile({doc}, &assets);
        } catch (const std::runtime_error& e) {
            CHECK(std::string(e.what()).find(reason) != std::string::npos);
            return;
        }
        throw std::runtime_error("accepted invalid world role " + materials);
    };
    rejectsWorld(R"({"frozen_water":"blocks.snow",
      "snow_deposit":"blocks.snow"})",
                 "expected opaque terrain ice with ice strength");
    rejectsWorld(R"({"frozen_water":"blocks.ice",
      "snow_deposit":"blocks.ice"})",
                 "expected inert opaque terrain solid");
    rejectsWorld(R"({"frozen_water":"blocks.ice",
      "snow_deposit":"blocks.missing"})",
                 "unknown block");
    auto first = worldMaterialDefinition(
        R"({"frozen_water":"blocks.ice","snow_deposit":"blocks.snow"})");
    auto second = worldMaterialDefinition(
        R"({"frozen_water":"blocks.ice","snow_deposit":"blocks.snow"})");
    second.file = "second.json";
    second.key = "mod:second_materials";
    try {
        features::compile({first, second}, &assets);
        throw std::runtime_error("accepted duplicate world materials");
    } catch (const std::runtime_error& e) {
        CHECK(std::string(e.what()).find(
                  "duplicate world materials definition") != std::string::npos);
    }
}

TEST(feature_snapshot_defaults) {
    auto def = features::parse("original.json", valid);
    auto copy = features::parse("renamed.json", def.snapshot);
    CHECK(def.snapshot == copy.snapshot);
    auto doc = Json::parse(copy.snapshot);
    CHECK(doc.at("placement").at(0).at("footprint").at("halo_regions") == 0);
    CHECK(doc.at("placement").at(0).at("footprint").at("radius_regions") == 0);
    auto a = features::parse("a", replace("mod:shore", "a:shore"));
    auto first = features::compile({a, def});
    auto second = features::compile({copy, a});
    CHECK(first->snapshot == second->snapshot);
    CHECK(first->references.at(1).key == features::token("mod:shore"));
}

TEST(feature_extension_barriers) {
    test::FloraAssets assets;
    test::loadFeatureContent(assets);
    std::vector<features::Definition> defs;
    for (int i = 0; i < 80; ++i) {
        auto name = "mod:f" + std::to_string(i);
        auto doc = Json::parse(valid);
        doc["id"] = name;
        if (i == 0) doc["tags"] = {"standing_water"};
        auto rule = doc["placement"][0];
        rule["when"]["all"] =
            Json::array({{{"field", "temperature_c"}, {"gt", -1000}}});
        doc["placement"][0] = rule;
        rule["topology"] = "sphere";
        doc["placement"].push_back(rule);
        defs.push_back(features::parse(name, doc.dump()));
    }
    auto late = Json::parse(valid);
    late["id"] = "mod:late";
    auto& rule = late["placement"][0];
    rule["stage"] = "rare_vegetation";
    rule["when"]["all"] =
        Json::array({{{"field", "temperature_c"}, {"gt", -1000}}});
    rule["clears_features"] = {"mod:f0"};
    defs.push_back(features::parse("late", late.dump()));
    auto catalog = features::compile(defs);
    std::ranges::reverse(defs);
    auto shuffled = features::compile(defs);
    auto never = [] { return false; };
    for (auto shape : {WorldShape::Torus, WorldShape::SphereOctahedral}) {
        auto settings = WorldGenSettings::fromSeed(20261212);
        settings.width = settings.height = 4;
        settings.setShape(shape);
        PreviewStage retained;
        PreviewStageSink sink;
        sink.publish = [&](PreviewStage&& stage) {
            if (stage.kind == PreviewStageKind::Final)
                retained = std::move(stage);
        };
        auto world =
            WorldGenerator{}.generate(settings, &assets, never, sink, catalog);
        auto other =
            WorldGenerator{}.generate(settings, &assets, never, {}, shuffled);
        CHECK(retained.featureContext == world.featureContext);
        CHECK(retained.cells.size() == 16);
        const auto bytes = world_map_codec::encode(world);
        CHECK(world_map_codec::encode(other) == bytes);
        auto loaded = world_map_codec::decode(bytes);
        CHECK(loaded.featureContext->catalog->keys == catalog->keys);
        features::StandingWater water(loaded);
        CHECK(water.contains(loaded.regions.front()) == world.isSphere());
        Region lake{};
        lake.addOperation(TerrainOp::Basin);
        // A bare operation without a tagged owner does not supply water.
        CHECK(!water.contains(lake));
        CHECK(world_map_codec::encode(loaded) == bytes);
        CHECK(world.featureContext->pool.sets.size() == 2);
        for (size_t i = 0; i < 16; ++i) {
            const auto& r = world.regions.at(i);
            CHECK(r.features == other.regions.at(i).features);
            CHECK(retained.cells[i].features == r.features);
            CHECK(loaded.regions[i].hasFeature(features::Reference("mod:f75"),
                                               loaded.featureContext.get()));
            for (auto& key : catalog->keys) {
                bool expected = key == "mod:late"
                                    ? !world.isSphere()
                                    : key != "mod:f0" || world.isSphere();
                CHECK(r.hasFeature(features::Reference(key),
                                   world.featureContext.get()) == expected);
            }
        }
        auto halo = TerrainNeighborhood::baseCapture(world, {0, 0});
        world = {};
        CHECK(halo.featureContext->pool.contains(
            halo.at(0, 0).region.features, features::Reference("mod:f75")));
    }
}

TEST(feature_snapshot_reload) {
    const auto root =
        std::filesystem::path(TEST_SCRATCH_DIR) / "feature_snapshot_reload";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    test::FloraAssets assets;
    test::loadFeatureContent(assets);
    Json files = Json::parse(
        R"([{"type":"features","files":["site.json","world.json"]}])");
    auto source = Json::parse(valid);
    source["placement"][0]["when"]["all"] =
        Json::array({{{"field", "temperature_c"}, {"gt", -1000}}});
    FileIO::writeJsonAtomic(root / "site.json", source);
    FileIO::writeJsonAtomic(
        root / "world.json",
        Json::parse(
            R"({"schema_version":1,"kind":"world_materials","id":"base:world_materials","materials":{"frozen_water":"blocks.ice","snow_deposit":"blocks.snow"}})"));
    auto generate = [&] {
        features::loadForCreation(assets, files, root);
        CHECK(assets.getCatalog<features::CreationStatus>()->error.empty());
        auto settings = WorldGenSettings::fromSeed(123456);
        settings.width = settings.height = 4;
        return WorldGenerator{}.generate(
            settings, &assets, [] { return false; }, {},
            assets.getCatalog<features::Catalog>());
    };
    auto first = generate();
    auto key = features::Reference("mod:shore");
    CHECK(first.regions.front().hasFeature(key, first.featureContext.get()));
    auto slot = save_catalog::create(first, {0, 0}, root / "saves");
    auto map = slot.directory / "world_map.dat";
    auto bytes = FileIO::readBytes(map);
    auto meta = FileIO::readBytes(slot.directory / "world.json");
    std::reverse(files[0]["files"].begin(), files[0]["files"].end());
    CHECK(world_map_codec::encode(generate()) == bytes);
    source["placement"][0]["when"]["all"][0]["gt"] = 1000;
    FileIO::writeJsonAtomic(root / "site.json", source);
    auto changed = generate();
    CHECK(
        !changed.regions.front().hasFeature(key, changed.featureContext.get()));
    auto verify = [&](const IAssets& current) {
        auto old = save_catalog::readWorldMap(slot, &current);
        CHECK(old->featureContext->catalog != first.featureContext->catalog);
        CHECK(old->featureContext->catalog->snapshot ==
              first.featureContext->catalog->snapshot);
        auto halo = TerrainNeighborhood::capture(*old, {0, 0}, current);
        CHECK(halo.at(0, 0).region.hasFeature(key, halo.featureContext.get()));
        CHECK(halo.featureContext->catalog->worldMaterials->frozenWaterBlock ==
              current.getStorage<Block>().get("blocks.ice").id);
    };
    verify(assets);
    std::filesystem::remove(root / "site.json");
    test::FloraAssets removed;
    test::loadFeatureContent(removed);
    features::loadForCreation(removed, files, root);
    CHECK(!removed.getCatalog<features::CreationStatus>()->error.empty());
    verify(removed);
    test::FloraAssets incompatible;
    incompatible.loadContent<Block>("blocks/weather.json");
    test::expectThrows([&] { save_catalog::readWorldMap(slot, &incompatible); },
                       "incompatible blocks");
    test::expectThrows([&] { save_catalog::writeWorldMap(slot, changed); },
                       "immutable snapshot");
    auto wrong = slot;
    wrong.meta.seed++;
    test::expectThrows([&] { save_catalog::readWorldMap(wrong, &assets); },
                       "seed mismatch");
    wrong = slot;
    wrong.meta.formatVersion = 5;
    test::expectThrows([&] { save_catalog::readWorldMap(wrong, &assets); },
                       "retired format");
    test::expectThrows([&] { save_catalog::writeMeta(wrong); },
                       "retired metadata");
    CHECK(bytes == FileIO::readBytes(map));
    CHECK(meta == FileIO::readBytes(slot.directory / "world.json"));
    std::filesystem::remove_all(root);
}

TEST(feature_shipped_thresholds) {
    test::FloraAssets assets;
    test::loadFeatureContent(assets);
    features::loadCatalog(
        assets, FileIO::readJson(ITEM_MANIFEST_PATH).at("data"), ASSET_ROOT);
    auto catalog = assets.getCatalog<features::Catalog>();
    for (bool sphere : {false, true}) {
        const auto& schedule = sphere ? catalog->sphere : catalog->torus;
        auto rule = [&](std::string key,
                        size_t stage = 0) -> const features::Rule& {
            for (const auto& r : schedule[stage])
                if (catalog->keys.at(r.writer) == "base:" + key) return r;
            throw std::runtime_error("missing rule " + key);
        };
        Region r{};
        r.land = LandType::WATER;
        r.temperature_c = 20;
        CHECK(!rule("coral_reef").matchesFields(r, true));
        r.temperature_c = std::nextafter(20.f, 21.f);
        CHECK(rule("coral_reef").matchesFields(r, true));
        r.land = LandType::PLAINS;
        r.temperature_c = -5;
        r.humidity = .5f;
        CHECK(!rule("permafrost").matchesFields(r, false));
        r.temperature_c = std::nextafter(-5.f, -6.f);
        CHECK(rule("permafrost").matchesFields(r, false));
        r.humidity = .6f;
        CHECK(!rule("permafrost").matchesFields(r, false));
        r.temperature_c = 18;
        r.humidity = .3f;
        auto& dunes = rule("desert_dunes");
        CHECK(!dunes.matchesFields(r, false));
        r.humidity = std::nextafter(.3f, 0.f);
        CHECK(dunes.matchesFields(r, false));
        r.temperature_c = std::nextafter(18.f, 0.f);
        CHECK(!dunes.matchesFields(r, false));
        const double limit = sphere ? .35 : double(.35f);
        CHECK(!dunes.noise->range.contains(limit));
        CHECK(dunes.noise->range.contains(std::nextafter(limit, 1.)));
        auto clearing = rule("clearing").noise->range;
        CHECK(!clearing.contains(.6f));
        CHECK(clearing.contains(.65f));
        CHECK(!clearing.contains(.7f));
        r.vegetation = VegetationType::FOREST;
        r.humidity = .7f;
        CHECK(!rule("dense_forest").matchesFields(r, false));
        r.humidity = std::nextafter(.7f, 1.f);
        CHECK(rule("dense_forest").matchesFields(r, false));
        if (sphere) {
            CHECK(schedule[1].empty());
        } else {
            const auto& burn = rule("burned_area", 1);
            const auto& dead = rule("dead_zone", 1);
            CHECK(&schedule[1].front() == &burn);
            CHECK(burn.roll->salt == 0x4255524eu);
            CHECK(dead.roll->salt == 0x44454144u);
            CHECK(burn.roll->below == .005 && dead.roll->below == .005);
        }
    }
}

TEST(feature_shipped_override) {
    test::FloraAssets assets;
    test::loadFeatureContent(assets);
    features::loadCatalog(
        assets, FileIO::readJson(ITEM_MANIFEST_PATH).at("data"), ASSET_ROOT);
    std::vector<features::Definition> definitions;
    for (const auto& text : assets.getCatalog<features::Catalog>()->snapshot) {
        auto doc = Json::parse(text);
        if (doc.at("id") == "base:beach")
            for (auto& rule : doc.at("placement"))
                rule["when"] = {{"field", "temperature_c"}, {"gt", -1000}};
        definitions.push_back(features::parse("override", doc.dump()));
    }
    auto catalog = features::compile(std::move(definitions), &assets);
    for (auto shape : {WorldShape::Torus, WorldShape::SphereOctahedral}) {
        auto settings = WorldGenSettings::fromSeed(20261212);
        settings.width = settings.height = 8;
        settings.setShape(shape);
        auto world = WorldGenerator{}.generate(
            settings, &assets, [] { return false; }, {}, catalog);
        CHECK(world.regions.size() == 64);
        for (const auto& r : world.regions)
            CHECK(r.hasOperation(TerrainOp::SandyCoast));
    }
}

namespace {
features::Definition effectFeature(std::string key, std::string effects,
                                   std::string extra = {}) {
    return features::parse(
        "effects.json",
        R"({"schema_version":1,"id":")" + key + R"(","effects":)" + effects +
            (extra.empty() ? "" : "," + extra) +
            R"(,"placement":[{"topology":"torus","stage":"regional",
"strategy":"per_region","when":{"all":[{"field":"land","in":["plains"]}]}}]})");
}
}  // namespace

TEST(feature_effect_schema) {
    auto shared = effectFeature("mod:a",
                                R"([
          {"op":"region_weight","channel":"mod:shared","fade":12,"warp":3,
           "salt":99},
          {"op":"quality_floor","channel":"mod:shared","floor":60,
           "fraction":0.2}
        ])");
    auto duplicate = effectFeature("mod:b",
                                   R"([
          {"op":"region_weight","channel":"mod:shared","fade":20,"warp":4,
           "salt":100}
        ])");
    try {
        features::compile({shared, duplicate});
        throw std::runtime_error("accepted duplicate weight channel");
    } catch (const std::runtime_error& e) {
        CHECK(std::string(e.what()).find("duplicate weight channel") !=
              std::string::npos);
    }
    auto single = effectFeature("mod:a",
                                R"([
          {"op":"region_weight","fade":12,"warp":3,"salt":99},
          {"op":"quality_floor","floor":60,"fraction":0.2},
          {"op":"tree_density","value":1.5},
          {"op":"flora_density","woody":0.4,"herbaceous":0.8},
          {"op":"cover_density","value":0.75}
        ])");
    auto reader = effectFeature("mod:b",
                                R"([
          {"op":"quality_cap","channel":"mod:a","cap":40},
          {"op":"flora_density","channel":"mod:a","woody":0.5,
           "herbaceous":0.9}
        ])");
    for (auto catalog : {features::compile({single, reader}),
                         features::compile({reader, single})}) {
        EQUAL(catalog->weights.size(), 1u, "compiled channels");
        EQUAL(catalog->weightKeys.front(), "mod:a", "channel key");
        EQUAL(catalog->weights.front().fade, 12.f, "float fade");
        EQUAL(catalog->qualityEffects.size(), 2u, "quality effects");
        EQUAL(catalog->treeEffects.size(), 1u, "tree effects");
        EQUAL(catalog->floraEffects.size(), 2u, "flora effects");
        EQUAL(catalog->coverEffects.size(), 1u, "cover effect");
        CHECK(catalog->qualityEffects[0].kind == features::QualityKind::Floor);
        EQUAL(catalog->qualityEffects[0].channel, uint8_t(0), "channel index");
        CHECK(catalog->floraEffects[0].primary == 0.4);
        CHECK(catalog->floraEffects[1].secondary == 0.9);
        CHECK(catalog->floraEffects[1].primary == 0.5);
    }
}

TEST(feature_effect_snapshot_defaults) {
    auto parsed = effectFeature("mod:a", R"([
      {"op":"region_weight","fade":12,"warp":3,"salt":99},
      {"op":"quality_floor","floor":60,"fraction":0.2},
      {"op":"quality_sparse","salt":7,"survivor_gt":0.9}
    ])");
    auto doc = Json::parse(parsed.snapshot);
    const auto& ops = doc.at("effects");
    EQUAL(ops.at(0).at("priority").get<int>(), 0, "default priority");
    EQUAL(ops.at(0).at("channel").get<std::string>(), "mod:a",
          "default channel");
    EQUAL(ops.at(1).at("ceiling").get<int>(), 100, "default ceiling");
    EQUAL(ops.at(2).at("divisor").get<int>(), 2, "default divisor");
    EQUAL(ops.at(2).at("minimum").get<int>(), 1, "default minimum");
    auto copy = features::parse("copy.json", parsed.snapshot);
    EQUAL(copy.snapshot, parsed.snapshot, "canonical effect snapshot");
}

TEST(feature_effect_errors) {
    auto rejectParse = [&](std::string effects, std::string reason) {
        try {
            features::parse(
                "effects.json",
                R"({"schema_version":1,"id":"mod:a","effects":[)" + effects +
                    R"(],"placement":[{"topology":"torus","stage":"regional",
"strategy":"per_region","when":{"all":[{"field":"land","in":["plains"]}]}}]})");
        } catch (const std::runtime_error& e) {
            CHECK(std::string(e.what()).find(reason) != std::string::npos);
            return;
        }
        throw std::runtime_error("accepted invalid effects " + effects);
    };
    rejectParse(R"({"op":"unsupported"})", "unsupported effect operation");
    rejectParse(R"({"op":"region_weight","fade":0,"warp":1,"salt":1})",
                "positive distance");
    rejectParse(R"({"op":"region_weight","fade":4,"warp":-1,"salt":1})",
                "nonnegative distance");
    rejectParse(
        R"({"op":"region_weight","fade":4,"warp":1,"salt":1,"extra":1})",
        "unknown field");
    rejectParse(R"({"op":"quality_floor","floor":101,"fraction":0.2})",
                "integer out of range");
    rejectParse(R"({"op":"quality_sparse","salt":1,"survivor_gt":1.2})",
                "number out of range");
    rejectParse(R"({"op":"surface_patch","min_weight":0.5})",
                "expected exactly one");
    rejectParse(
        R"({"op":"surface_patch","role":"ash","min_weight":1,
            "noise":{"scale":7,"salt":1,"weight":0.5},
            "detail":{"salt":2,"weight":0.5},
            "threshold":{"base":0.6,"span":0.1}})",
        "expected below 1");

    auto compileReject = [](features::Definition d, std::string reason) {
        try {
            features::compile({std::move(d)});
        } catch (const std::runtime_error& e) {
            CHECK(std::string(e.what()).find(reason) != std::string::npos);
            return;
        }
        throw std::runtime_error("accepted invalid effect graph");
    };
    compileReject(effectFeature("mod:a", R"([
      {"op":"tree_density","channel":"mod:missing","value":1.2}])"),
                  "unknown weight channel");
}

TEST(feature_effect_parity) {
    test::FloraAssets assets;
    test::loadFeatureContent(assets);
    features::loadCatalog(
        assets, FileIO::readJson(ITEM_MANIFEST_PATH).at("data"), ASSET_ROOT);
    auto catalog = assets.getCatalog<features::Catalog>();
    const auto makeWorld = [&](std::string_view key) {
        World world;
        world.genSettings.seed = 424242;
        world.genSettings.height_seed = 1234;
        world.genSettings.feature_seed = 5678;
        world.width = world.height = 5;
        world.generatorVersion = WorldMeta::GeneratorVersion;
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
        test::markCentre(world, catalog, key);
        return world;
    };
    constexpr int R = WorldWrap::RegionSize;
    constexpr int centre = 2 * R + R / 2;
    const auto baseline = soil_quality::baseline(
        424242, WorldMeta::GeneratorVersion, centre, centre,
        WorldWrap::fromRegions(5, 5).tiles, WorldWrap::fromRegions(5, 5).depth);
    const auto channel = [&](const vegetation::Weights& weights,
                             std::string_view key) {
        const auto found = std::ranges::find(catalog->weightKeys, key);
        CHECK(found != catalog->weightKeys.end());
        return weights.channels[size_t(found - catalog->weightKeys.begin())];
    };
    const std::array<std::string, 4> keys{"base:dense_forest", "base:clearing",
                                          "base:burned_area", "base:dead_zone"};
    for (size_t i = 0; i < keys.size(); ++i) {
        auto world = makeWorld(keys[i]);
        const auto weights = world.vegetationAt(centre, centre);
        CHECK(channel(weights, keys[i]) > .9f);
        if (i == 0) {
            CHECK(world.soilQualityAt(centre, centre) >= 75);
            CHECK(world.treeFactor(weights) > 1.5);
            CHECK(world.floraFactor(weights, false) > 1.2);
            CHECK(world.coverFactor(weights) > 1.05);
        } else if (i == 1) {
            CHECK(world.soilQualityAt(centre, centre) <= 50);
            CHECK(world.treeFactor(weights) < .2);
            CHECK(world.floraFactor(weights, false) >
                  world.floraFactor(weights, true));
        } else if (i == 2) {
            EQUAL(world.soilQualityAt(centre, centre), baseline,
                  "burned quality is unchanged");
            CHECK(world.treeFactor(weights) < .2);
            CHECK(world.floraFactor(weights, false) < .2);
            CHECK(world.coverFactor(weights) < .2);
        } else {
            CHECK(world.treeFactor(weights) == 0);
            CHECK(world.floraFactor(weights, false) == 0);
            CHECK(world.coverFactor(weights) == 0);
        }
    }
    // The shipped surface patch combines its broad field, independent detail
    // roll and bump field through the compiled catalog alone.
    auto burned = makeWorld("base:burned_area");
    CHECK(!catalog->patches.empty());
    bool anyAsh = false, anyBump = false;
    for (int z = centre - 64; z <= centre + 64; z += 5)
        for (int x = centre - 64; x <= centre + 64; x += 5) {
            const auto weights = burned.vegetationAt(x, z);
            for (const auto& patch : catalog->patches) {
                const bool ash = features::patchActive(
                    patch, weights, x, z, burned.genSettings.seed,
                    burned.wrap().tiles, burned.wrap().depth, false);
                const bool bump = features::patchBumpActive(
                    patch, weights, x, z, burned.genSettings.seed,
                    burned.wrap().tiles, burned.wrap().depth);
                if (bump) CHECK(ash);
                anyAsh |= ash;
                anyBump |= bump;
            }
        }
    CHECK(anyAsh);
    CHECK(anyBump);
}
TEST(feature_material_runtime) {
    test::FloraAssets assets;
    test::loadFeatureContent(assets);
    assets.load<Material>(Json::array({{{"name", "materials.mod_ice"},
                                        {"texture_albedo", "ice"},
                                        {"texture_normal", "ice_normal"}}}));
    assets.load<Block>(Json::array(
        {{{"name", "blocks.mod_ice"},
          {"material", "materials.mod_ice"},
          {"render_category", "Terrain Rock"},
          {"ice_strength",
           {{"strength_kg_per_square_metre", 10000.0},
            {"light_probe_kg", 40.0},
            {"heavy_probe_kg", 250.0}}},
          {"properties",
           {{"hardness", 1}, {"flammable", false}, {"opacity", 15}}}}}));
    features::loadCatalog(
        assets, FileIO::readJson(ITEM_MANIFEST_PATH).at("data"), ASSET_ROOT);
    auto shipped = assets.getCatalog<features::Catalog>();
    std::vector<features::Definition> definitions;
    for (const auto& text : shipped->snapshot) {
        auto doc = Json::parse(text);
        const auto id = doc.at("id").get<std::string>();
        if (id == "base:burned_area") doc["materials"]["ash"] = "blocks.loam";
        if (id == "base:salt_flats")
            doc["materials"]["salt_crust"] = "blocks.sandstone";
        if (id == "base:permafrost")
            doc["materials"]["permafrost"] = "blocks.shale";
        if (id == "base:volcano") {
            doc["materials"]["basalt"] = "blocks.granite";
            doc["materials"]["volcanic_vent"] = "blocks.heater";
        }
        if (id == "base:glacier")
            doc["materials"]["glacier"] = "blocks.mod_ice";
        if (doc.value("kind", "feature") == "world_materials") {
            doc["materials"]["frozen_water"] = "blocks.mod_ice";
            doc["materials"]["snow_deposit"] = "blocks.loam";
        }
        definitions.push_back(features::parse("alternate.json", doc.dump()));
    }
    auto catalog = features::compile(definitions, &assets);
    const auto& blocks = assets.getStorage<Block>();
    const auto blockId = [&](const char* name) { return blocks.get(name).id; };
    EQUAL(catalog->materialBlockByRole(features::MaterialRole::Basalt),
          blockId("blocks.granite"), "alternate basalt");
    EQUAL(catalog->materialBlockByRole(features::MaterialRole::VolcanicVent),
          blockId("blocks.heater"), "alternate vent");
    EQUAL(catalog->materialBlockByRole(features::MaterialRole::SaltCrust),
          blockId("blocks.sandstone"), "alternate salt");
    EQUAL(catalog->materialBlockByRole(features::MaterialRole::Permafrost),
          blockId("blocks.shale"), "alternate permafrost");
    EQUAL(catalog->materialBlockByRole(features::MaterialRole::Glacier),
          blockId("blocks.mod_ice"), "alternate glacier");
    EQUAL(catalog->worldMaterials->frozenWaterBlock, blockId("blocks.mod_ice"),
          "alternate frozen water");
    EQUAL(catalog->worldMaterials->snowDepositBlock, blockId("blocks.loam"),
          "alternate snow deposit");

    const auto makeWorld = [&](std::string_view key) {
        World world;
        world.width = world.height = 5;
        world.genSettings.width = world.height = 5;
        world.genSettings.seed = 20261212;
        world.genSettings.height_seed = 1234;
        world.genSettings.humidity_seed = 1235;
        world.genSettings.temperature_seed = 1236;
        world.genSettings.feature_seed = 5678;
        world.generatorVersion = WorldMeta::GeneratorVersion;
        world.regions.resize(25);
        for (int z = 0; z < 5; ++z)
            for (int x = 0; x < 5; ++x) {
                auto& region = world.regions[size_t(z) * 5 + x];
                region = test::regionAt(SEA_LEVEL_Y + 76);
                region.coord = {unsigned(x), unsigned(z)};
                region.land = LandType::PLAINS;
                region.vegetation = VegetationType::GRASS;
                region.humidity = .32f;
                region.temperature_c = 14;
                region.water_distance = 64;
                region.crust = CrustType::CONTINENTAL;
                region.river.flow = RiverFlowDirection::NO;
            }
        test::markCentre(world, catalog, key);
        return world;
    };

    // captureRegion resolves every material slot from the immutable catalog.
    {
        auto world = makeWorld("");
        const auto halo = TerrainNeighborhood::capture(world, {2, 2}, assets);
        const auto& region = halo.at(2, 2);
        EQUAL(int(region.ice_block_id), int(blockId("blocks.mod_ice")),
              "captured glacier");
        EQUAL(int(region.basalt_block_id), int(blockId("blocks.granite")),
              "captured basalt");
        EQUAL(int(region.volcanic_vent_block_id), int(blockId("blocks.heater")),
              "captured vent");
        EQUAL(int(region.salt_crust_block_id), int(blockId("blocks.sandstone")),
              "captured salt");
        EQUAL(int(region.permafrost_block_id), int(blockId("blocks.shale")),
              "captured permafrost");
        EQUAL(int(region.ash_block_id), int(blockId("blocks.loam")),
              "captured ash");
    }
    // Burned ash patches use the alternate soil block from the compiled slot.
    {
        auto world = makeWorld("base:burned_area");
        const auto halo = TerrainNeighborhood::capture(world, {2, 2}, assets);
        const TerrainSampler sampler(halo);
        const auto columns = sampler.columns(16, 16);
        CHECK(!catalog->patches.empty());
        const auto& patch = catalog->patches.front();
        int matched = 0;
        for (int z = 0; z < Chunk::SIZE_Z; ++z)
            for (int x = 0; x < Chunk::SIZE_X; ++x) {
                const int wx = 16 * Chunk::SIZE_X + x;
                const int wz = 16 * Chunk::SIZE_Z + z;
                const auto weights = world.vegetationAt(wx, wz);
                if (!features::patchActive(
                        patch, weights, wx, wz, world.genSettings.seed,
                        world.wrap().tiles, world.wrap().depth, false))
                    continue;
                ++matched;
                const auto& soil = columns.columns[z * Chunk::SIZE_X + x].soil;
                CHECK(soil.count > 0);
                EQUAL(int(soil.layers[0].block_id), int(blockId("blocks.loam")),
                      "alternate ash block");
            }
        CHECK(matched > 0);
    }
    // Salt crust and permafrost landform layers use compiled soil effects.
    {
        auto world = makeWorld("base:salt_flats");
        const auto halo = TerrainNeighborhood::capture(world, {2, 2}, assets);
        const TerrainSampler sampler(halo);
        bool found = false;
        for (int z = 2 * TerrainTuning::RegionZ;
             z < 3 * TerrainTuning::RegionZ && !found; ++z)
            for (int x = 2 * TerrainTuning::RegionX;
                 x < 3 * TerrainTuning::RegionX && !found; ++x) {
                if (!sampler.landmarkAt(x, z).salt) continue;
                const auto terrain = sampler.sample(x, z);
                const auto soil = sampler.soil(x, z, terrain);
                if (soil.count == 0) continue;
                EQUAL(int(soil.layers[0].block_id),
                      int(blockId("blocks.sandstone")), "alternate salt");
                found = true;
            }
        CHECK(found);
    }
    {
        auto world = makeWorld("base:permafrost");
        const auto halo = TerrainNeighborhood::capture(world, {2, 2}, assets);
        const TerrainSampler sampler(halo);
        bool found = false;
        for (int z = 2 * TerrainTuning::RegionZ;
             z < 3 * TerrainTuning::RegionZ && !found; ++z)
            for (int x = 2 * TerrainTuning::RegionX;
                 x < 3 * TerrainTuning::RegionX && !found; ++x) {
                if (!sampler.landmarkAt(x, z).frozen) continue;
                const auto terrain = sampler.sample(x, z);
                const auto soil = sampler.soil(x, z, terrain);
                for (int i = 1; i < soil.count; ++i)
                    if (soil.layers[i].block_id == blockId("blocks.shale")) {
                        found = true;
                        break;
                    }
            }
        CHECK(found);
    }
    // Volcano basalt and vent blocks follow the feature slots.
    {
        auto world = makeWorld("base:volcano");
        const auto halo = TerrainNeighborhood::capture(world, {2, 2}, assets);
        const TerrainSampler sampler(halo);
        const int cx = 2 * TerrainTuning::RegionX + TerrainTuning::RegionX / 2;
        const int cz = 2 * TerrainTuning::RegionZ + TerrainTuning::RegionZ / 2;
        const auto volcano = sampler.volcanoAt(cx, cz);
        EQUAL(int(volcano.basaltBlock), int(blockId("blocks.granite")),
              "alternate volcano basalt");
        EQUAL(int(volcano.ventBlock), int(blockId("blocks.heater")),
              "alternate volcano vent");
        const auto terrain = sampler.sample(cx, cz);
        const auto soil = sampler.soil(cx, cz, terrain);
        CHECK(soil.count > 0);
        EQUAL(int(soil.layers[0].block_id), int(blockId("blocks.granite")),
              "volcano soil uses alternate basalt");
    }
    // Glacier columns use the glacier slot.
    {
        auto world = makeWorld("base:glacier");
        const auto halo = TerrainNeighborhood::capture(world, {2, 2}, assets);
        const TerrainSampler sampler(halo);
        const int cx = 2 * TerrainTuning::RegionX + TerrainTuning::RegionX / 2;
        const int cz = 2 * TerrainTuning::RegionZ + TerrainTuning::RegionZ / 2;
        const auto terrain = sampler.sample(cx, cz);
        const auto soil = sampler.soil(cx, cz, terrain);
        CHECK(soil.count > 0);
        EQUAL(int(soil.layers[0].block_id), int(blockId("blocks.mod_ice")),
              "alternate glacier block");
    }
}

TEST(feature_world_material_runtime) {
    test::FloraAssets assets;
    test::loadFeatureContent(assets);
    assets.load<Material>(Json::array({{{"name", "materials.mod_ice"},
                                        {"texture_albedo", "ice"},
                                        {"texture_normal", "ice_normal"}}}));
    assets.load<Block>(Json::array(
        {{{"name", "blocks.mod_ice"},
          {"material", "materials.mod_ice"},
          {"render_category", "Terrain Rock"},
          {"ice_strength",
           {{"strength_kg_per_square_metre", 10000.0},
            {"light_probe_kg", 40.0},
            {"heavy_probe_kg", 250.0}}},
          {"properties",
           {{"hardness", 1}, {"flammable", false}, {"opacity", 15}}}}}));
    auto worldMaterials =
        features::parse("materials.json",
                        R"({"schema_version":1,"kind":"world_materials",
            "id":"base:world_materials",
            "materials":{"frozen_water":"blocks.mod_ice",
                         "snow_deposit":"blocks.loam"}})");
    const auto root = std::filesystem::path(ASSET_ROOT);
    auto readFeature = [&](const char* file) {
        auto doc = FileIO::readJson(root / file);
        doc.erase("materials");
        return features::parse(file, doc.dump());
    };
    auto catalog = features::compile(
        {worldMaterials,
         readFeature("assets/data/features/regional/ice_grave.json"),
         readFeature("assets/data/features/regional/ice_sheet.json"),
         readFeature("assets/data/features/regional/sea_ice.json")},
        &assets);
    const auto ice = assets.getStorage<Block>().get("blocks.mod_ice").id;
    const auto snow = assets.getStorage<Block>().get("blocks.loam").id;

    World world{};
    world.width = world.height = 1;
    world.genSettings = WorldGenSettings::fromSeed(7);
    world.genSettings.width = world.genSettings.height = 1;
    world.generatorVersion = WorldMeta::GeneratorVersion;
    world.setShape(WorldShape::Torus);
    world.featureContext = features::bindContext(
        catalog, WorldShape::Torus, world.genSettings.feature_seed);
    world.regions.resize(1);
    auto& region = world.regions[0];
    region = test::regionAt(SEA_LEVEL_Y - 10);
    region.coord = {0, 0};
    region.land = LandType::WATER;
    region.vegetation = VegetationType::NONE;
    region.temperature_c = -20;
    region.humidity = .5f;
    region.biome = BiomeType::POLAR;
    region.crust = CrustType::OCEANIC;
    region.river.flow = RiverFlowDirection::NO;
    region.addOperation(TerrainOp::ThinIce | TerrainOp::Sheet);

    LocationGenerator generator;
    ThreadPool pool(1);
    ChunkMesher mesher{assets};
    ChunkManager chunks(generator, pool, &mesher, world, &assets);
    const auto load = [&](ChunkCoord coord) {
        chunks.registerChunk(coord, {0, 0, 0}, &region);
        chunks.request(coord);
        for (int i = 0; i < 100 && !chunks.isReady(coord); ++i) {
            chunks.update();
            pool.wait();
        }
        CHECK(chunks.isReady(coord));
        return chunks.request(coord);
    };
    int iceTiles = 0, snowTiles = 0;
    const unsigned baseSlab = SEA_LEVEL_Y / Chunk::SIZE_Y;
    for (unsigned cy : {baseSlab - 1, baseSlab, baseSlab + 1}) {
        const auto* chunk = load({0, cy, 0});
        for (int z = 0; z < Chunk::SIZE_Z; ++z)
            for (int y = 0; y < Chunk::SIZE_Y; ++y)
                for (int x = 0; x < Chunk::SIZE_X; ++x) {
                    const uint8_t block = chunk->tiles[z][y][x].block_id;
                    iceTiles += block == ice;
                    snowTiles += block == snow;
                }
    }
    CHECK(iceTiles > 0);
    CHECK(snowTiles > 0);
    pool.wait();
}

TEST(feature_effect_runtime) {
    test::FloraAssets assets;
    test::loadFeatureContent(assets);
    features::loadCatalog(
        assets, FileIO::readJson(ITEM_MANIFEST_PATH).at("data"), ASSET_ROOT);
    auto shipped = assets.getCatalog<features::Catalog>();
    auto variant = [&](std::string_view id, auto&& change) {
        std::vector<features::Definition> defs;
        for (const auto& text : shipped->snapshot) {
            auto doc = Json::parse(text);
            if (doc.at("id") == id) change(doc);
            defs.push_back(features::parse("variant.json", doc.dump()));
        }
        return features::compile(std::move(defs), &assets);
    };
    auto makeWorld = [&](std::string_view key) {
        World world;
        world.width = world.height = 5;
        world.genSettings.width = world.height = 5;
        world.genSettings.seed = 20261212;
        world.genSettings.height_seed = 1234;
        world.genSettings.humidity_seed = 1235;
        world.genSettings.temperature_seed = 1236;
        world.genSettings.feature_seed = 5678;
        world.generatorVersion = WorldMeta::GeneratorVersion;
        world.regions.resize(25);
        for (int z = 0; z < 5; ++z)
            for (int x = 0; x < 5; ++x) {
                auto& region = world.regions[size_t(z) * 5 + x];
                region = test::regionAt(SEA_LEVEL_Y + 76);
                region.coord = {unsigned(x), unsigned(z)};
                region.land = LandType::PLAINS;
                region.vegetation = VegetationType::FOREST;
                region.humidity = .75f;
                region.temperature_c = 18;
                region.biome = BiomeType::TEMPERATE;
                region.crust = CrustType::CONTINENTAL;
                region.river.flow = RiverFlowDirection::NO;
            }
        test::markCentre(world, shipped, key);
        return world;
    };
    const auto ashCount = [&](World world,
                              const std::shared_ptr<const features::Catalog>& c,
                              uint8_t ash) {
        test::markCentre(world, c, "base:burned_area");
        const auto halo = TerrainNeighborhood::capture(world, {2, 2}, assets);
        const auto columns = TerrainSampler(halo).columns(16, 16);
        int count = 0;
        for (const auto& column : columns.columns)
            count +=
                column.soil.count > 0 && column.soil.layers[0].block_id == ash;
        return count;
    };
    const auto ash = assets.getStorage<Block>().get("blocks.ash").id;
    const auto original = ashCount(makeWorld("base:burned_area"), shipped, ash);
    CHECK(original > 0);
    auto noPatch = variant("base:burned_area", [](Json& doc) {
        for (auto& effect : doc.at("effects"))
            if (effect.at("op") == "surface_patch") {
                effect["threshold"]["base"] = 1;
                effect["threshold"]["span"] = 0;
            }
    });
    EQUAL(ashCount(makeWorld("base:burned_area"), noPatch, ash), 0,
          "changed patch definition controls new columns");

    auto forest = makeWorld("base:dense_forest");
    forest.featureContext =
        features::bindContext(shipped, WorldShape::Torus, 5678);
    const auto weights = forest.vegetationAt(320, 320);
    const double originalTree = forest.treeFactor(weights);
    auto weaker = variant("base:dense_forest", [](Json& doc) {
        for (auto& effect : doc.at("effects"))
            if (effect.at("op") == "tree_density") effect["value"] = 0.5;
    });
    forest.featureContext =
        features::bindContext(weaker, WorldShape::Torus, 5678);
    const auto weakerWeights = forest.vegetationAt(320, 320);
    const double weakerTree = forest.treeFactor(weakerWeights);
    CHECK(originalTree > 1.0);
    CHECK(weakerTree < originalTree);
    EQUAL(weakerTree < 1.0, true, "changed density factor");
}

TEST(feature_effect_material_errors) {
    test::FloraAssets assets;
    test::loadFeatureContent(assets);
    auto rejects = [&](features::Definition d, std::string reason) {
        try {
            features::compile({std::move(d)}, &assets);
        } catch (const std::runtime_error& e) {
            CHECK(std::string(e.what()).find(reason) != std::string::npos);
            return;
        }
        throw std::runtime_error("accepted invalid effect material");
    };
    const auto patch = [](std::string material) {
        return effectFeature("mod:a",
                             R"([
          {"op":"region_weight","fade":4,"warp":1,"salt":1},
          {"op":"surface_patch",)" +
                                 material +
                                 R"(,"min_weight":0.3,
           "noise":{"scale":7,"salt":1,"weight":0.5},
           "detail":{"salt":2,"weight":0.5},
           "threshold":{"base":0.6,"span":0.1}}])");
    };
    rejects(patch(R"("role":"ash")"), "material role is not bound");
    rejects(patch(R"("block":"blocks.heater")"),
            "expected inert opaque terrain solid");
    auto withMaterials =
        effectFeature("mod:a",
                      R"([
          {"op":"region_weight","fade":4,"warp":1,"salt":1},
          {"op":"surface_patch","role":"ash","min_weight":0.3,
           "noise":{"scale":7,"salt":1,"weight":0.5},
           "detail":{"salt":2,"weight":0.5},
           "threshold":{"base":0.6,"span":0.1}}])",
                      R"("materials":{"ash":"blocks.salt_crust"})");
    rejects(withMaterials, "expected inert opaque terrain soil");
    auto soil = features::parse("soil.json",
                                R"({"schema_version":1,"id":"mod:soil",
            "materials":{"permafrost":"blocks.shale"},
            "soil_effects":[{"op":"replace_substrate","role":"salt_crust",
                             "weight_gt":0.2}]})");
    rejects(soil, "material role is not bound");
}

TEST(feature_effect_mod_world) {
    test::FloraAssets assets;
    test::loadFeatureContent(assets);
    features::loadCatalog(
        assets, FileIO::readJson(ITEM_MANIFEST_PATH).at("data"), ASSET_ROOT);
    auto shipped = assets.getCatalog<features::Catalog>();
    std::vector<features::Definition> definitions;
    for (const auto& text : shipped->snapshot)
        definitions.push_back(features::parse("shipped.json", text));
    definitions.push_back(features::parse(
        "mod_scorched.json",
        R"({"schema_version":1,"id":"mod:scorched","tags":["vegetation"],
            "materials":{"ash":"blocks.loam"},
            "effects":[
              {"op":"region_weight","fade":32,"warp":8,"salt":12345},
              {"op":"quality_cap","cap":20},
              {"op":"tree_density","value":0.25},
              {"op":"surface_patch","role":"ash","min_weight":0.2,
               "noise":{"scale":7,"salt":11,"weight":0.68},
               "detail":{"salt":12,"weight":0.32},
               "threshold":{"base":0.0,"span":0.0}}
            ],
            "placement":[{
              "topology":"torus","stage":"regional","strategy":"per_region",
              "priority":2,
              "when":{"all":[
                {"field":"land","in":["plains","hills"]},
                {"field":"vegetation","in":["grass","shrub","forest","rainforest"]}
              ]}
            }]})"));
    auto catalog = features::compile(definitions, &assets);
    auto settings = WorldGenSettings::fromSeed(20261212);
    settings.width = settings.height = 8;
    settings.setShape(WorldShape::Torus);
    auto world = WorldGenerator{}.generate(
        settings, &assets, [] { return false; }, {}, catalog);
    CHECK(world.featureContext);
    features::Reference ref("mod:scorched");
    std::vector<size_t> regions;
    for (size_t i = 0; i < world.regions.size(); ++i)
        if (world.regions[i].hasFeature(ref, world.featureContext.get()))
            regions.push_back(i);
    CHECK(!regions.empty());
    const auto& region = world.regions[regions.front()];
    const int64_t cx = int64_t(region.coord.x) * TerrainTuning::RegionX +
                       TerrainTuning::RegionX / 2;
    const int64_t cz = int64_t(region.coord.y) * TerrainTuning::RegionZ +
                       TerrainTuning::RegionZ / 2;
    const auto weights = world.vegetationAt(cx, cz);
    CHECK(world.treeFactor(weights) < 0.5);
    CHECK(world.soilQualityAt(cx, cz) <= 20);
    const auto loam = assets.getStorage<Block>().get("blocks.loam").id;
    bool surfaced = false;
    for (const size_t index : regions) {
        const auto coord = world.regions[index].coord;
        const auto halo = TerrainNeighborhood::capture(world, coord, assets);
        const TerrainSampler sampler(halo);
        const auto columns = sampler.columns(
            coord.x * CHUNKS_PER_REGION + CHUNKS_PER_REGION / 2,
            coord.y * CHUNKS_PER_REGION + CHUNKS_PER_REGION / 2);
        const auto& soil = columns.columns[0].soil;
        if (soil.count > 0 && soil.layers[0].block_id == loam) {
            surfaced = true;
            break;
        }
    }
    CHECK(surfaced);
}

TEST(feature_landform_relief) {
    auto source =
        FileIO::readBytes(std::filesystem::path(ASSET_ROOT) /
                          "assets/data/features/landforms/crater.json");
    auto doc = Json::parse(source);
    doc["id"] = "mod:impact";
    doc["landform"]["fallback"] = false;
    doc["landform"]["min_radius"] = 1.;
    doc["landform"]["max_radius"] = 1.;
    doc["landform"]["chance"] = 1.;
    auto d = features::parse("impact.json", doc.dump());
    World world{};
    world.width = world.height = 1;
    world.regions.resize(1);
    world.regions.front().land = LandType::PLAINS;
    world.featureContext =
        features::bindContext(features::compile({d}), WorldShape::Torus, 0);
    CHECK(!landforms::selectMissingCrater(world, {}));
    auto site = landforms::reliefSiteAt(world, 0, 0);
    CHECK(site.candidate);
    EQUAL(site.footprint.radius, double(WorldWrap::RegionSize),
          "custom radius");
    CHECK(world.featureContext->catalog->references.front().operation ==
          TerrainOp::Bowl);
    auto bench =
        FileIO::readJson(std::filesystem::path(ASSET_ROOT) /
                         "assets/data/features/landforms/plateau.json");
    bench["landform"]["chance"] = 1.;
    bench["landform"]["priority"] = 1;
    for (auto shape : {WorldShape::Torus, WorldShape::SphereOctahedral}) {
        world.width = world.height = 8;
        world.setShape(shape);
        world.regions.resize(64);
        for (auto& region : world.regions) region.land = LandType::WATER;
        world.regions[2 * 8 + 2].land = LandType::PLAINS;
        auto& hill = world.regions[2 * 8 + 3];
        hill.land = LandType::HILLS;
        hill.height = .62f;
        world.featureContext = features::bindContext(
            features::compile({d, features::parse("bench", bench.dump())}),
            shape, 0);
        auto bowlSite = landforms::reliefSiteAt(world, 2, 2);
        auto benchSite = landforms::reliefSiteAt(world, 3, 2);
        CHECK(bowlSite.candidate &&
              bowlSite.kind == landforms::LandmarkKind::Crater);
        CHECK(benchSite.candidate &&
              benchSite.kind == landforms::LandmarkKind::Plateau);
        CHECK(landforms::reliefOverlapsSelected(world, 2, 2, bowlSite.footprint,
                                                false));
        CHECK(!landforms::reliefOverlapsSelected(world, 3, 2,
                                                 benchSite.footprint, false));
    }
    doc["landform"]["max_radius"] = 1.51;
    rejects(doc.dump(), "max_radius");
    doc["landform"]["max_radius"] = 1.;
    doc["landform"]["rim_end"] = .58;
    rejects(doc.dump(), "invalid bowl range");
}

TEST(feature_landform_clusters) {
    auto doc = FileIO::readJson(std::filesystem::path(ASSET_ROOT) /
                                "assets/data/features/landforms/badlands.json");
    auto& p = doc["landform"];
    p["chance"] = 1.;
    p["min_lift_m"] = p["max_lift_m"] = 7;
    auto context = features::bindContext(
        features::compile({features::parse("dome", doc.dump())}),
        WorldShape::SphereOctahedral, 0);
    World world{};
    world.width = world.height = 32;
    world.setShape(WorldShape::SphereOctahedral);
    for (int z = 20; z < 32; ++z)
        for (int x = 20; x < 32; ++x) {
            auto cluster = landforms::clusterAtSphere(
                landforms::ClusterFamily::Badlands, x, z, 0, world.topology(),
                context.get());
            CHECK(cluster.active && cluster.cellSizeX == 12 &&
                  cluster.cellSizeZ == 12);
            EQUAL(cluster.maxLift, 7., "shared clipped dome");
            CHECK(cluster.weightAt(cluster.centerX, cluster.centerZ, 0, 0) ==
                  1.);
        }
    p["max_half"] = 10.1;
    rejects(doc.dump(), "max_half");
}

TEST(feature_landform_cone) {
    test::FloraAssets assets;
    test::loadFeatureContent(assets);
    auto doc = FileIO::readJson(std::filesystem::path(ASSET_ROOT) /
                                "assets/data/features/landforms/volcano.json");
    auto& p = doc["landform"];
    p["min_radius"] = p["max_radius"] = 80;
    p["min_vent"] = p["max_vent"] = 5;
    p["lava_m"] = 2;
    p["vent_heat"] = false;
    p["salt"] = 45;
    for (auto shape : {WorldShape::Torus, WorldShape::SphereOctahedral}) {
        World world{};
        world.width = world.height = 8;
        world.setShape(shape);
        world.generatorVersion = WorldMeta::GeneratorVersion;
        world.genSettings.feature_seed = 42;
        world.featureContext = features::bindContext(
            features::compile({features::parse("cone", doc.dump())}, &assets),
            shape, 42);
        world.regions.resize(64);
        for (unsigned z = 0; z < 8; ++z)
            for (unsigned x = 0; x < 8; ++x) {
                auto& r = world.regions[z * 8 + x];
                r = test::regionAt(SEA_LEVEL_Y + 76);
                r.coord = {x, z};
                r.crust = CrustType::CONTINENTAL;
                r.land = LandType::PLAINS;
                r.water_distance = 10;
            }
        auto& region = world.regions[27];
        region.addOperation(TerrainOp::Cone);
        landforms::VolcanoOwner owner;
        CHECK(landforms::volcanoOwnerForCell(
            3, 3, region.land_height_m, 42, owner, world.featureContext.get()));
        EQUAL(owner.outerRadius, 80., "cone bound");
        EQUAL(owner.lavaY, owner.bedY + 2, "pool depth");
        auto halo = TerrainNeighborhood::capture(world, {3, 3}, assets);
        landforms::VolcanoField field;
        field.build(halo);
        int x = std::lround(owner.centerX), z = std::lround(owner.centerZ);
        auto sample = field.at(x, z);
        CHECK(sample.ventCenter && !sample.ventBlock &&
              sample.lavaTopY == owner.lavaY);
        for (int dx = -82; dx <= 82; dx++) {
            EQUAL(field.dryAt(x + dx, z), landforms::dryAt(world, x + dx, z),
                  "global summit");
            CHECK(field.at(x + dx, z).present ==
                  (std::hypot(x + dx - owner.centerX, z - owner.centerZ) < 80));
        }
    }
    p["max_radius"] = 191;
    rejects(doc.dump(), "max_radius");
}

TEST(feature_landform_strip) {
    auto doc = FileIO::readJson(std::filesystem::path(ASSET_ROOT) /
                                "assets/data/features/landforms/ravine.json");
    doc["id"] = "mod:gully";
    auto& p = doc["landform"];
    p["chance"] = 1.;
    p["salt"] = 123;
    p["bend"] = p["bend_span"] = 0;
    for (int n = 2; n <= 5; ++n) {
        p["min_members"] = p["max_members"] = n;
        auto context = features::bindContext(
            features::compile({features::parse("strip", doc.dump())}),
            WorldShape::SphereOctahedral, 0);
        const int code = 1 + 4 * (n - 2) + 2;
        for (int x = 0; x < n; ++x) {
            auto strip = landforms::sphereRavineStripForRegion(
                x, 0, 0, n, n, code, context.get());
            CHECK(strip.active && strip.regionCount == n &&
                  strip.selector == code);
            CHECK(strip.curveAmplitude == 0 && strip.seed == 123);
        }
        CHECK(!landforms::ravineStripAtCanonicalCell(0, 0, 0, n - 1, n, code,
                                                     context.get())
                   .active);
        CHECK(!landforms::ravineStripAtCellStart(0, 0, 0, 5, 5, code,
                                                 context.get())
                   .active);
    }
    p["max_members"] = 6;
    rejects(doc.dump(), "max_members");
}

TEST(feature_landform_ridge) {
    auto doc = FileIO::readJson(std::filesystem::path(ASSET_ROOT) /
                                "assets/data/features/landforms/cliff.json");
    auto& p = doc["landform"];
    p["chance"] = 1.;
    p["clearance"] = 0.;
    p["max_rise_m"] = 24;
    World world{};
    world.width = world.height = 6;
    world.generatorVersion = WorldMeta::GeneratorVersion;
    world.featureContext = features::bindContext(
        features::compile({features::parse("ridge", doc.dump())}),
        WorldShape::Torus, 0);
    CHECK(landforms::cliffSiteSelected(0, 0, 0, world.featureContext.get()));
    world.regions.resize(36);
    for (unsigned z = 0; z < 6; ++z)
        for (unsigned x = 0; x < 6; ++x) {
            auto& r = world.regions[z * 6 + x];
            r = test::regionAt(420);
            r.coord = {x, z};
            r.land = LandType::HILLS;
        }
    world.regions[7].addOperation(TerrainOp::Ridge);
    test::Assets assets;
    auto data = TerrainNeighborhood::capture(world, {1, 1}, assets);
    TerrainSampler sampler(data);
    bool shaped = false;
    for (int z = 0; z < 3 * WorldWrap::RegionSize; z += 4)
        for (int x = 0; x < 3 * WorldWrap::RegionSize; x += 4) {
            auto cliff = sampler.cliff(x, z);
            CHECK(!cliff.present);
            shaped |= cliff.shaped;
        }
    CHECK(shaped);
    p["max_rise_m"] = 257;
    rejects(doc.dump(), "max_rise_m");
}

TEST(feature_landform_ice) {
    test::FloraAssets assets;
    test::loadFeatureContent(assets);
    auto doc = FileIO::readJson(std::filesystem::path(ASSET_ROOT) /
                                "assets/data/features/landforms/glacier.json");
    auto& p = doc["landform"];
    p["min_extent"] = p["max_extent"] = 192;
    p["max_rise_m"] = p["min_rise_m"] = 12;
    p["pointed_chance"] = p["mound_chance"] = 1.;
    p["land_chance"] = 1.;
    p["relief_bonus"] = 0.;
    World world{};
    world.width = world.height = 5;
    world.generatorVersion = WorldMeta::GeneratorVersion;
    world.featureContext = features::bindContext(
        features::compile({features::parse("ice", doc.dump())}, &assets),
        WorldShape::Torus, 0);
    world.genSettings.feature_seed = 0;
    world.regions.resize(25);
    for (unsigned z = 0; z < 5; ++z)
        for (unsigned x = 0; x < 5; ++x) {
            auto& r = world.regions[z * 5 + x];
            r = test::regionAt(SEA_LEVEL_Y + 72);
            r.coord = {x, z};
            r.land = LandType::HILLS;
            r.temperature_c = -5;
        }
    landforms::selectGlaciers(world);
    CHECK(!world.regions[12].hasOperation(TerrainOp::IceMass));
    world.regions[12].temperature_c = -6;
    landforms::selectGlaciers(world);
    CHECK(world.regions[12].hasOperation(TerrainOp::IceMass));
    auto ice = landforms::glacierAt(2, 2, 0, world.featureContext.get());
    CHECK(ice.pointed && ice.rise == 12);
    auto halo = TerrainNeighborhood::capture(world, {3, 2}, assets);
    TerrainSampler sampler(halo);
    bool crosses = false;
    for (int x = 3 * WorldWrap::RegionSize; x <= ice.centerX + ice.extent + 1;
         ++x) {
        const bool present = ice.heightAt(x, ice.centerZ) > 0;
        crosses |= present;
        EQUAL(bool(sampler.glacierAt(x, int(ice.centerZ))), present,
              "neighbor ice extent");
    }
    CHECK(crosses);
    p["max_rise_m"] = 31;
    rejects(doc.dump(), "max_rise_m");
}

TEST(feature_landform_snapshot) {
    auto doc = FileIO::readJson(std::filesystem::path(ASSET_ROOT) /
                                "assets/data/features/landforms/ravine.json");
    doc["id"] = "mod:gully";
    doc["landform"]["chance"] = 1.;
    doc["landform"]["salt"] = 123;
    auto definition = features::parse("strip", doc.dump());
    doc["id"] = "mod:second";
    bool rejected = false;
    try {
        features::compile({definition, features::parse("second", doc.dump())});
    } catch (const std::runtime_error& e) {
        rejected = std::string(e.what()).find("conflicting operation owner") !=
                   std::string::npos;
    }
    CHECK(rejected);
    World world{};
    world.width = world.height = 8;
    world.regions.resize(64);
    world.featureContext = features::bindContext(
        features::compile({definition}), WorldShape::Torus, 0);
    feature_codec::Table table;
    for (int i = 0; i < 2; ++i) {
        auto& r = world.regions[i];
        r.addOperation(TerrainOp::Strip);
        r.ravine = 3;
        table.intern(r.features);
    }
    auto snapshot = feature_codec::snapshot(world);
    auto memberships = feature_codec::memberships(world, table);
    auto instances = feature_codec::instances(world);
    BinaryReader body(instances);
    CHECK(body.read<uint32_t>() == 1);
    EQUAL(body.readString(128), std::string("mod:gully"), "saved strip owner");
    World restored{};
    restored.width = restored.height = 8;
    restored.regions.resize(64);
    auto sets =
        feature_codec::restore(restored, snapshot, memberships, nullptr);
    for (int i = 0; i < 2; ++i) restored.regions[i].features = sets.sets.at(0);
    feature_codec::restoreInstances(restored, instances);
    for (int i = 0; i < 2; ++i) {
        auto& r = restored.regions[i];
        CHECK(r.hasFeature(features::Reference("mod:gully"),
                           restored.featureContext.get()));
        auto strip = landforms::ravineStripForRegion(
            i, 0, 0, 8, 8, r.ravine, restored.featureContext.get());
        CHECK(strip.active && strip.seed == 123 && strip.regionCount == 2);
    }
    CHECK(feature_codec::snapshot(restored) == snapshot);
    CHECK(feature_codec::instances(restored) == instances);
}

TEST(feature_water_wetlands) {
    auto read = [](std::string name) {
        return FileIO::readJson(std::filesystem::path(ASSET_ROOT) /
                                "assets/data/features/water" /
                                (name + ".json"));
    };
    auto doc = read("oasis");
    doc["id"] = "mod:spring";
    doc["landform"]["salt"] = 123;
    doc["landform"]["min_radius"] = 3;
    doc["landform"]["max_radius"] = 3;
    doc["landform"]["bank_m"] = 0;
    auto catalog =
        features::compile({features::parse("spring", doc.dump()),
                           features::parse("core", read("swamp").dump()),
                           features::parse("edge", read("marsh").dump())});
    const auto& p = *catalog->landforms;
    CHECK(!p.core.accepts(.6));
    CHECK(p.core.accepts(std::nextafter(.6, 1.)));
    CHECK(p.fringe.accepts(.05));
    CHECK(!p.fringe.accepts(std::nextafter(.05, 0.)));
    World world{};
    world.width = world.height = 1;
    world.generatorVersion = WorldMeta::GeneratorVersion;
    world.regions.resize(1);
    auto& r = world.regions.front();
    r.land = LandType::PLAINS;
    r.land_height_m = 500;
    r.addOperation(TerrainOp::Pocket);
    world.featureContext = features::bindContext(catalog, world.shape, 0);
    auto site = landforms::landmarkFootprint(
        landforms::LandmarkKind::Oasis, 0, 0, world.genSettings.feature_seed,
        world.generatorVersion, world.featureContext.get());
    CHECK(!landforms::oasisBankAt(world, site.centerX + 8, site.centerZ));
    r.addOperation(TerrainOp::Basin);
    CHECK(landforms::oasisBankAt(world, site.centerX + 8, site.centerZ));
    doc["landform"]["min_radius"] = 4;
    rejects(doc.dump(), "invalid pocket range");
}

TEST(feature_water_results) {
    const auto path =
        std::filesystem::path(ASSET_ROOT) / "assets/data/features/water";
    auto lake = FileIO::readJson(path / "lake.json");
    auto delta = FileIO::readJson(path / "delta.json");
    lake["id"] = "mod:tarn";
    lake["landform"]["coverage_min"] = 17;
    delta["id"] = "mod:estuary";
    delta["landform"]["outlets_min"] = 4;
    delta["landform"]["chance"] = .25;
    auto catalog = features::compile({features::parse("lake", lake.dump()),
                                      features::parse("delta", delta.dump())});
    const auto& p = *catalog->landforms;
    CHECK(!p.basin.covers(false, 16));
    CHECK(p.basin.covers(false, 17));
    CHECK(!p.basin.covers(true, 16384));
    CHECK(!p.fan.labels(3));
    CHECK(p.fan.labels(4));
    CHECK(!p.fan.qualifies(false, 18, .25));
    CHECK(p.fan.qualifies(false, 18, std::nextafter(.25, 0.)));
    CHECK(!p.fan.qualifies(true, 27, 0));
    CHECK(p.fan.qualifies(true, 128, .9));
    lake["landform"]["coverage_min"] = 0;
    rejects(lake.dump(), "coverage_min");
    delta["landform"]["guaranteed_min"] = 10;
    rejects(delta.dump(), "guaranteed_min");
}

TEST(feature_water_climate) {
    const auto path =
        std::filesystem::path(ASSET_ROOT) / "assets/data/features/regional";
    auto cap = FileIO::readJson(path / "ice_grave.json");
    auto sheet = FileIO::readJson(path / "ice_sheet.json");
    auto thin = FileIO::readJson(path / "sea_ice.json");
    cap["landform"]["temperature_lt_c"] = -20;
    cap["landform"]["snow_m"] = 8;
    sheet["landform"]["depth_m"] = 12;
    thin["landform"]["depth_m"] = 2;
    for (auto& rule : sheet["placement"]) rule["when"]["all"][1]["lt"] = -12;
    auto catalog = features::compile({features::parse("sheet", sheet.dump()),
                                      features::parse("thin", thin.dump()),
                                      features::parse("cap", cap.dump())});
    for (auto shape : {WorldShape::Torus, WorldShape::SphereOctahedral}) {
        World world{};
        world.width = world.height = 8;
        world.setShape(shape);
        world.generatorVersion = WorldMeta::GeneratorVersion;
        world.featureContext = features::bindContext(catalog, shape, 0);
        world.regions.resize(64);
        for (auto& r : world.regions) {
            r.land = LandType::WATER;
            r.temperature_c = -13;
        }
        CHECK(!features::polarCap(world).selects(world, 0, 0, -20));
        CHECK(features::polarCap(world).selects(
            world, 0, 0, std::nextafter(-20.f, -INFINITY)));
        CHECK(features::polarCap(world).selects(world, 4, 4, -21) ==
              world.isSphere());
        world.regions[0].temperature_c = -12;
        world.regions[1].temperature_c = -5;
        features::publishRegional(world, features::Stage::Regional, {},
                                  std::vector<bool>(64, true));
        CHECK(world.regions[0].hasOperation(TerrainOp::ThinIce));
        CHECK(!world.regions[0].hasOperation(TerrainOp::Sheet));
        CHECK(!world.regions[1].hasOperation(TerrainOp::ThinIce));
        CHECK(world.regions[2].hasOperation(TerrainOp::ThinIce));
        CHECK(world.regions[2].hasOperation(TerrainOp::Sheet));
        world.regions[0].addOperation(TerrainOp::PolarCap);
        snow::polar::Baselines snow(world);
        EQUAL(snow.stock(64, 64, 0), 8., "custom stock");
        surface_ice::Regional ice(world);
        ice.update(0);
        const auto halo = TerrainNeighborhood::baseCapture(world, {2, 0});
        const TerrainSampler terrain(halo);
        EQUAL(terrain.featureIceDepth(320, 64), 12, "custom sheet");
        const auto sheetIce = terrain.featureIce(320, 64);
        EQUAL(sheetIce.depth, 12, "custom sheet pair");
        CHECK(sheetIce.sheet);
        if (!world.isSphere()) {
            const auto thinIce = terrain.featureIce(64, 64);
            EQUAL(thinIce.depth, 2, "custom thin pair");
            CHECK(!thinIce.sheet);
        }
        EQUAL(ice.featureDepthAt(320, 64), 12, "weather sheet");
        ice.update(10);
        EQUAL(ice.featureDepthAt(320, 64), 12,
              "permanent after seasonal update");
        for (auto [cover, depth] :
             {std::pair{0, 0}, std::pair{1, 2}, std::pair{16, 12}}) {
            EQUAL(featureIceDepthAt(
                      0, 0, 1024, 1024, 0, [&](int, int) { return cover; },
                      world.featureContext.get()),
                  depth, "physical depth");
        }
    }
    cap["landform"]["snow_m"] = 17;
    rejects(cap.dump(), "snow_m");
}

TEST(feature_polar_profile) {
    auto doc = FileIO::readJson(std::filesystem::path(ASSET_ROOT) /
                                "assets/data/features/regional/ice_grave.json");
    doc["id"] = "mod:high_latitudes";
    auto& profile = doc["landform"];
    profile["min_torus_rows"] = 2;
    profile["min_sphere_width"] = 6;
    profile["fade_regions"] = .5;
    profile["cooling_fraction"] = .25;
    profile["suppress_vegetation"] = false;
    profile["freeze_to_bed"] = false;
    auto catalog = features::compile({features::parse("cap", doc.dump())});
    for (auto shape : {WorldShape::Torus, WorldShape::SphereOctahedral}) {
        World world{};
        world.genSettings = WorldGenSettings::fromSeed(90);
        world.width = world.height = 16;
        world.setShape(shape);
        world.generatorVersion = WorldMeta::GeneratorVersion;
        world.min_temp_c = -40;
        world.regions.resize(256);
        world.featureContext = features::bindContext(
            catalog, shape, world.genSettings.feature_seed);
        const auto& cap = features::polarCap(world);
        CHECK(cap.selects(world, 0, 1, -20));
        CHECK(cap.selects(world, 0, 2, -20) == world.isSphere());
        CHECK(!cap.selects(world, 0, 3, -20));
        auto& r = world.regions[0];
        r.addOperation(TerrainOp::PolarCap);
        CHECK(r.hasFeature(features::Reference("mod:high_latitudes"),
                           world.featureContext.get()));
        CHECK(!r.hasFeature(features::Reference("base:ice_grave"),
                            world.featureContext.get()));
        const auto halo = TerrainNeighborhood::baseCapture(world, {0, 0});
        EQUAL(features::polarWeight(world, 160, 64), .5f,
              "half strength in shortened fade");
        EQUAL(halo.polarWeight(160, 64), .5f, "captured fade");
        EQUAL(halo.polarWeight(192, 64), 0.f, "outside fade");
        EQUAL(halo.vegetationSuppression(64, 64), 0.f, "vegetation retained");
        EQUAL(features::polarFreezeWeight(world, 64, 64), 0.f,
              "no bed freezing");
        const float ordinary =
            world_climate::at(world, 64, 64, 0, {}, false).temperatureC;
        EQUAL(world_climate::at(world, 64, 64, 0).temperatureC,
              ordinary + (-40.f - ordinary) * .25f, "partial cooling");
        feature_codec::Table table;
        table.intern(r.features);
        auto snapshot = feature_codec::snapshot(world);
        auto membership = feature_codec::memberships(world, table);
        auto restored =
            feature_codec::restore(world, snapshot, membership, nullptr);
        r.features = restored.sets.front();
        EQUAL(features::polarWeight(world, 160, 64), .5f, "saved fade");
        CHECK(!features::polarCap(world).freeze_to_bed);
        world.featureContext =
            features::bindContext(features::compile({}), shape, 0);
        EQUAL(features::polarWeight(world, 64, 64), 0.f,
              "missing operation is inactive");
    }
    // Compare both settings on the same deep-water column.
    test::Assets assets;
    World sea{};
    sea.width = sea.height = 1;
    sea.generatorVersion = WorldWrap::ZWrapGeneratorVersion;
    sea.genSettings = WorldGenSettings::fromSeed(77);
    sea.regions.push_back(test::regionAt(40));
    sea.regions.front().coord = {0, 0};
    sea.regions.front().land = LandType::DEEP_WATER;
    sea.regions.front().addOperation(TerrainOp::PolarCap);
    for (bool freeze : {true, false}) {
        profile["freeze_to_bed"] = freeze;
        sea.featureContext = features::bindContext(
            features::compile({features::parse("cap", doc.dump())}),
            WorldShape::Torus, sea.genSettings.feature_seed);
        const auto terrain = TerrainNeighborhood::capture(sea, {0, 0}, assets);
        const auto columns = TerrainSampler(terrain).columns(0, 0);
        for (const auto& column : columns.columns) {
            CHECK(column.generatedWet);
            const int depth = column.water.topTile() - column.surface_y;
            EQUAL(int(column.iceDepth), freeze ? depth : 0, "polar ice");
            EQUAL(int(column.snowDepth), freeze ? 16 : 0, "polar snow");
        }
    }
    for (auto [field, value] :
         std::initializer_list<std::pair<const char*, Json>>{
             {"min_torus_rows", 0},
             {"min_sphere_width", 513},
             {"fade_regions", 1.1},
             {"cooling_fraction", -.1},
             {"suppress_vegetation", 1},
             {"freeze_to_bed", "yes"}}) {
        auto invalid = doc;
        invalid["landform"][field] = value;
        rejects(invalid.dump(), field);
    }
}

TEST(feature_water_composite) {
    const auto root = std::filesystem::path(ASSET_ROOT);
    auto read = [&](std::string name) {
        return features::parse(name, FileIO::readJson(root / name).dump());
    };
    auto catalog =
        features::compile({read("assets/data/features/landforms/crater.json"),
                           read("tests/fixtures/features/terraced_basin.json"),
                           read("tests/fixtures/features/impact.json")});
    for (auto shape : {WorldShape::Torus, WorldShape::SphereOctahedral}) {
        World world{};
        world.genSettings = WorldGenSettings::fromSeed(7);
        world.width = world.height = world.genSettings.width =
            world.genSettings.height = 4;
        world.setShape(shape);
        world.generatorVersion = WorldMeta::GeneratorVersion;
        world.featureContext = features::bindContext(
            catalog, shape, world.genSettings.feature_seed);
        world.regions.resize(16);
        for (unsigned i = 0; i < 16; ++i) {
            auto& r = world.regions[i];
            r = test::regionAt(550);
            r.coord = {i % 4, i / 4};
            r.land = i == 0   ? LandType::PLAINS
                     : i == 1 ? LandType::HILLS
                              : LandType::MOUNTAINS;
        }
        features::publishRegional(world, features::Stage::Regional, {});
        auto verify = [](const World& w) {
            CHECK(w.regions[0].hasFeature(
                features::Reference("example:terraced_basin"),
                w.featureContext.get()));
            CHECK(w.regions[1].hasFeature(features::Reference("example:impact"),
                                          w.featureContext.get()));
            CHECK(!w.regions[1].hasOperation(TerrainOp::Bowl));
            auto data = TerrainNeighborhood::baseCapture(w, {0, 0});
            auto composite = landforms::localRelief(data, 64, 64, 550);
            auto clone = landforms::localRelief(data, 192, 64, 550);
            CHECK(composite > 532 && composite < 536);
            CHECK(clone > 539 && clone < 541);
            EQUAL(landforms::localRelief(data, 128, 64, 550), 550.,
                  "clear boundary");
            EQUAL(landforms::localRelief(data, 320, 64, 550), 550.,
                  "unselected");
            const TerrainSampler terrain(data);
            auto y = terrain.surface(64, 64);
            EQUAL(y, composite, "composed centre");
            return y;
        };
        auto before = verify(world);
        auto bytes = world_map_codec::encode(world);
        auto loaded = world_map_codec::decode(bytes);
        EQUAL(verify(loaded), before, "reloaded composite");
        CHECK(world_map_codec::encode(loaded) == bytes);
    }
    auto doc = FileIO::readJson(root / "tests/fixtures/features/impact.json");
    doc["landform"]["layers"][0]["radius_m"] = 57;
    rejects(doc.dump(), "radius_m");
}
