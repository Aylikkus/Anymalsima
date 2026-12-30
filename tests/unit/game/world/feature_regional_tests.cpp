#include <algorithm>
#include <cmath>
#include <vector>

#include "generation/noise_3d.hpp"
#include "selector_fixture.hpp"
#include "test.hpp"
#include "world/generation/features/regional.hpp"
#include "world/generation/soil_generator.hpp"

namespace {
Json definition() {
    return Json::parse(R"({
      "schema_version":1,"id":"test:source",
      "noise_fields":[
        {"id":"test:periodic","sampler":"tileable_fbm","scale_regions":320,
         "seed_offset":{"x":13.37,"z":7.91},"seed_salt":777},
        {"id":"test:globe","sampler":"sphere_fbm","frequency":11.5,
         "seed_salt":999},
        {"id":"test:periodic_value","sampler":"tileable_value",
         "scale_regions":17,"seed_offset":{"x":-2.5,"z":4.25},
         "seed_salt":305419896},
        {"id":"test:globe_value","sampler":"sphere_value","frequency":23.25,
         "seed_salt":305419896}
      ],
      "placement":[
        {"topology":"torus","stage":"regional","strategy":"per_region",
         "when":{"all":[{"field":"humidity","lt":0.3}]},
         "noise":{"id":"test:periodic","precision":"float","gt":0.35}},
        {"topology":"sphere","stage":"regional","strategy":"per_region",
         "when":{"all":[{"field":"ocean","eq":false}]},
         "noise":{"id":"test:globe","precision":"double","gt":0.35}}
      ]
    })");
}

features::Definition parse(const Json& doc) {
    return features::parse("field.json", doc.dump());
}

void reject(const Json& doc, std::string reason) {
    try {
        features::compile({parse(doc)});
    } catch (const std::runtime_error& e) {
        std::string message = e.what();
        CHECK(message.starts_with("field.json [test:source] $."));
        CHECK(message.find(reason) != std::string::npos);
        return;
    }
    throw std::runtime_error("accepted invalid definition " + doc.dump());
}
}  // namespace

TEST(feature_noise_samples) {
    auto source = definition();
    auto other = source;
    other.erase("noise_fields");
    other["id"] = "mod:reader";
    other["placement"][1]["noise"] = {
        {"id", "test:globe"}, {"precision", "float"}, {"gt", .6}, {"lt", .7}};
    for (auto catalog : {features::compile({parse(source), parse(other)}),
                         features::compile({parse(other), parse(source)})}) {
        for (auto shape : {WorldShape::Torus, WorldShape::SphereOctahedral}) {
            World world{};
            world.genSettings = WorldGenSettings::fromSeed(20261212);
            world.width = 64;
            world.height = 48;
            world.setShape(shape);
            const int seed = world.genSettings.feature_seed;
            CHECK(seed < 0);
            world.featureContext = features::bindContext(catalog, shape, seed);
            auto rules = world.featureContext->regionalRules();
            const auto& shared = rules[0].noise.value();
            CHECK(shared.field == rules[1].noise->field);
            CHECK(rules[1].noise->range.above ==
                  (world.isSphere() ? .35 : double(.35f)));
            if (world.isSphere()) {
                CHECK(shared.range.above == double(.6f));
                CHECK(!shared.range.contains(.6f));
                CHECK(shared.range.contains(std::nextafter(double(.6f), 1.)));
                CHECK(!shared.range.contains(.7f));
            }
            features::RegionalNoise noise(world);
            const uint32_t torusSeed = uint32_t(seed) ^ 777u;
            PerlinNoise perlin(torusSeed);
            auto surface = SurfaceField::fromWorld(world);
            for (int x : {0, 31, 63})
                for (int z : {0, 17, world.height - 1}) {
                    double expected;
                    double expectedValue;
                    if (world.isSphere()) {
                        constexpr double side = WorldWrap::RegionSize;
                        auto direction = sphere_octahedral::directionFromAtlas(
                            (x + .5) * side, (z + .5) * side, int(64 * side));
                        expected = surface.sphereValue(direction, 11.5,
                                                       uint32_t(seed) ^ 999u);
                        expectedValue =
                            generation::Noise3D(uint32_t(seed) ^ 305419896u)
                                .value(direction.x * 23.25, direction.y * 23.25,
                                       direction.z * 23.25);
                    } else {
                        const auto signedSeed = int32_t(torusSeed);
                        const float sx = x + signedSeed * 13.37f,
                                    sz = z + signedSeed * 7.91f;
                        expected = perlin.fbmTileable(sx / 320.f, sz / 320.f,
                                                      64 / 320.f, 48 / 320.f);
                        const uint32_t valueSeed = uint32_t(seed) ^ 305419896u;
                        const auto signedValue = int32_t(valueSeed);
                        const float vx = x + signedValue * -2.5f,
                                    vz = z + signedValue * 4.25f;
                        expectedValue =
                            SoilGenerator::field(vx, vz, 17, valueSeed, 64, 48);
                    }
                    EQUAL(noise.sample(shared.field, x, z), expected,
                          "native field");
                    EQUAL(noise.sample(rules[1].noise->field, x, z), expected,
                          "shared field");
                    EQUAL(noise.sample(world.isSphere() ? 3 : 2, x, z),
                          expectedValue, "value field");
                }
        }
    }
}

TEST(feature_noise_errors) {
    auto doc = definition();
    doc["noise_fields"][0]["scale_regions"] = 0;
    reject(doc, "scale_regions");
    doc = definition();
    doc["noise_fields"][1]["frequency"] = 1e100;
    reject(doc, "frequency");
    doc = definition();
    doc["noise_fields"][1]["id"] = "test:periodic";
    reject(doc, "duplicate noise field");
    doc = definition();
    doc["noise_fields"][2]["scale_regions"] = 1.5;
    reject(doc, "scale_regions");
    doc = definition();
    doc["noise_fields"][2]["scale_regions"] = 0;
    reject(doc, "scale_regions");
    doc = definition();
    doc["noise_fields"][3]["frequency"] = 0;
    reject(doc, "frequency");
    doc = definition();
    doc["noise_fields"][2]["seed_salt"] = -1;
    reject(doc, ".seed_salt");
    doc = definition();
    doc["noise_fields"][3]["seed_salt"] = 4294967296u;
    reject(doc, ".seed_salt");
    doc = definition();
    doc["noise_fields"][2]["sampler"] = "tileable_wave";
    reject(doc, "unsupported sampler");
    doc = definition();
    auto& condition = doc["placement"][0]["noise"];
    condition["precision"] = "double";
    reject(doc, "precision");
    condition["precision"] = "float";
    condition["lt"] = .350000001;
    reject(doc, "empty noise interval");
    condition.erase("lt");
    condition["id"] = "test:globe";
    reject(doc, "incompatible sampler topology");
    condition["id"] = "test:globe_value";
    reject(doc, "incompatible sampler topology");
    condition["id"] = "test:missing";
    reject(doc, "placement[0].noise.id: unknown noise field");
}

