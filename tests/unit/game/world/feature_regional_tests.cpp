#include "test.hpp"
#include "world/generation/features/regional.hpp"

namespace {
Json definition() {
    return Json::parse(R"({
      "schema_version":1,"id":"test:source",
      "noise_fields":[
        {"id":"test:periodic","sampler":"tileable_fbm","scale_regions":320,
         "seed_offset":{"x":13.37,"z":7.91}},
        {"id":"test:globe","sampler":"sphere_fbm","frequency":11.5}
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
            PerlinNoise perlin(seed);
            auto surface = SurfaceField::fromWorld(world);
            for (int x : {0, 31, 63})
                for (int z : {0, 17, world.height - 1}) {
                    double expected;
                    if (world.isSphere()) {
                        constexpr double side = WorldWrap::RegionSize;
                        auto direction = sphere_octahedral::directionFromAtlas(
                            (x + .5) * side, (z + .5) * side, int(64 * side));
                        expected = surface.sphereValue(direction, 11.5,
                                                       uint32_t(seed));
                    } else {
                        const float sx = x + seed * 13.37f,
                                    sz = z + seed * 7.91f;
                        expected = perlin.fbmTileable(sx / 320.f, sz / 320.f,
                                                      64 / 320.f, 48 / 320.f);
                    }
                    EQUAL(noise.sample(shared.field, x, z), expected,
                          "native field");
                    EQUAL(noise.sample(rules[1].noise->field, x, z), expected,
                          "shared field");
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
    auto& condition = doc["placement"][0]["noise"];
    condition["precision"] = "double";
    reject(doc, "precision");
    condition["precision"] = "float";
    condition["lt"] = .350000001;
    reject(doc, "empty noise interval");
    condition.erase("lt");
    condition["id"] = "test:globe";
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
    p["set_vegetation"] = "forest";
    reject(source, "set_vegetation");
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
