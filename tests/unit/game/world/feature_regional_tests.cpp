#include <cmath>

#include "generation/noise_3d.hpp"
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
    region.addFeature(FeatureMask::BEACH | FeatureMask::LAKE);
    region.removeFeature(FeatureMask::BEACH);
    CHECK(region.hasFeature(FeatureMask::BEACH | FeatureMask::LAKE));
    CHECK(!region.hasFeature(FeatureMask::BEACH));
    for (int i = 0; i < 96; ++i)
        CHECK(builder.pool.contains(
            region.features,
            features::Reference("test:f" + std::to_string(i))));
    CHECK(!builder.pool.contains(region.features,
                                 features::Reference("test:absent")));
    CHECK(builder.pool.contains(region.features,
                                features::Reference("base:lake")));
    CHECK(sizeof(Region) <= 64);
}

TEST(feature_key_filters) {
    features::Builder builder;
    features::Members members{features::token("mod:shore")};
    Region r{};
    r.land_height_m = SEA_LEVEL_Y;
    r.features.overflow = builder.intern(members);
    features::Context context{features::compile({}), WorldShape::Torus, 0,
                              std::move(builder.pool)};
    Json filter = {{"required_features", {"Beach", "mod:shore"}},
                   {"forbidden_features", {"mod:absent", "Lake"}}};
    auto soil = filter.get<SoilPlacement>();
    auto rock = filter.get<RockPlacement>();
    CHECK(!SoilGenerator::allowed(soil, r, false, &context));
    r.addFeature(FeatureMask::BEACH);
    CHECK(SoilGenerator::allowed(soil, r, false, &context));
    CHECK(!SoilGenerator::allowed(soil, r, false));
    CHECK(r.hasFeature(rock.required_features.at(1), &context));
    r.addFeature(FeatureMask::LAKE);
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
