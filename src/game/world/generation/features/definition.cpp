#include "definition.hpp"

#include <algorithm>
#include <bitset>
#include <climits>
#include <cmath>
#include <cstdint>
#include <limits>
#include <set>
#include <stdexcept>

#include "serialization/serializable_api.hpp"

namespace features {
namespace {
[[noreturn]] void fail(const std::string& path, const std::string& reason) {
    throw std::runtime_error(path + ": " + reason);
}

struct Field {
    const Json& value;
    std::string path;

    void object(std::initializer_list<std::string_view> allowed) const {
        if (!value.is_object()) fail(path, "expected object");
        for (auto& [key, child] : value.items())
            if (std::ranges::find(allowed, key) == allowed.end())
                fail(path + "." + key, "unknown field");
    }

    Field get(const std::string& key) const {
        if (!value.contains(key)) fail(path + "." + key, "required");
        return {value.at(key), path + "." + key};
    }

    Field at(size_t index) const {
        return {value.at(index), path + "[" + std::to_string(index) + "]"};
    }

    size_t count(size_t max) const {
        if (!value.is_array() || value.empty() || value.size() > max)
            fail(path,
                 "expected array with 1.." + std::to_string(max) + " entries");
        return value.size();
    }

    std::string text() const {
        if (!value.is_string()) fail(path, "expected string");
        return value.get<std::string>();
    }

    std::string key() const {
        auto s = text();
        auto sep = s.find(':');
        if (s.size() > 128 || sep == 0 || sep == s.npos ||
            sep + 1 == s.size() || s.rfind(':') != sep ||
            s.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_:") !=
                s.npos)
            fail(path, "expected namespace:name");
        return s;
    }

    std::string tag() const {
        auto s = text();
        if (s.empty() || s.size() > 32 || s[0] < 'a' || s[0] > 'z' ||
            s.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") !=
                s.npos)
            fail(path, "expected lowercase tag");
        return s;
    }

    int integer(int low, int high) const {
        if (!value.is_number_integer()) fail(path, "expected in-range integer");
        int64_t n;
        if (value.is_number_unsigned()) {
            auto raw = value.get<uint64_t>();
            if (raw > uint64_t(high)) fail(path, "integer out of range");
            n = static_cast<int64_t>(raw);
        } else {
            n = value.get<int64_t>();
        }
        if (n < low || n > high) fail(path, "integer out of range");
        return static_cast<int>(n);
    }

    uint32_t uinteger(uint32_t high) const {
        if (!value.is_number_integer()) fail(path, "expected in-range integer");
        if (value.is_number_unsigned()) {
            auto n = value.get<uint64_t>();
            if (n > high) fail(path, "integer out of range");
            return static_cast<uint32_t>(n);
        }
        auto n = value.get<int64_t>();
        if (n < 0 || uint64_t(n) > high) fail(path, "integer out of range");
        return static_cast<uint32_t>(n);
    }

    double number(double low, double high) const {
        if (!value.is_number()) fail(path, "expected number");
        double n = value.get<double>();
        if (!std::isfinite(n) || n < low || n > high)
            fail(path, "number out of range");
        return n;
    }

