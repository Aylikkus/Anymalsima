#include "test.hpp"
#include "world/generation/features/definition.hpp"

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