TEST(feature_regional_evaluation) {
    auto source = definition();
    auto& first = source["placement"][0];
    first.erase("noise");
    first["when"]["all"] =
        Json::parse(R"([{"field":"temperature_c","gte":18}])");
    first["set_vegetation"] = "none";
    auto reader = source;
    reader.erase("noise_fields");
    reader["id"] = "test:reader";
    auto& second = reader["placement"][0];
    second.erase("set_vegetation");
    second["priority"] = 1;
    second["excludes_feature"] = "test:source";
    second["when"]["all"] =
        Json::parse(R"([{"field":"vegetation","eq":"forest"},
    {"field":"humidity","gt":0.7}])");
    auto follower = reader;
    follower["id"] = "test:follower";
    auto& last = follower["placement"][0];
    last.erase("excludes_feature");
    last["requires_feature"] = "test:source";
    last["when"]["all"][0]["eq"] = "none";
    World world{};
    world.width = world.height = 64;
    world.setShape(WorldShape::Torus);
    world.featureContext = features::bindContext(
        features::compile({parse(reader), parse(source), parse(follower)}),
        world.shape, 17);
    features::RegionalEvaluator evaluator(world);
    Region region{};
    region.temperature_c = 18.f;
    region.humidity = .8f;
    region.vegetation = VegetationType::FOREST;
    CHECK(evaluator.evaluate(region, false) == VegetationType::NONE);
    CHECK(evaluator.contains(2) && evaluator.contains(0) &&
          !evaluator.contains(1));
    region.temperature_c = std::nextafter(18.f, 0.f);
    CHECK(evaluator.evaluate(region, false) == VegetationType::FOREST);
    CHECK(!evaluator.contains(2) && !evaluator.contains(0) &&
          evaluator.contains(1));
    region.humidity = .7f;
    evaluator.evaluate(region, false);
    CHECK(!evaluator.contains(1));
}

TEST(feature_regional_errors) {
    auto source = definition();
    auto& p = source["placement"][0];
    p["excludes_feature"] = "missing:key";
    reject(source, "excludes_feature: unknown feature");
    p["requires_feature"] = "other:key";
    reject(source, "only one membership read");
    p.erase("requires_feature");
    p.erase("excludes_feature");
    p["set_vegetation"] = "trees";
    reject(source, "unknown vegetation");
    p["set_vegetation"] = true;
    reject(source, "expected string");
    p.erase("set_vegetation");
    auto& list = p["when"]["all"];
    list.push_back({{"field", "humidity"}, {"gt", .3}});
    reject(source, "empty humidity");
    list[1]["gt"] = 1;
    reject(source, "humidity limit");
    list[1] = {{"field", "vegetation"}, {"eq", "trees"}};
    reject(source, "unknown vegetation");
    list = Json::parse(R"([{"field":"temperature_c","lt":18},
        {"field":"temperature_c","gte":18}])");
    reject(source, "empty temperature");
}

namespace {
Json denseDefinition() {
    return Json::parse(R"({
      "schema_version":1,"id":"test:dense",
      "placement":[{
        "topology":"torus","stage":"regional","strategy":"per_region",
        "when":{"all":[{"field":"land","in":["plains"]}]}
      }]
    })");
}

Json rareDefinition(double limit, uint32_t salt = 71) {
    Json doc = Json::parse(R"({
      "schema_version":1,"id":"test:burn",
      "placement":[{
        "topology":"torus","stage":"rare_vegetation","strategy":"per_region",
        "when":{"all":[
          {"field":"vegetation","in":["grass","shrub","forest","rainforest"]}
        ]},
        "roll":{"distribution":"uniform","salt":71,"lt":0.005},
        "clears_features":["test:dense"]
      }]
    })");
    doc["placement"][0]["roll"]["lt"] = limit;
    doc["placement"][0]["roll"]["salt"] = salt;
    return doc;
}

World torusContext(std::shared_ptr<const features::Catalog> catalog) {
    World world{};
    world.width = world.height = 64;
    world.setShape(WorldShape::Torus);
    world.featureContext =
        features::bindContext(std::move(catalog), world.shape, 17);
    return world;
}
}  // namespace

TEST(feature_stage_rolls) {
    const uint32_t salt = 71;
    const double roll = SoilGenerator::unit(2, 3, 17u ^ salt);
    auto dense = denseDefinition();
    Region region{};
    region.coord = {2, 3};
    region.land = LandType::PLAINS;
    region.vegetation = VegetationType::GRASS;

    // Strict lt: the exact hash value does not match; the next representable
    // probability above it does. Both registration orders compile identically.
    for (auto docs : {std::vector{dense, rareDefinition(roll, salt)},
                      std::vector{rareDefinition(roll, salt), dense}}) {
        auto parsed = std::vector<features::Definition>{};
        for (const auto& doc : docs) parsed.push_back(parse(doc));
        auto world = torusContext(features::compile(parsed));
        features::RegionalEvaluator evaluator(world);
        auto copy = region;
        CHECK(evaluator.evaluate(copy, false) == VegetationType::GRASS);
        CHECK(evaluator.contains(0) == false);  // test:burn
        CHECK(evaluator.contains(1));           // test:dense
    }

    auto world = torusContext(features::compile(
        {parse(dense), parse(rareDefinition(std::nextafter(roll, 1.), salt))}));
    features::RegionalEvaluator evaluator(world);
    auto regional = region;
    evaluator.evaluate(regional, false, features::Stage::Regional);
    CHECK(evaluator.contains(1));
    CHECK(!evaluator.contains(0));
    auto full = region;
    CHECK(evaluator.evaluate(full, false) == VegetationType::GRASS);
    CHECK(evaluator.contains(0));
    CHECK(!evaluator.contains(1));

    // The hash uses the declared coordinate and salt.
    Region shifted{};
    shifted.coord = {3, 2};
    shifted.land = LandType::PLAINS;
    shifted.vegetation = VegetationType::GRASS;
    const double otherRoll = SoilGenerator::unit(3, 2, 17u ^ salt);
    auto otherWorld = torusContext(features::compile(
        {parse(dense),
         parse(rareDefinition(std::nextafter(otherRoll, 1.), salt))}));
    features::RegionalEvaluator otherEvaluator(otherWorld);
    otherEvaluator.evaluate(shifted, false);
    CHECK(otherEvaluator.contains(0));

    // Empty vegetation fails the predicate even with a certain roll.
    auto certain = torusContext(
        features::compile({parse(dense), parse(rareDefinition(1))}));
    features::RegionalEvaluator certainEvaluator(certain);
    auto barren = region;
    barren.vegetation = VegetationType::NONE;
    certainEvaluator.evaluate(barren, false);
    CHECK(!certainEvaluator.contains(0));
    CHECK(certainEvaluator.contains(1));
}