    float scalar(const std::string& unit) const {
        if (!value.is_number()) fail(path, "expected " + unit);
        double n = value.get<double>();
        if (!std::isfinite(n) ||
            std::abs(n) > std::numeric_limits<float>::max() ||
            (n != 0 && float(n) == 0))
            fail(path, unit + " out of float range");
        return float(n);
    }
};

std::optional<VegetationType> vegetationValue(std::string_view name) {
    static constexpr std::string_view names[] = {"none", "grass", "shrub",
                                                 "forest", "rainforest"};
    static_assert(std::size(names) == size_t(VegetationType::RAINFOREST) + 1);
    auto it = std::ranges::find(names, name);
    if (it == std::end(names)) return std::nullopt;
    return static_cast<VegetationType>(it - names);
}

Predicate predicate(Field when, WorldShape shape) {
    when.object({"all"});
    auto all = when.get("all");
    Predicate result;
    const auto count = all.count(8);
    for (size_t i = 0; i < count; ++i) {
        auto test = all.at(i);
        auto field = test.get("field");
        auto name = field.text();
        if (name == "land") {
            test.object({"field", "in"});
            if (result.land) fail(test.path, "duplicate land");
            auto& mask = result.land.emplace();
            auto list = test.get("in");
            static constexpr std::string_view names[] = {
                "deep_water", "water",     "shore", "plains",
                "hills",      "mountains", "peak",  "depression"};
            static_assert(std::size(names) == size_t(LandType::DEPRESSION) + 1);
            const auto length = list.count(std::size(names));
            for (size_t j = 0; j < length; ++j) {
                auto item = list.at(j);
                auto it = std::ranges::find(names, item.text());
                if (it == std::end(names)) fail(item.path, "unknown land type");
                auto index = it - names;
                if (mask.test(index)) fail(item.path, "duplicate land type");
                mask.set(index);
            }
        } else if (name == "water_distance") {
            test.object({"field", "eq"});
            if (result.waterDistance)
                fail(test.path, "duplicate water distance");
            result.waterDistance = test.get("eq").integer(0, INT_MAX);
        } else if (name == "ocean") {
            test.object({"field", "eq"});
            if (shape != WorldShape::SphereOctahedral)
                fail(field.path, "sphere only");
            if (result.ocean) fail(test.path, "duplicate ocean");
            auto eq = test.get("eq");
            if (!eq.value.is_boolean()) fail(eq.path, "expected boolean");
            result.ocean = eq.value.get<bool>();
        } else if (name == "vegetation") {
            test.object({"field", "eq", "in"});
            bool single = test.value.contains("eq");
            if (single == test.value.contains("in"))
                fail(test.path, "expected one of eq or in");
            if (result.vegetation) fail(test.path, "duplicate vegetation");
            std::bitset<5> mask;
            auto add = [&](Field item) {
                auto parsed = vegetationValue(item.text());
                if (!parsed) fail(item.path, "unknown vegetation");
                auto index = size_t(*parsed);
                if (mask.test(index)) fail(item.path, "duplicate vegetation");
                mask.set(index);
            };
            if (single) {
                add(test.get("eq"));
            } else {
                auto list = test.get("in");
                const auto length =
                    list.count(size_t(VegetationType::RAINFOREST) + 1);
                for (size_t j = 0; j < length; ++j) add(list.at(j));
            }
            result.vegetation = mask;
        } else if (name == "humidity") {
            test.object({"field", "lt", "gt"});
            bool above = test.value.contains("gt");
            if (above == test.value.contains("lt"))
                fail(test.path, "expected one of gt or lt");
            auto& bound = above ? result.humidityAbove : result.humidityBelow;
            if (bound) fail(test.path, "duplicate humidity bound");
            auto limit = test.get(above ? "gt" : "lt");
            float threshold = limit.scalar("humidity fraction");
            if (above ? threshold < 0 || threshold >= 1
                      : threshold <= 0 || limit.value.get<double>() > 1)
                fail(limit.path, "humidity limit outside usable range");
            bound = threshold;
            if (result.humidityAbove && result.humidityBelow &&
                std::nextafter(*result.humidityAbove, 1.f) >=
                    *result.humidityBelow)
                fail(test.path, "empty humidity interval");
        } else if (name == "temperature_c") {
            test.object({"field", "gt", "gte", "lt"});
            bool inclusive = test.value.contains("gte");
            bool below = test.value.contains("lt");
            if (inclusive + below + test.value.contains("gt") != 1)
                fail(test.path, "expected one of gt, gte or lt");
            auto& bound =
                below ? result.temperatureBelow : result.temperatureAbove;
            if (bound) fail(test.path, "duplicate temperature bound");
            bound = test.get(below       ? "lt"
                             : inclusive ? "gte"
                                         : "gt")
                        .scalar("degrees Celsius");
            if (!below) result.inclusiveLower = inclusive;
            if (result.temperatureAbove && result.temperatureBelow &&
                (result.inclusiveLower
                     ? *result.temperatureAbove
                     : std::nextafter(*result.temperatureAbove, INFINITY)) >=
                    *result.temperatureBelow)
                fail(test.path, "empty temperature interval");
        } else
            fail(field.path, "unknown field " + name);
    }
    return result;
}

WorldShape topology(Field shape) {
    if (shape.value == "torus") return WorldShape::Torus;
    if (shape.value == "sphere") return WorldShape::SphereOctahedral;
    fail(shape.path, "unsupported topology");
}

Stage stage(Field field, WorldShape shape) {
    auto name = field.text();
    if (name == "regional") return Stage::Regional;
    if (name == "rare_vegetation") {
        if (shape != WorldShape::Torus)
            fail(field.path, "rare_vegetation is torus only");
        return Stage::RareVegetation;
    }
    fail(field.path, "expected regional or rare_vegetation");
}

RollDefinition rollCondition(Field item) {
    item.object({"distribution", "salt", "lt"});
    if (item.get("distribution").value != "uniform")
        fail(item.path + ".distribution", "unsupported roll distribution");
    auto salt = item.get("salt").uinteger(std::numeric_limits<uint32_t>::max());
    auto limit = item.get("lt");
    if (!limit.value.is_number()) fail(limit.path, "expected probability");
    double below = limit.value.get<double>();
    if (!std::isfinite(below) || below <= 0 || below > 1)
        fail(limit.path, "probability must be in (0, 1]");
    return {salt, below};
}

void seedOffset(Field item, float& seedX, float& seedZ) {
    if (!item.value.contains("seed_offset")) return;
    auto offset = item.get("seed_offset");
    offset.object({"x", "z"});
    auto coefficient = [](Field f) {
        f.number(-1000000, 1000000);
        return f.scalar("seed coefficient");
    };
    seedX = coefficient(offset.get("x"));
    seedZ = coefficient(offset.get("z"));
}

uint32_t seedSalt(Field item) {
    if (!item.value.contains("seed_salt")) return 0;
    return item.get("seed_salt").uinteger(std::numeric_limits<uint32_t>::max());
}

NoiseDefinition noiseField(Field item) {
    const auto key = item.get("id").key();
    auto sampler = item.get("sampler");
    const auto samplerName = sampler.text();
    if (samplerName == "sphere_fbm" || samplerName == "sphere_value") {
        item.object({"id", "sampler", "frequency", "seed_salt"});
        const double frequency =
            item.get("frequency").number(0.000001, 1000000);
        const auto salt = seedSalt(item);
        if (samplerName == "sphere_fbm")
            return {key, SphereNoise{frequency, salt}};
        return {key, SphereValueNoise{frequency, salt}};
    }
    if (samplerName != "tileable_fbm" && samplerName != "tileable_value")
        fail(sampler.path, "unsupported sampler");
    item.object({"id", "sampler", "scale_regions", "seed_offset", "seed_salt"});
    const auto salt = seedSalt(item);
    if (samplerName == "tileable_value") {
        TorusValueNoise noise{item.get("scale_regions").integer(1, 1000000)};
        seedOffset(item, noise.seedX, noise.seedZ);
        noise.seedSalt = salt;
        return {key, noise};
    }
    TorusNoise noise{float(item.get("scale_regions").number(1, 1000000))};
    seedOffset(item, noise.seedX, noise.seedZ);
    noise.seedSalt = salt;
    return {key, noise};
}

NoiseCondition noiseCondition(Field item, WorldShape shape) {
    item.object({"id", "precision", "gt", "lt"});
    auto precision = item.get("precision");
    bool single = precision.value == "float";
    if (!single && precision.value != "double")
        fail(precision.path, "expected float or double");
    if (!single && shape == WorldShape::Torus)
        fail(precision.path, "tileable noise uses float thresholds");
    auto limit = [&](Field f) {
        double n = f.number(0, 1);
        return single ? double(f.scalar("noise threshold")) : n;
    };
    NoiseRange range{limit(item.get("gt")), {}};
    if (range.above >= 1) fail(item.path + ".gt", "empty noise interval");
    if (item.value.contains("lt")) {
        range.below = limit(item.get("lt"));
        // Sphere samples remain double even with float-rounded limits.
        double next = shape == WorldShape::Torus
                          ? double(std::nextafter(float(range.above), 1.f))
                          : std::nextafter(range.above, 1.);
        if (next >= *range.below) fail(item.path, "empty noise interval");
    }
    return {item.get("id").key(), range};
}

Footprint footprint(Field item) {
    item.object({"radius_regions", "halo_regions"});
    Footprint result;
    if (item.value.contains("radius_regions"))
        result.radiusRegions = uint8_t(
            item.get("radius_regions").integer(0, MaxFootprintRadiusRegions));
    if (item.value.contains("halo_regions"))
        result.haloRegions =
            uint8_t(item.get("halo_regions").integer(0, MaxHaloRadiusRegions));
    return result;
}

Placement placement(Field rule) {
    rule.object({"topology", "stage", "strategy", "priority", "footprint",
                 "when", "requires_feature", "excludes_feature", "noise",
                 "roll", "clears_features", "set_vegetation"});
    Placement p{};
    p.topology = topology(rule.get("topology"));
    p.stage = features::stage(rule.get("stage"), p.topology);
    if (rule.get("strategy").value != "per_region")
        fail(rule.path + ".strategy", "expected per_region");
    if (rule.value.contains("priority"))
        p.priority =
            int16_t(rule.get("priority").integer(INT16_MIN, INT16_MAX));
    if (rule.value.contains("footprint"))
        p.footprint = features::footprint(rule.get("footprint"));
    if (rule.value.contains("requires_feature"))
        p.requiresFeature = rule.get("requires_feature").key();
    if (rule.value.contains("excludes_feature")) {
        if (p.requiresFeature)
            fail(rule.path + ".excludes_feature",
                 "only one membership read allowed");
        p.requiresFeature = rule.get("excludes_feature").key();
        p.exclude = true;
    }
    if (rule.value.contains("clears_features")) {
        auto list = rule.get("clears_features");
        const auto count = list.count(MaxClearedFeatures);
        for (size_t i = 0; i < count; ++i) {
            auto key = list.at(i).key();
            if (std::ranges::find(p.clearsFeatures, key) !=
                p.clearsFeatures.end())
                fail(list.at(i).path, "duplicate feature clear");
            p.clearsFeatures.push_back(std::move(key));
        }
    }
    if (rule.value.contains("set_vegetation")) {
        auto value = rule.get("set_vegetation");
        auto parsed = vegetationValue(value.text());
        if (!parsed) fail(value.path, "unknown vegetation");
        p.vegetationWrite = *parsed;
    }
    if (rule.value.contains("noise"))
        p.noise = noiseCondition(rule.get("noise"), p.topology);
    if (rule.value.contains("roll")) p.roll = rollCondition(rule.get("roll"));
    p.when = predicate(rule.get("when"), p.topology);
    return p;
}

std::vector<std::string> tags(Field list) {
    std::vector<std::string> result;
    const auto count = list.count(16);
    for (size_t i = 0; i < count; ++i) {
        auto tag = list.at(i).tag();
        if (std::ranges::find(result, tag) != result.end())
            fail(list.at(i).path, "duplicate tag");
        result.push_back(std::move(tag));
    }
    return result;
}

std::vector<SoilEffectDefinition> soilEffects(
    Field list, const std::vector<Placement>& placement) {
    std::vector<SoilEffectDefinition> effects;
    const auto count = list.count(4);
    for (size_t i = 0; i < count; ++i) {
        auto effect = list.at(i);
        effect.object({"op", "block", "weight_gt", "topology"});
        std::optional<WorldShape> shape;
        if (effect.value.contains("topology")) {
            shape = topology(effect.get("topology"));
            if (std::ranges::find(placement, *shape, &Placement::topology) ==
                placement.end())
                fail(effect.path + ".topology",
                     "no placement on this topology");
        }
        auto op = effect.get("op");
        SoilOperation operation;
        if (op.value == "replace_dry_surface")
            operation = SoilOperation::ReplaceDrySurface;
        else if (op.value == "replace_surface")
            operation = SoilOperation::ReplaceSurface;
        else if (op.value == "replace_substrate")
            operation = SoilOperation::ReplaceSubstrate;
        else
            fail(op.path, "unsupported soil operation");
        auto writesSurface = [](SoilOperation value) {
            return value == SoilOperation::ReplaceDrySurface ||
                   value == SoilOperation::ReplaceSurface;
        };
        for (const auto& previous : effects) {
            const bool sameWrite =
                previous.operation == operation ||
                (writesSurface(previous.operation) && writesSurface(operation));
            if (sameWrite &&
                (!shape || !previous.topology || previous.topology == shape))
                fail(op.path, "duplicate soil write");
        }
        auto block = effect.get("block");
        auto key = block.text();
        if (key.empty()) fail(block.path, "empty block key");
        auto weight = effect.get("weight_gt");
        if (!weight.value.is_number())
            fail(weight.path, "expected normalized weight");
        double threshold = weight.value.get<double>();
        if (!std::isfinite(threshold) || threshold < 0 || threshold >= 1)
            fail(weight.path, "weight must be in [0, 1)");
        effects.push_back({operation, std::move(key), threshold, shape});
    }
    return effects;
}
MaterialRole materialRole(std::string_view name, Field field) {
    if (name == "ash") return MaterialRole::Ash;
    if (name == "basalt") return MaterialRole::Basalt;
    if (name == "volcanic_vent") return MaterialRole::VolcanicVent;
    if (name == "salt_crust") return MaterialRole::SaltCrust;
    if (name == "permafrost") return MaterialRole::Permafrost;
    if (name == "glacier") return MaterialRole::Glacier;
    fail(field.path, "unknown material role");
}

WorldMaterialRole worldMaterialRole(std::string_view name, Field field) {
    if (name == "frozen_water") return WorldMaterialRole::FrozenWater;
    if (name == "snow_deposit") return WorldMaterialRole::SnowDeposit;
    fail(field.path, "unknown material role");
}

std::string blockKey(Field field) {
    auto key = field.text();
    if (key.empty()) fail(field.path, "empty block key");
    return key;
}

std::vector<MaterialSlotDefinition> materialSlots(Field obj) {
    if (!obj.value.is_object()) fail(obj.path, "expected object");
    std::vector<MaterialSlotDefinition> slots;
    for (auto& [name, value] : obj.value.items()) {
        Field item{value, obj.path + "." + name};
        auto role = materialRole(name, item);
        slots.push_back({role, blockKey(item)});
    }
    if (slots.empty()) fail(obj.path, "expected at least one material slot");
    return slots;
}

std::vector<WorldMaterialSlotDefinition> worldMaterialSlots(Field obj) {
    if (!obj.value.is_object()) fail(obj.path, "expected object");
    std::vector<WorldMaterialSlotDefinition> slots;
    bool frozen = false;
    bool snow = false;
    for (auto& [name, value] : obj.value.items()) {
        Field item{value, obj.path + "." + name};
        auto role = worldMaterialRole(name, item);
        slots.push_back({role, blockKey(item)});
        if (role == WorldMaterialRole::FrozenWater) frozen = true;
        if (role == WorldMaterialRole::SnowDeposit) snow = true;
    }
    if (!frozen) fail(obj.path + ".frozen_water", "required");
    if (!snow) fail(obj.path + ".snow_deposit", "required");
    return slots;
}
}  // namespace

Definition parse(std::string file, std::string_view source) {
    Definition d{file, "<unknown>", DefinitionKind::Feature, {}, {}, {}, {}, {},
                 {},   {}};
    try {
        // Detect repeated members before the JSON DOM overwrites them.
        struct Container {
            std::string path;
            std::set<std::string> keys;
            std::string key;
            size_t index = 0;
            bool array = false;
        };
        std::vector<Container> stack;
        std::string duplicate;
        using Event = Json::parse_event_t;
        auto root = Json::parse(source, [&](int depth, Event event, Json& v) {
            if (depth > 16) fail("$", "excessive nesting");
            if (event == Event::key) {
                auto& parent = stack.back();
                parent.key = v.get<std::string>();
                if (!parent.keys.insert(parent.key).second && duplicate.empty())
                    duplicate = parent.path + "." + parent.key;
            } else if (event == Event::object_end ||
                       event == Event::array_end) {
                stack.pop_back();
            } else {
                std::string path = "$";
                if (!stack.empty()) {
                    auto& parent = stack.back();
                    path = parent.path +
                           (parent.array
                                ? "[" + std::to_string(parent.index++) + "]"
                                : "." + parent.key);
                }
                if (event != Event::value)
                    stack.push_back(
                        {path, {}, {}, 0, event == Event::array_start});
            }
            return true;
        });
        Field doc{root, "$"};
        if (root.contains("id") && root.at("id").is_string())
            d.key = doc.get("id").text();
        if (!duplicate.empty()) fail(duplicate, "duplicate key");
        if (root.contains("kind")) {
            auto kind = doc.get("kind").text();
            if (kind == "world_materials")
                d.kind = DefinitionKind::WorldMaterials;
            else if (kind != "feature")
                fail("$.kind", "expected feature or world_materials");
        }
        if (d.kind == DefinitionKind::WorldMaterials) {
            doc.object({"schema_version", "id", "kind", "materials"});
            d.key = doc.get("id").key();
            doc.get("schema_version").integer(1, 1);
            d.worldMaterialSlots = worldMaterialSlots(doc.get("materials"));
            d.snapshot = root.dump();
            return d;
        }
        doc.object({"schema_version", "id", "kind", "tags", "materials",
                    "placement", "soil_effects", "noise_fields"});
        d.key = doc.get("id").key();
        doc.get("schema_version").integer(1, 1);
        if (root.contains("tags")) d.tags = tags(doc.get("tags"));
        if (root.contains("materials"))
            d.materialSlots = materialSlots(doc.get("materials"));
        auto list = doc.get("placement");
        const auto count = list.count(2);
        for (size_t i = 0; i < count; ++i) {
            auto rule = placement(list.at(i));
            if (i && d.placement.front().topology == rule.topology)
                fail(list.at(i).path + ".topology", "ambiguous regional write");
            d.placement.push_back(std::move(rule));
        }
        if (root.contains("soil_effects"))
            d.soilEffects = soilEffects(doc.get("soil_effects"), d.placement);
        if (root.contains("noise_fields")) {
            auto fields = doc.get("noise_fields");
            const auto size = fields.count(16);
            for (size_t i = 0; i < size; ++i)
                d.noiseFields.push_back(noiseField(fields.at(i)));
        }
        // Freeze defaults before the authoring schema can evolve.
        root["kind"] = "feature";
        for (auto& rule : root.at("placement")) {
            if (!rule.contains("priority")) rule["priority"] = 0;
            auto& footprint = rule["footprint"];
            for (auto name : {"halo_regions", "radius_regions"})
                if (!footprint.contains(name)) footprint[name] = 0;
        }
        if (root.contains("noise_fields"))
            for (auto& field : root.at("noise_fields")) {
                if (!field.contains("seed_salt")) field["seed_salt"] = 0;
                if (field.at("sampler").get<std::string>().starts_with(
                        "tileable") &&
                    !field.contains("seed_offset"))
                    field["seed_offset"] = {{"x", 0}, {"z", 0}};
            }
        d.snapshot = root.dump();
        return d;
    } catch (const std::exception& e) {
        throw std::runtime_error(file + " [" + d.key + "] " + e.what());
    }
}
}  // namespace features
