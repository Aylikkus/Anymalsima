#include "test.hpp"
#include "world/generation/features/catalog.hpp"
#include "world/generation/features/definition.hpp"
#include "world/generation/region.hpp"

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
        CHECK(c->sphere.empty());
        EQUAL(c->torus.size(), 2u, "writers");
        EQUAL(c->keys.at(0), "mod:shore", "stable lexical ID");
        EQUAL(c->torus.at(0).writer, 1, "priority before lexical ID");
        CHECK(c->torus.at(1).prerequisite == 1);
        Region region{};
        region.land = LandType::PLAINS;
        region.water_distance = 1;
        region.temperature_c = -5;
        CHECK(!c->torus.at(0).matchesFields(region, false));
        region.temperature_c = -4;
        CHECK(c->torus.at(0).matchesFields(region, false));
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