TEST(feature_effect_writes) {
    Json first = denseDefinition();
    first["id"] = "test:writes_vegetation";
    auto& firstRule = first["placement"][0];
    firstRule["priority"] = 0;
    firstRule["set_vegetation"] = "shrub";
    Json second = denseDefinition();
    second["id"] = "test:reads_vegetation";
    auto& secondRule = second["placement"][0];
    secondRule["priority"] = 1;
    secondRule["when"]["all"] =
        Json::parse(R"([{"field":"vegetation","eq":"shrub"}])");
    secondRule["set_vegetation"] = "forest";
    auto world = torusContext(features::compile({parse(second), parse(first)}));
    features::RegionalEvaluator evaluator(world);
    Region region{};
    region.land = LandType::PLAINS;
    region.vegetation = VegetationType::NONE;
    CHECK(evaluator.evaluate(region, false) == VegetationType::FOREST);
    CHECK(evaluator.contains(0) && evaluator.contains(1));

    Json alpha = denseDefinition();
    alpha["id"] = "test:alpha";
    Json beta = denseDefinition();
    beta["id"] = "test:beta";
    Json burn = denseDefinition();
    burn["id"] = "test:burn";
    auto& burnRule = burn["placement"][0];
    burnRule["stage"] = "rare_vegetation";
    burnRule["clears_features"] = Json::array({"test:alpha", "test:beta"});
    burnRule["set_vegetation"] = "none";
    auto cleared = torusContext(
        features::compile({parse(alpha), parse(burn), parse(beta)}));
    features::RegionalEvaluator clearing(cleared);
    auto region2 = region;
    region2.vegetation = VegetationType::FOREST;
    CHECK(clearing.evaluate(region2, false) == VegetationType::NONE);
    CHECK(clearing.contains(2));  // test:burn
    CHECK(!clearing.contains(0) && !clearing.contains(1));

    // A rule may read and clear the same earlier feature in one evaluation.
    burnRule["requires_feature"] = "test:alpha";
    auto consumed = torusContext(
        features::compile({parse(alpha), parse(burn), parse(beta)}));
    features::RegionalEvaluator consumer(consumed);
    consumer.evaluate(region2, false);
    CHECK(consumer.contains(2));
    CHECK(!consumer.contains(0) && !consumer.contains(1));
    region2.land = LandType::HILLS;
    consumer.evaluate(region2, false);
    CHECK(!consumer.contains(2));
    CHECK(!consumer.contains(0) && !consumer.contains(1));
}

TEST(feature_stage_errors) {
    auto dense = denseDefinition();
    auto rare = rareDefinition(0.005);
    auto rejectsCompile = [&](Json doc, std::string reason) {
        try {
            features::compile({parse(dense), parse(doc)});
        } catch (const std::runtime_error& e) {
            CHECK(std::string(e.what()).find(reason) != std::string::npos);
            return;
        }
        throw std::runtime_error("accepted invalid stage definition " +
                                 doc.dump());
    };
    auto doc = rare;
    doc["placement"][0]["topology"] = "sphere";
    rejectsCompile(doc, "rare_vegetation is torus only");
    doc = rare;
    doc["placement"][0]["stage"] = "hydrology";
    rejectsCompile(doc, "expected regional or rare_vegetation");
    doc = rare;
    doc["placement"][0]["roll"]["distribution"] = "normal";
    rejectsCompile(doc, "unsupported roll distribution");
    doc = rare;
    doc["placement"][0]["roll"]["lt"] = 0;
    rejectsCompile(doc, "probability must be in (0, 1]");
    doc = rare;
    doc["placement"][0]["roll"]["lt"] = 1.5;
    rejectsCompile(doc, "probability must be in (0, 1]");
    doc = rare;
    doc["placement"][0]["roll"]["salt"] = -1;
    rejectsCompile(doc, "integer out of range");
    doc = rare;
    doc["placement"][0]["roll"]["salt"] = 4294967296u;
    rejectsCompile(doc, "integer out of range");
    doc = rare;
    doc["placement"][0]["roll"].erase("salt");
    rejectsCompile(doc, ".roll.salt: required");
    doc = rare;
    doc["placement"][0]["clears_features"] =
        Json::array({"test:dense", "test:dense"});
    rejectsCompile(doc, "duplicate feature clear");
    doc = rare;
    doc["placement"][0]["clears_features"] = Json::array();
    rejectsCompile(doc, "expected array");
    doc = rare;
    doc["placement"][0]["clears_features"] = Json::array();
    for (int i = 0; i < 9; ++i)
        doc["placement"][0]["clears_features"].push_back("test:dense");
    rejectsCompile(doc, "expected array");
    doc = rare;
    doc["placement"][0]["clears_features"] = Json::array({"missing:key"});
    rejectsCompile(doc, "clears_features[0]: unknown feature missing:key");
    doc = rare;
    doc["placement"][0]["clears_features"] = Json::array({"test:burn"});
    rejectsCompile(doc, "cannot clear itself");
    // A clear target in the same stage is ambiguous and must fail.
    auto sameStage = dense;
    sameStage["placement"][0]["stage"] = "rare_vegetation";
    try {
        features::compile({parse(sameStage), parse(rare)});
        throw std::runtime_error("same-stage clear unexpectedly compiled");
    } catch (const std::runtime_error& e) {
        CHECK(std::string(e.what()).find("earlier stage") != std::string::npos);
    }
    // A different rule in the clearing stage may not read the cleared
    // feature because its result would depend on same-stage order.
    auto reader = rare;
    reader["id"] = "test:reader";
    reader["placement"][0]["requires_feature"] = "test:dense";
    try {
        features::compile({parse(dense), parse(rare), parse(reader)});
        throw std::runtime_error("same-stage clear read unexpectedly compiled");
    } catch (const std::runtime_error& e) {
        CHECK(std::string(e.what()).find(
                  "reads feature cleared in the same stage: test:dense") !=
              std::string::npos);
    }
    // A clear target without a writer on this topology is also rejected.
    auto sphereOnly = dense;
    sphereOnly["placement"][0]["topology"] = "sphere";
    try {
        features::compile({parse(sphereOnly), parse(rare)});
        throw std::runtime_error(
            "missing topology writer unexpectedly compiled");
    } catch (const std::runtime_error& e) {
        CHECK(std::string(e.what()).find(
                  "no writer on this topology for test:dense") !=
              std::string::npos);
    }
}

TEST(feature_stage_conflicts) {
    auto writer = denseDefinition();
    writer["id"] = "test:writer";
    writer["placement"][0]["priority"] = 1;
    writer["placement"][0]["set_vegetation"] = "forest";
    auto reader = denseDefinition();
    reader["id"] = "test:reader";
    reader["placement"][0]["priority"] = 0;
    reader["placement"][0]["when"]["all"] =
        Json::parse(R"([{"field":"vegetation","eq":"forest"}])");
    for (auto docs :
         {std::vector{reader, writer}, std::vector{writer, reader}}) {
        try {
            features::compile({parse(docs[0]), parse(docs[1])});
            throw std::runtime_error("vegetation forward read compiled");
        } catch (const std::runtime_error& e) {
            const std::string message = e.what();
            CHECK(message.starts_with(
                "field.json [test:reader] $.placement[0].when: "));
            CHECK(
                message.find("vegetation read before write in the same stage: "
                             "test:writer") != std::string::npos);
        }
    }
    // Priority then lexical ID decides execution order. A reader whose ID
    // sorts first still cannot observe the later write.
    writer["placement"][0]["priority"] = 0;
    writer["id"] = "test:zeta";
    reader["id"] = "test:alpha";
    try {
        features::compile({parse(reader), parse(writer)});
        throw std::runtime_error("lexical vegetation forward read compiled");
    } catch (const std::runtime_error& e) {
        CHECK(std::string(e.what()).find(
                  "vegetation read before write in the same stage: "
                  "test:zeta") != std::string::npos);
    }
    // A write in a later stage or on the other topology does not conflict.
    writer["placement"][0]["stage"] = "rare_vegetation";
    features::compile({parse(reader), parse(writer)});
    writer["placement"][0]["stage"] = "regional";
    writer["placement"][0]["topology"] = "sphere";
    auto torusReader = reader;
    torusReader["id"] = "test:sphere_reader";
    features::compile({parse(reader), parse(torusReader), parse(writer)});
    // A rule may read and update vegetation in one evaluation.
    auto combined = denseDefinition();
    combined["placement"][0]["when"]["all"] =
        Json::parse(R"([{"field":"vegetation","eq":"none"}])");
    combined["placement"][0]["set_vegetation"] = "grass";
    auto world = torusContext(features::compile({parse(combined)}));
    features::RegionalEvaluator evaluator(world);
    Region region{};
    region.land = LandType::PLAINS;
    region.vegetation = VegetationType::NONE;
    CHECK(evaluator.evaluate(region, false) == VegetationType::GRASS);
    CHECK(evaluator.contains(0));
}

TEST(feature_vegetation_membership_errors) {
    auto source = definition();
    auto& p = source["placement"][0];
    p["when"]["all"] =
        Json::parse(R"([{"field":"vegetation","in":["grass","grass"]}])");
    reject(source, "duplicate vegetation");
    p["when"]["all"] = Json::parse(R"([{"field":"vegetation","in":[]}])");
    reject(source, "expected array");
    p["when"]["all"] =
        Json::parse(R"([{"field":"vegetation","in":["grass"],"eq":"grass"}])");
    reject(source, "expected one of eq or in");
    p["when"]["all"] =
        Json::parse(R"([{"field":"vegetation","in":["trees"]}])");
    reject(source, "unknown vegetation");
}

namespace {
Json tagged(const char* id, std::vector<std::string> tags) {
    Json doc = Json::parse(R"({
      "schema_version":1,"id":"test:alpha",
      "placement":[{
        "topology":"torus","stage":"regional","strategy":"per_region",
        "when":{"all":[{"field":"land","in":["plains"]}]}
      }]
    })");
    doc["id"] = id;
    doc["tags"] = tags;
    return doc;
}
}  // namespace

TEST(feature_tags) {
    auto alpha = tagged("test:alpha", {"land", "cold"});
    auto beta = tagged("test:beta", {"water"});
    auto gamma = tagged("test:gamma", {"cold", "vegetation"});
    auto catalog = features::compile({parse(beta), parse(gamma), parse(alpha)});
    EQUAL(catalog->tagKeys.size(), 4u, "unique sorted tags");
    EQUAL(catalog->tagKeys.at(0), "cold", "sorted tag key");
    EQUAL(catalog->tagKeys.at(1), "land", "sorted tag key");
    EQUAL(catalog->tagKeys.at(2), "vegetation", "sorted tag key");
    EQUAL(catalog->tagKeys.at(3), "water", "sorted tag key");
    auto cold = catalog->findTag("cold");
    auto land = catalog->findTag("land");
    auto water = catalog->findTag("water");
    CHECK(cold && land && water);
    CHECK(!catalog->findTag("missing"));
    CHECK(catalog->hasTag(0, *cold));
    CHECK(catalog->hasTag(2, *cold));
    CHECK(!catalog->hasTag(1, *cold));
    CHECK(catalog->hasTag(0, *land));
    CHECK(catalog->hasTag(1, *water));
    CHECK(!catalog->hasTag(99, *cold));
    auto features = catalog->taggedFeatures(*cold);
    EQUAL(features.size(), 2u, "two cold features");
    EQUAL(features[0], 0, "alpha");
    EQUAL(features[1], 2, "gamma");
    EQUAL(catalog->taggedFeatures(99).size(), 0u, "invalid tag");
}

TEST(feature_tag_errors) {
    auto source = tagged("test:source", {"ok"});
    auto rejectsTag = [&](Json doc, std::string reason) {
        try {
            features::compile({parse(doc)});
        } catch (const std::runtime_error& e) {
            CHECK(std::string(e.what()).find(reason) != std::string::npos);
            return;
        }
        throw std::runtime_error("accepted invalid tags " + doc.dump());
    };
    auto doc = source;
    doc["tags"] = Json::array({"Upper"});
    rejectsTag(doc, "lowercase tag");
    doc["tags"] = Json::array({"a:b"});
    rejectsTag(doc, "lowercase tag");
    doc["tags"] = Json::array({"1abc"});
    rejectsTag(doc, "lowercase tag");
    doc["tags"] = Json::array({"012345678901234567890123456789012"});
    rejectsTag(doc, "lowercase tag");
    doc["tags"] = Json::array({"ok", "ok"});
    rejectsTag(doc, "duplicate tag");
    doc["tags"] = Json::array();
    rejectsTag(doc, "expected array");
    doc["tags"] = Json::array({1});
    rejectsTag(doc, "expected string");
    auto many = Json::array();
    for (int i = 0; i < 17; ++i) many.push_back("tag" + std::to_string(i));
    doc["tags"] = many;
    rejectsTag(doc, "expected array");
}

TEST(feature_set_capture) {
    features::Builder builder;
    features::Members members;
    for (int i = 0; i < 96; ++i)
        members.push_back(features::token("test:f" + std::to_string(i)));
    Region region{};
    region.features.overflow = builder.intern(members);
    std::ranges::reverse(members);
    CHECK(builder.intern(members) == region.features.overflow);
    region.addOperation(TerrainOp::SandyCoast | TerrainOp::Basin);
    region.removeOperation(TerrainOp::SandyCoast);
    CHECK(region.hasOperation(TerrainOp::SandyCoast | TerrainOp::Basin));
    CHECK(!region.hasOperation(TerrainOp::SandyCoast));
    for (int i = 0; i < 96; ++i)
        CHECK(builder.pool.contains(
            region.features,
            features::Reference("test:f" + std::to_string(i))));
    CHECK(!builder.pool.contains(region.features,
                                 features::Reference("test:absent")));
    CHECK(builder.pool.contains(region.features,
                                features::Reference(TerrainOp::Basin)));
    CHECK(sizeof(Region) <= 64);
}

TEST(feature_key_filters) {
    features::Builder builder;
    features::Members members{features::token("mod:shore")};
    Region r{};
    r.land_height_m = SEA_LEVEL_Y;
    r.features.overflow = builder.intern(members);
    features::Context context{test::selectorFixture(), WorldShape::Torus, 0,
                              std::move(builder.pool)};
    Json filter = {{"required_features", {"base:beach", "mod:shore"}},
                   {"forbidden_features", {"mod:absent", "base:lake"}}};
    auto soil = filter.get<SoilPlacement>();
    auto rock = filter.get<RockPlacement>();
    CHECK(!SoilGenerator::allowed(soil, r, false, &context));
    r.addOperation(TerrainOp::SandyCoast);
    CHECK(SoilGenerator::allowed(soil, r, false, &context));
    CHECK(!SoilGenerator::allowed(soil, r, false));
    CHECK(r.hasFeature(rock.required_features.at(1), &context));
    r.addOperation(TerrainOp::Basin);
    CHECK(!SoilGenerator::allowed(soil, r, false, &context));
}

TEST(feature_selector_tree) {
    auto source = denseDefinition();
    source["tags"] = {"wooded"};
    auto follower = denseDefinition();
    follower["id"] = "test:reader";
    auto& rule = follower["placement"][0];
    rule["priority"] = 1;
    rule["footprint"] = {{"halo_regions", 1}};
    rule["when"] = Json::parse(R"({"all":[
        {"field":"feature","eq":"test:dense"},
        {"field":"tag","eq":"wooded"},
        {"not":{"field":"biome","in":["polar","tundra"]}},
        {"any":[{"field":"height","gt":0.9},{"field":"elevation_m","gte":-4,"lt":2}]},
        {"field":"crust","eq":"continental"},
        {"field":"humidity","gte":0.3,"lte":0.7},
        {"field":"flow_strength","eq":0.5},
        {"field":"water_distance","gt":1,"lte":3},
        {"neighbor":{"dx":-1,"dz":0,"when":{"field":"flow","eq":"e"}}}
    ]})");
    for (auto shape : {WorldShape::Torus, WorldShape::SphereOctahedral}) {
        auto topology = shape == WorldShape::Torus ? "torus" : "sphere";
        rule["topology"] = topology;
        source["placement"][0]["topology"] = topology;
        auto world =
            torusContext(features::compile({parse(follower), parse(source)}));
        world.setShape(shape);
        world.featureContext =
            features::bindContext(world.featureContext->catalog, shape, 17);
        world.generatorVersion = 92;
        world.regions.resize(64 * 64);
        auto& edge = world.regions[world.isSphere() ? 63 * 64 : 63];
        edge.river.flow =
            world.isSphere() ? RiverFlowDirection::W : RiverFlowDirection::E;
        features::RegionalEvaluator evaluator(world);
        Region r{};
        r.land = LandType::PLAINS;
        r.biome = BiomeType::TEMPERATE;
        r.crust = CrustType::CONTINENTAL;
        r.land_height_sea_m = -4;
        r.humidity = .3f;
        r.river.strength = .5f;
        r.water_distance = 3;
        auto selected = [&] {
            evaluator.evaluate(r, false);
            return evaluator.contains(1);
        };
        CHECK(selected());
        r.humidity = .7f;
        CHECK(selected());
        r.humidity = std::nextafter(.7f, 1.f);
        CHECK(!selected());
        r.humidity = .5f;
        r.land_height_sea_m = 2;
        CHECK(!selected());
        r.height = 1.f;
        CHECK(selected());
        r.biome = BiomeType::POLAR;
        CHECK(!selected());
        r.biome = BiomeType::TROPICAL;
        r.land = LandType::HILLS;
        CHECK(!selected());
    }
    auto invalid = [&](std::string reason) {
        try {
            features::compile({parse(source), parse(follower)});
        } catch (const std::runtime_error& e) {
            CHECK(std::string(e.what()).find(reason) != std::string::npos);
            return;
        }
        throw std::runtime_error("accepted invalid selector");
    };
    rule["priority"] = -1;
    invalid("forward read");
    rule["priority"] = 1;
    rule["when"]["all"][1]["eq"] = "unknown";
    invalid("unknown tag");
    rule["footprint"]["halo_regions"] = 0;
    invalid("integer out of range");
    rule["when"] = {{"field", "elevation_m"}, {"lt", INT_MIN}};
    invalid("empty elevation_m");
    rule["when"] = {
        {"field", "temperature_c"}, {"gt", 1.0}, {"lte", 1.000000001}};
    invalid("empty temperature");
}

namespace {
Json spatialRule(const char* strategy) {
    auto rule = Json::parse(R"({
      "topology":"torus","stage":"regional",
      "when":{"all":[{"field":"land","in":["plains"]}]}
    })");
    rule["strategy"] = strategy;
    return rule;
}

Json spatialDoc(const char* id, Json rule) {
    return Json{{"schema_version", 1},
                {"id", id},
                {"placement", Json::array({std::move(rule)})}};
}

World spatialWorld(int width, int height, WorldShape shape,
                   std::shared_ptr<const features::Catalog> catalog,
                   uint32_t seed = 17) {
    World world{};
    world.width = width;
    world.height = height;
    world.setShape(shape);
    world.generatorVersion = 92;
    world.featureContext =
        features::bindContext(std::move(catalog), shape, seed);
    world.regions.resize(size_t(world.width) * size_t(world.height));
    for (int z = 0; z < world.height; ++z)
        for (int x = 0; x < world.width; ++x) {
            auto& region = world.regions[size_t(z) * world.width + x];
            region.coord = {uint32_t(x), uint32_t(z)};
            region.land = LandType::PLAINS;
        }
    return world;
}

size_t spatialIndex(const World& world, int x, int z) {
    return size_t(z) * size_t(world.width) + size_t(x);
}

bool spatialHas(const World& world, int x, int z, const char* key) {
    return world.regions.at(spatialIndex(world, x, z))
        .hasFeature(features::Reference(key), world.featureContext.get());
}

int spatialCount(const World& world, const char* key) {
    int count = 0;
    for (int z = 0; z < world.height; ++z)
        for (int x = 0; x < world.width; ++x)
            count += spatialHas(world, x, z, key);
    return count;
}

void spatialPublish(World& world) {
    features::publishRegional(world, features::Stage::Regional,
                              [] { return false; });
}

double spatialRoll(int x, int z, uint32_t salt, uint32_t seed = 17) {
    return SoilGenerator::unit(x, z, seed ^ salt);
}
}  // namespace

TEST(feature_spatial_cells) {
    {
        auto rule = spatialRule("cell");
        rule["cell_regions"] = 2;
        auto world = spatialWorld(5, 3, WorldShape::Torus,
                                  features::compile({parse(spatialDoc(
                                      "test:cell", std::move(rule)))}));
        spatialPublish(world);
        for (int z = 0; z < 3; ++z)
            for (int x = 0; x < 5; ++x) {
                const bool expected =
                    (x == 0 || x == 2 || x == 4) && (z == 0 || z == 2);
                EQUAL(spatialHas(world, x, z, "test:cell"), expected,
                      "clipped cell winner");
            }
    }
    {
        auto rule = spatialRule("cell");
        rule["cell_regions"] = 2;
        rule["roll"] = {{"distribution", "uniform"}, {"salt", 91}, {"lt", 1.}};
        auto world = spatialWorld(5, 3, WorldShape::Torus,
                                  features::compile({parse(spatialDoc(
                                      "test:cell", std::move(rule)))}));
        spatialPublish(world);
        std::vector<bool> expected(15, false);
        for (int z0 = 0; z0 < 3; z0 += 2)
            for (int x0 = 0; x0 < 5; x0 += 2) {
                size_t best = size_t(z0) * 5 + x0;
                double score = spatialRoll(x0, z0, 91);
                for (int z = z0; z < std::min(z0 + 2, 3); ++z)
                    for (int x = x0; x < std::min(x0 + 2, 5); ++x) {
                        const double value = spatialRoll(x, z, 91);
                        const size_t index = size_t(z) * 5 + x;
                        if (value < score || (value == score && index < best)) {
                            score = value;
                            best = index;
                        }
                    }
                expected[best] = true;
            }
        for (size_t i = 0; i < expected.size(); ++i)
            EQUAL(spatialHas(world, int(i % 5), int(i / 5), "test:cell"),
                  expected[i], "lowest roll per cell");
    }
    {
        auto rule = spatialRule("cell");
        rule["cell_regions"] = 64;
        auto catalog = features::compile(
            {parse(spatialDoc("test:cell", std::move(rule)))});
        const double score = spatialRoll(0, 0, 71);
        CHECK(score > 0. && score < 1.);
        for (bool pass : {false, true}) {
            auto doc = Json::parse(catalog->snapshot.front());
            doc["placement"][0]["when"] =
                Json::parse(R"({"all":[{"field":"land","in":["plains"]}]})");
            doc["placement"][0]["roll"] = {
                {"distribution", "uniform"},
                {"salt", 71},
                {"lt", pass ? std::nextafter(score, 1.) : score}};
            auto world = spatialWorld(2, 2, WorldShape::Torus,
                                      features::compile({parse(spatialDoc(
                                          "test:cell", doc["placement"][0]))}));
            for (int i = 0; i < 4; ++i)
                world.regions[i].land =
                    i == 0 ? LandType::PLAINS : LandType::WATER;
            spatialPublish(world);
            EQUAL(spatialCount(world, "test:cell"), pass ? 1 : 0,
                  "strict roll threshold");
            if (pass) CHECK(spatialHas(world, 0, 0, "test:cell"));
        }
    }
    {
        constexpr uint32_t salt = 73;
        double lowest = 2.;
        size_t best = 0;
        for (size_t i = 0; i < 15; ++i) {
            const double score = spatialRoll(int(i % 5), int(i / 5), salt);
            if (score < lowest) {
                lowest = score;
                best = i;
            }
        }
        CHECK(lowest > 0.);
        auto rule = spatialRule("cell");
        rule["cell_regions"] = 2;
        rule["fallback"] = "lowest_roll";
        rule["roll"] = {
            {"distribution", "uniform"}, {"salt", salt}, {"lt", lowest}};
        auto world = spatialWorld(
            5, 3, WorldShape::Torus,
            features::compile({parse(spatialDoc("test:cell", rule))}));
        spatialPublish(world);
        EQUAL(spatialCount(world, "test:cell"), 1, "one fallback site");
        CHECK(spatialHas(world, int(best % 5), int(best / 5), "test:cell"));

        rule.erase("fallback");
        auto strict = spatialWorld(5, 3, WorldShape::Torus,
                                   features::compile({parse(spatialDoc(
                                       "test:cell", std::move(rule)))}));
        spatialPublish(strict);
        EQUAL(spatialCount(strict, "test:cell"), 0, "no fallback");
    }
    {
        auto rule = spatialRule("site");
        rule["footprint"] = {{"radius_regions", 1}};
        rule["write"] = "owner";
        auto world = spatialWorld(6, 6, WorldShape::Torus,
                                  features::compile({parse(spatialDoc(
                                      "test:site", std::move(rule)))}));
        spatialPublish(world);
        EQUAL(spatialCount(world, "test:site"), 4, "site tiling");
        for (int z = 0; z < 6; ++z)
            for (int x = 0; x < 6; ++x) {
                const bool expected = (x == 0 || x == 3) && (z == 0 || z == 3);
                EQUAL(spatialHas(world, x, z, "test:site"), expected,
                      "site owners");
            }
    }
    {
        auto first = spatialRule("per_region");
        first["priority"] = 0;
        auto second = spatialRule("cell");
        second["priority"] = 1;
        second["cell_regions"] = 2;
        auto world = spatialWorld(
            5, 3, WorldShape::Torus,
            features::compile(
                {parse(spatialDoc("test:first", std::move(first))),
                 parse(spatialDoc("test:second", std::move(second)))}));
        auto before = world.featureContext;
        int calls = 0;
        features::publishRegional(world, features::Stage::Regional,
                                  [&] { return ++calls == 4; });
        EQUAL(calls, 4, "cancel check");
        CHECK(world.featureContext == before);
        EQUAL(spatialCount(world, "test:first"), 0, "no partial stage");
        EQUAL(spatialCount(world, "test:second"), 0, "cancelled spatial scan");
    }
}

TEST(feature_spatial_footprints) {
    for (bool disc : {false, true}) {
        auto rule = spatialRule("site");
        rule["when"] =
            Json::parse(R"({"all":[{"field":"temperature_c","gt":5}]})");
        rule["footprint"] = {{"radius_regions", 1}};
        if (disc) rule["shape"] = "disc";
        auto world = spatialWorld(7, 7, WorldShape::Torus,
                                  features::compile({parse(spatialDoc(
                                      "test:mark", std::move(rule)))}));
        world.regions[spatialIndex(world, 3, 3)].temperature_c = 10;
        spatialPublish(world);
        for (int dz = -1; dz <= 1; ++dz)
            for (int dx = -1; dx <= 1; ++dx) {
                const bool expected = !disc || dx * dx + dz * dz <= 1;
                EQUAL(spatialHas(world, 3 + dx, 3 + dz, "test:mark"), expected,
                      disc ? "disc footprint" : "square footprint");
            }
        EQUAL(spatialCount(world, "test:mark"), disc ? 5 : 9, "footprint size");
    }
    {
        auto rule = spatialRule("site");
        rule["when"] =
            Json::parse(R"({"all":[{"field":"temperature_c","gt":5}]})");
        rule["footprint"] = {{"radius_regions", 1}};
        auto world = spatialWorld(8, 8, WorldShape::Torus,
                                  features::compile({parse(spatialDoc(
                                      "test:mark", std::move(rule)))}));
        world.regions[spatialIndex(world, 0, 0)].temperature_c = 10;
        spatialPublish(world);
        EQUAL(spatialCount(world, "test:mark"), 9, "wrapped footprint");
        CHECK(spatialHas(world, 7, 7, "test:mark"));
        CHECK(spatialHas(world, 0, 7, "test:mark"));
        CHECK(spatialHas(world, 7, 0, "test:mark"));
    }
    {
        auto rule = spatialRule("site");
        rule["topology"] = "sphere";
        rule["when"] =
            Json::parse(R"({"all":[{"field":"temperature_c","gt":5}]})");
        rule["footprint"] = {{"radius_regions", 1}, {"halo_regions", 1}};
        rule["exclude_if"] = Json::parse(
            R"({"neighbor":{"dx":1,"dz":0,"when":{"field":"flow","eq":"e"}}})");
        auto catalog = features::compile(
            {parse(spatialDoc("test:spin", std::move(rule)))});
        auto make = [&] {
            auto world =
                spatialWorld(8, 8, WorldShape::SphereOctahedral, catalog);
            world.regions[spatialIndex(world, 0, 0)].temperature_c = 10;
            return world;
        };
        auto neighbor = make();
        neighbor.regions[spatialIndex(neighbor, 0, 0)].river.flow =
            RiverFlowDirection::E;
        spatialPublish(neighbor);
        EQUAL(spatialCount(neighbor, "test:spin"), 0,
              "rotated footprint neighbor");

        auto doc = Json::parse(catalog->snapshot.front());
        doc["placement"][0]["exclude_if"] =
            Json::parse(R"({"field":"flow","eq":"w"})");
        auto turned = features::compile(
            {parse(spatialDoc("test:spin", doc["placement"][0]))});
        auto flow = spatialWorld(8, 8, WorldShape::SphereOctahedral, turned);
        flow.regions[spatialIndex(flow, 0, 0)].temperature_c = 10;
        flow.regions[spatialIndex(flow, 0, 7)].river.flow =
            RiverFlowDirection::E;
        spatialPublish(flow);
        EQUAL(spatialCount(flow, "test:spin"), 0, "rotated footprint flow");

        auto clear = spatialWorld(8, 8, WorldShape::SphereOctahedral, turned);
        clear.regions[spatialIndex(clear, 0, 0)].temperature_c = 10;
        spatialPublish(clear);
        EQUAL(spatialCount(clear, "test:spin"), 9, "clear rotated footprint");
        CHECK(spatialHas(clear, 0, 7, "test:spin"));
    }
    for (const char* write : {"owner", "members"}) {
        auto rule = spatialRule("site");
        rule["footprint"] = {{"radius_regions", 1}};
        rule["write"] = write;
        auto world = spatialWorld(6, 6, WorldShape::Torus,
                                  features::compile({parse(spatialDoc(
                                      "test:site", std::move(rule)))}));
        spatialPublish(world);
        const bool members = std::string_view(write) == "members";
        EQUAL(spatialCount(world, "test:site"), members ? 36 : 4,
              "site write mode");
        for (int z = 0; z < 6; ++z)
            for (int x = 0; x < 6; ++x) {
                const bool owner = (x == 0 || x == 3) && (z == 0 || z == 3);
                EQUAL(spatialHas(world, x, z, "test:site"), members || owner,
                      "site footprint members");
            }
    }
    {
        auto first = spatialRule("site");
        first["priority"] = 0;
        auto second = spatialRule("site");
        second["priority"] = 1;
        second["footprint"] = {{"radius_regions", 1}};
        second["exclude_if"] =
            Json::parse(R"({"field":"feature","eq":"test:first"})");
        auto world = spatialWorld(
            7, 7, WorldShape::Torus,
            features::compile(
                {parse(spatialDoc("test:first", std::move(first))),
                 parse(spatialDoc("test:second", std::move(second)))}));
        spatialPublish(world);
        EQUAL(spatialCount(world, "test:first"), 49, "first fills");
        EQUAL(spatialCount(world, "test:second"), 0,
              "exclude_if earlier feature");
    }
    {
        auto burn = spatialRule("site");
        burn["priority"] = 0;
        burn["when"] =
            Json::parse(R"({"all":[{"field":"temperature_c","gt":5}]})");
        burn["remove_when"] =
            Json::parse(R"({"field":"feature","eq":"test:c"})");
        auto check = spatialRule("site");
        check["priority"] = 1;
        check["requires_feature"] = "test:b";
        auto world = spatialWorld(
            5, 5, WorldShape::Torus,
            features::compile({parse(spatialDoc("test:b", std::move(burn))),
                               parse(spatialDoc("test:c", std::move(check)))}));
        world.regions[spatialIndex(world, 1, 1)].temperature_c = 10;
        spatialPublish(world);
        EQUAL(spatialCount(world, "test:c"), 1, "reader sees before removal");
        CHECK(spatialHas(world, 1, 1, "test:c"));
        EQUAL(spatialCount(world, "test:b"), 0, "post-pass removal");
    }
    {
        auto rule = spatialRule("site");
        rule["remove_when"] =
            Json::parse(R"({"field":"temperature_c","gt":5})");
        auto world = spatialWorld(4, 3, WorldShape::Torus,
                                  features::compile({parse(spatialDoc(
                                      "test:cool", std::move(rule)))}));
        for (int z = 0; z < 3; ++z)
            for (int x = 0; x < 4; ++x)
                world.regions[spatialIndex(world, x, z)].temperature_c =
                    x >= 2 ? 10.f : 0.f;
        spatialPublish(world);
        for (int z = 0; z < 3; ++z)
            for (int x = 0; x < 4; ++x)
                EQUAL(spatialHas(world, x, z, "test:cool"), x < 2,
                      "field removal");
    }
}

TEST(feature_spatial_errors) {
    auto rejectsRule = [](Json doc, std::string reason) {
        try {
            features::compile({parse(doc)});
        } catch (const std::runtime_error& e) {
            CHECK(std::string(e.what()).find(reason) != std::string::npos);
            return;
        }
        throw std::runtime_error("accepted invalid spatial rule " + doc.dump());
    };
    rejectsRule(spatialDoc("test:bad", spatialRule("grid")),
                "expected per_region, cell or site");
    auto extra = [&](const char* key, Json value) {
        auto rule = spatialRule("per_region");
        rule[key] = std::move(value);
        rejectsRule(spatialDoc("test:bad", std::move(rule)),
                    "requires cell or site strategy");
    };
    extra("cell_regions", 2);
    extra("shape", "square");
    extra("write", "members");
    extra("fallback", "none");
    extra("exclude_if", Json::object());
    extra("remove_when", Json::object());
    rejectsRule(spatialDoc("test:bad", spatialRule("cell")),
                "cell_regions: required");
    {
        auto rule = spatialRule("site");
        rule["cell_regions"] = 2;
        rejectsRule(spatialDoc("test:bad", std::move(rule)),
                    "requires cell strategy");
    }
    for (int value : {0, 65}) {
        auto rule = spatialRule("cell");
        rule["cell_regions"] = value;
        rejectsRule(spatialDoc("test:bad", std::move(rule)),
                    "integer out of range");
    }
    for (Json value : {Json(1.5), Json("2")}) {
        auto rule = spatialRule("cell");
        rule["cell_regions"] = std::move(value);
        rejectsRule(spatialDoc("test:bad", std::move(rule)),
                    "expected in-range integer");
    }
    auto option = [&](const char* key, Json value, const char* reason) {
        auto rule = spatialRule("cell");
        rule["cell_regions"] = 2;
        rule[key] = std::move(value);
        rejectsRule(spatialDoc("test:bad", std::move(rule)), reason);
    };
    option("shape", "circle", "expected square or disc");
    option("write", "all", "expected members or owner");
    option("fallback", "best", "expected none or lowest_roll");
    option("fallback", "lowest_roll", "requires a roll");
    option("exclude_if", Json::parse(R"({"field":"nope","eq":1})"),
           "unknown field nope");
    option("exclude_if", Json::parse(R"({"field":"feature","eq":"missing:x"})"),
           "unknown feature missing:x");
    option("remove_when", Json::parse(R"({"field":"ocean","eq":true})"),
           "sphere only");
    option(
        "exclude_if",
        Json::parse(
            R"({"neighbor":{"dx":1,"dz":0,"when":{"field":"flow","eq":"e"}}})"),
        "placement[0].exclude_if.neighbor.dx: integer out of range");
    {
        auto early = spatialRule("site");
        early["priority"] = 0;
        early["exclude_if"] =
            Json::parse(R"({"field":"feature","eq":"test:late"})");
        auto late = spatialRule("site");
        late["priority"] = 1;
        try {
            features::compile(
                {parse(spatialDoc("test:early", std::move(early))),
                 parse(spatialDoc("test:late", std::move(late)))});
            throw std::runtime_error("forward exclude_if compiled");
        } catch (const std::runtime_error& e) {
            const std::string message = e.what();
            CHECK(message.find("placement[0].exclude_if: forward read of "
                               "test:late") != std::string::npos);
        }
    }
    {
        auto early = spatialRule("site");
        early["remove_when"] =
            Json::parse(R"({"field":"feature","eq":"test:late"})");
        auto late = spatialRule("site");
        late["stage"] = "rare_vegetation";
        try {
            features::compile(
                {parse(spatialDoc("test:early", std::move(early))),
                 parse(spatialDoc("test:late", std::move(late)))});
            throw std::runtime_error("forward remove_when compiled");
        } catch (const std::runtime_error& e) {
            CHECK(std::string(e.what()).find(
                      "placement[0].remove_when: forward read of test:late") !=
                  std::string::npos);
        }
    }
    {
        auto reader = spatialRule("site");
        reader["priority"] = 0;
        reader["exclude_if"] =
            Json::parse(R"({"field":"vegetation","eq":"forest"})");
        auto writer = spatialRule("per_region");
        writer["priority"] = 1;
        writer["set_vegetation"] = "none";
        try {
            features::compile(
                {parse(spatialDoc("test:reader", std::move(reader))),
                 parse(spatialDoc("test:writer", std::move(writer)))});
            throw std::runtime_error("exclude_if vegetation conflict compiled");
        } catch (const std::runtime_error& e) {
            const std::string message = e.what();
            CHECK(message.find(
                      "placement[0].exclude_if: vegetation read before write "
                      "in the same stage: test:writer") != std::string::npos);
        }
    }
}
