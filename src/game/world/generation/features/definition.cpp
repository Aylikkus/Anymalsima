#include "definition.hpp"

#include <algorithm>
#include <bitset>
#include <climits>
#include <cmath>
#include <cstdint>
#include <limits>
#include <set>
#include <stdexcept>

#include "landform_program.hpp"
#include "serialization/serializable_api.hpp"
#include "spatial.hpp"
#include "world/world_wrap.hpp"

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

    bool boolean() const {
        if (!value.is_boolean()) fail(path, "expected boolean");
        return value.get<bool>();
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

Predicate predicate(Field node, WorldShape shape, int halo, int& budget,
                    bool neighbor = false) {
    if (--budget < 0) fail(node.path, "condition exceeds 128 nodes");
    Predicate p;
    for (std::string op : {"all", "any"}) {
        if (!node.value.contains(op)) continue;
        node.object({op});
        p.test = op == "all" ? Test::All : Test::Any;
        auto terms = node.get(op);
        const auto count = terms.count(32);
        for (size_t i = 0; i < count; ++i) {
            auto item = terms.at(i);
            auto child = predicate(item, shape, halo, budget, neighbor);
            // Merge direct bounds in a conjunction so contradictions are
            // caught after rounding to the actual field precision.
            if (p.test == Test::All && child.test >= Test::Land) {
                auto it =
                    std::ranges::find(p.children, child.test, &Predicate::test);
                if (it != p.children.end()) {
                    auto name = item.get("field").text();
                    if (child.test < Test::Height ||
                        (std::isfinite(it->low) && std::isfinite(child.low)) ||
                        (std::isfinite(it->high) && std::isfinite(child.high)))
                        fail(item.path, "duplicate " + name + " bound");
                    it->low = std::max(it->low, child.low);
                    it->high = std::min(it->high, child.high);
                    if (it->low > it->high)
                        fail(item.path, "empty " + name + " interval");
                    continue;
                }
            }
            p.children.push_back(std::move(child));
        }
        return p;
    }
    if (node.value.contains("not")) {
        node.object({"not"});
        p.test = Test::Not;
        p.children.push_back(
            predicate(node.get("not"), shape, halo, budget, neighbor));
        return p;
    }
    if (node.value.contains("neighbor")) {
        if (neighbor) fail(node.path, "nested neighbor");
        node.object({"neighbor"});
        auto n = node.get("neighbor");
        n.object({"dx", "dz", "when"});
        p.test = Test::Neighbor;
        p.dx = n.get("dx").integer(-halo, halo);
        p.dz = n.get("dz").integer(-halo, halo);
        if (!p.dx && !p.dz) fail(n.path, "expected nonzero offset");
        p.children.push_back(
            predicate(n.get("when"), shape, halo, budget, true));
        return p;
    }
    auto field = node.get("field");
    auto name = field.text();
    if (name == "feature" || name == "tag") {
        node.object({"field", "eq"});
        p.test = name == "feature" ? Test::Feature : Test::Tag;
        p.key = p.test == Test::Feature ? node.get("eq").key()
                                        : node.get("eq").tag();
        return p;
    }
    if (name == "ocean") {
        node.object({"field", "eq"});
        if (shape != WorldShape::SphereOctahedral)
            fail(field.path, "sphere only");
        auto eq = node.get("eq");
        if (!eq.value.is_boolean()) fail(eq.path, "expected boolean");
        p.test = Test::Ocean;
        p.mask.set(eq.value.get<bool>());
        return p;
    }
    auto enumeration = [&](Test test,
                           std::initializer_list<std::string_view> values) {
        p.test = test;
        node.object({"field", "eq", "in"});
        auto add = [&](Field item) {
            auto it = std::ranges::find(values, item.text());
            if (it == values.end()) fail(item.path, "unknown " + name);
            size_t bit = it - values.begin();
            if (p.mask.test(bit)) fail(item.path, "duplicate " + name);
            p.mask.set(bit);
        };
        bool single = node.value.contains("eq");
        if (single == node.value.contains("in"))
            fail(node.path, "expected one of eq or in");
        if (single)
            add(node.get("eq"));
        else {
            auto list = node.get("in");
            auto count = list.count(values.size());
            for (size_t i = 0; i < count; ++i) add(list.at(i));
        }
        return p;
    };
    if (name == "land")
        return enumeration(Test::Land,
                           {"deep_water", "water", "shore", "plains", "hills",
                            "mountains", "peak", "depression"});
    if (name == "vegetation")
        return enumeration(Test::Vegetation,
                           {"none", "grass", "shrub", "forest", "rainforest"});
    if (name == "biome")
        return enumeration(Test::Biome,
                           {"polar", "tundra", "temperate", "subtropical",
                            "tropical", "scorching"});
    if (name == "crust")
        return enumeration(Test::Crust,
                           {"continental", "oceanic", "transitional"});
    if (name == "flow")
        return enumeration(
            Test::Flow, {"none", "nw", "n", "ne", "e", "se", "s", "sw", "w"});

    if (name == "height")
        p.test = Test::Height;
    else if (name == "elevation_m")
        p.test = Test::Elevation;
    else if (name == "water_distance")
        p.test = Test::WaterDistance;
    else if (name == "temperature_c")
        p.test = Test::Temperature;
    else if (name == "humidity")
        p.test = Test::Humidity;
    else if (name == "flow_strength")
        p.test = Test::Strength;
    else
        fail(field.path, "unknown field " + name);
    node.object({"field", "eq", "gt", "gte", "lt", "lte"});
    const bool integer =
        p.test == Test::Elevation || p.test == Test::WaterDistance;
    p.low = -INFINITY;
    p.high = INFINITY;
    for (std::string op : {"eq", "gt", "gte", "lt", "lte"}) {
        if (!node.value.contains(op)) continue;
        auto limit = node.get(op);
        double value;
        if (integer)
            value =
                limit.integer(p.test == Test::Elevation ? INT_MIN : 0, INT_MAX);
        else {
            value =
                limit.scalar(p.test == Test::Temperature ? "degrees Celsius"
                                                         : name + " fraction");
            if (p.test == Test::Humidity || p.test == Test::Height) {
                double raw = limit.value.get<double>();
                if (raw < 0 || raw > 1 || (op == "gt" && value == 1) ||
                    (op == "lt" && value == 0))
                    fail(limit.path, name + " limit outside usable range");
            }
        }
        if (op == "eq" || op.front() == 'g') {
            if (std::isfinite(p.low))
                fail(limit.path, "duplicate " + name + " lower bound");
            p.low = op != "gt" ? value
                    : integer  ? value + 1
                               : std::nextafter(float(value), INFINITY);
        }
        if (op == "eq" || op.front() == 'l') {
            if (std::isfinite(p.high))
                fail(limit.path, "duplicate " + name + " upper bound");
            p.high = op != "lt" ? value
                     : integer  ? value - 1
                                : std::nextafter(float(value), -INFINITY);
        }
    }
    if (node.value.size() == 1) fail(node.path, "missing comparison");
    if (p.low > p.high || p.low == INFINITY || p.high == -INFINITY ||
        (integer && (p.low > INT_MAX ||
                     p.high < (p.test == Test::Elevation ? INT_MIN : 0))))
        fail(node.path, "empty " + name + " interval");
    return p;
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
                 "roll", "clears_features", "set_vegetation", "cell_regions",
                 "shape", "write", "fallback", "exclude_if", "remove_when"});
    Placement p{};
    p.topology = topology(rule.get("topology"));
    p.stage = features::stage(rule.get("stage"), p.topology);
    auto strategy = rule.get("strategy").text();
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
    int budget = 128;
    p.when = predicate(rule.get("when"), p.topology, p.footprint.haloRegions,
                       budget);
    if (strategy == "per_region") {
        for (auto key : {"cell_regions", "shape", "write", "fallback",
                         "exclude_if", "remove_when"})
            if (rule.value.contains(key))
                fail(rule.get(key).path, "requires cell or site strategy");
        return p;
    }
    if (strategy != "cell" && strategy != "site")
        fail(rule.path + ".strategy", "expected per_region, cell or site");
    auto spec = std::make_shared<Spatial>();
    if (strategy == "cell")
        spec->cell = rule.get("cell_regions").integer(1, 64);
    else if (rule.value.contains("cell_regions"))
        fail(rule.path + ".cell_regions", "requires cell strategy");
    auto option = [&](std::string key, std::string first, std::string second) {
        if (!rule.value.contains(key)) return false;
        auto value = rule.get(key);
        if (value.value == first) return false;
        if (value.value == second) return true;
        fail(value.path, "expected " + first + " or " + second);
    };
    spec->disc = option("shape", "square", "disc");
    spec->members = !option("write", "members", "owner");
    spec->fallback = option("fallback", "none", "lowest_roll");
    if (spec->fallback && !p.roll)
        fail(rule.path + ".fallback", "requires a roll");
    auto condition = [&](const char* key) {
        return predicate(rule.get(key), p.topology, p.footprint.haloRegions,
                         budget);
    };
    if (rule.value.contains("exclude_if"))
        spec->excludeIf = condition("exclude_if");
    if (rule.value.contains("remove_when"))
        spec->removeWhen = condition("remove_when");
    p.spatial = std::move(spec);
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

std::vector<SoilEffectDefinition> soilEffects(
    Field list, const std::vector<Placement>& placement) {
    std::vector<SoilEffectDefinition> effects;
    const auto count = list.count(4);
    for (size_t i = 0; i < count; ++i) {
        auto effect = list.at(i);
        effect.object({"op", "block", "role", "weight_gt", "topology"});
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
        if (effect.value.contains("block") == effect.value.contains("role"))
            fail(effect.path, "expected exactly one of block or role");
        std::optional<std::string> block;
        std::optional<MaterialRole> role;
        if (effect.value.contains("block")) {
            auto field = effect.get("block");
            auto key = field.text();
            if (key.empty()) fail(field.path, "empty block key");
            block = std::move(key);
        } else {
            auto field = effect.get("role");
            role = materialRole(field.text(), field);
        }
        auto weight = effect.get("weight_gt");
        if (!weight.value.is_number())
            fail(weight.path, "expected normalized weight");
        double threshold = weight.value.get<double>();
        if (!std::isfinite(threshold) || threshold < 0 || threshold >= 1)
            fail(weight.path, "weight must be in [0, 1)");
        effects.push_back(
            {operation, std::move(block), role, threshold, shape});
    }
    return effects;
}

int16_t effectPriority(Field item) {
    if (!item.value.contains("priority")) return 0;
    return int16_t(item.get("priority").integer(INT16_MIN, INT16_MAX));
}

std::string effectChannel(Field item, const std::string& owner) {
    if (!item.value.contains("channel")) return owner;
    return item.get("channel").key();
}

void effectMaterial(Field item, EffectDefinition& e) {
    if (item.value.contains("block") == item.value.contains("role"))
        fail(item.path, "expected exactly one of block or role");
    if (item.value.contains("block")) {
        auto block = item.get("block");
        auto key = block.text();
        if (key.empty()) fail(block.path, "empty block key");
        e.block = std::move(key);
        return;
    }
    auto role = item.get("role");
    e.role = materialRole(role.text(), role);
}

EffectDefinition effect(Field item, const std::string& owner) {
    if (!item.value.is_object()) fail(item.path, "expected object");
    auto op = item.get("op");
    auto name = op.text();
    EffectDefinition e;
    e.priority = effectPriority(item);
    e.channel = effectChannel(item, owner);
    if (name == "region_weight") {
        item.object({"op", "priority", "channel", "fade", "warp", "salt"});
        e.operation = EffectOperation::RegionWeight;
        e.fade = item.get("fade").scalar("fade distance");
        if (!(e.fade > 0))
            fail(item.path + ".fade", "expected positive distance");
        e.warp = item.get("warp").scalar("warp amplitude");
        if (!(e.warp >= 0))
            fail(item.path + ".warp", "expected nonnegative distance");
        e.salt =
            item.get("salt").uinteger(std::numeric_limits<uint32_t>::max());
    } else if (name == "quality_floor") {
        item.object(
            {"op", "priority", "channel", "floor", "fraction", "ceiling"});
        e.operation = EffectOperation::QualityFloor;
        e.floor = item.get("floor").integer(0, 100);
        e.fraction = item.get("fraction").number(0, 1);
        e.ceiling = 100;
        if (item.value.contains("ceiling"))
            e.ceiling = item.get("ceiling").integer(e.floor, 100);
    } else if (name == "quality_cap") {
        item.object({"op", "priority", "channel", "cap"});
        e.operation = EffectOperation::QualityCap;
        e.cap = item.get("cap").integer(0, 100);
    } else if (name == "quality_sparse") {
        item.object({"op", "priority", "channel", "salt", "survivor_gt",
                     "divisor", "minimum"});
        e.operation = EffectOperation::QualitySparse;
        e.salt =
            item.get("salt").uinteger(std::numeric_limits<uint32_t>::max());
        e.survivorGt = item.get("survivor_gt").number(0, 1);
        e.divisor = item.value.contains("divisor")
                        ? item.get("divisor").integer(1, 100)
                        : 2;
        e.minimum = item.value.contains("minimum")
                        ? item.get("minimum").integer(0, 100)
                        : 1;
    } else if (name == "tree_density" || name == "cover_density") {
        item.object({"op", "priority", "channel", "value"});
        e.operation = name == "tree_density" ? EffectOperation::TreeDensity
                                             : EffectOperation::CoverDensity;
        e.primary = e.secondary = item.get("value").number(0, 16);
    } else if (name == "flora_density") {
        item.object({"op", "priority", "channel", "woody", "herbaceous"});
        e.operation = EffectOperation::FloraDensity;
        e.primary = item.get("woody").number(0, 16);
        e.secondary = item.get("herbaceous").number(0, 16);
    } else if (name == "surface_patch") {
        item.object({"op", "priority", "channel", "block", "role", "min_weight",
                     "noise", "detail", "threshold", "bump"});
        e.operation = EffectOperation::SurfacePatch;
        effectMaterial(item, e);
        auto minWeight = item.get("min_weight");
        e.minWeight = minWeight.number(0, 1);
        if (e.minWeight >= 1) fail(minWeight.path, "expected below 1");
        auto noise = item.get("noise");
        noise.object({"scale", "salt", "weight"});
        e.broadScale = noise.get("scale").integer(1, 65536);
        e.broadSalt =
            noise.get("salt").uinteger(std::numeric_limits<uint32_t>::max());
        e.broadWeight = noise.get("weight").number(0, 1);
        auto detail = item.get("detail");
        detail.object({"salt", "weight"});
        e.detailSalt =
            detail.get("salt").uinteger(std::numeric_limits<uint32_t>::max());
        e.detailWeight = detail.get("weight").number(0, 1);
        if (e.broadWeight + e.detailWeight <= 0)
            fail(detail.path, "noise weights must be positive");
        auto threshold = item.get("threshold");
        threshold.object({"base", "span"});
        e.thresholdBase = threshold.get("base").number(0, 1);
        e.thresholdSpan = threshold.get("span").number(0, 1);
        if (e.broadWeight + e.detailWeight > 1.000001)
            fail(detail.path, "noise weights exceed 1");
        if (item.value.contains("bump")) {
            auto bump = item.get("bump");
            bump.object({"scale", "salt", "gt"});
            e.bump = true;
            e.bumpScale = bump.get("scale").integer(1, 65536);
            e.bumpSalt =
                bump.get("salt").uinteger(std::numeric_limits<uint32_t>::max());
            e.bumpGt = bump.get("gt").number(0, 1);
            if (e.bumpGt >= 1) fail(bump.path + ".gt", "expected below 1");
        }
    } else {
        fail(op.path, "unsupported effect operation");
    }
    // Keep the explicit priority in snapshots and compiled order.
    return e;
}

std::shared_ptr<const Landform> landform(Field field) {
    auto op = field.get("op").text();
    if (op == "local_relief") {
        field.object({"op", "layers"});
        auto list = field.get("layers");
        LocalRelief relief;
        const size_t count = list.count(8);
        for (size_t i = 0; i < count; ++i) {
            auto layer = list.at(i);
            auto type = layer.get("op").text();
            const auto radius = layer.get("radius_m").number(12, 56);
            const auto salt = layer.get("salt").uinteger(UINT32_MAX);
            if (type == "bench") {
                layer.object(
                    {"op", "radius_m", "salt", "offset_m", "core", "warp"});
                Bench b;
                b.salt = salt;
                b.rise_m = layer.get("offset_m").integer(-32, 0);
                b.core = layer.get("core").number(0, .9);
                b.warp = layer.get("warp").number(0, .25);
                relief.layers.push_back({radius, b});
            } else if (type == "bowl") {
                layer.object({"op", "radius_m", "salt", "min_depth_m",
                              "max_depth_m", "rim_m", "floor_fraction",
                              "rim_start", "rim_end"});
                Bowl b;
                b.salt = salt;
                b.min_depth_m = layer.get("min_depth_m").integer(1, 16);
                b.max_depth_m =
                    layer.get("max_depth_m").integer(b.min_depth_m, 16);
                b.rim_m = layer.get("rim_m").integer(0, 4);
                b.floor_fraction = layer.get("floor_fraction").number(0, 1);
                b.rim_start = layer.get("rim_start").number(0, 1);
                b.rim_end = layer.get("rim_end").number(0, 1);
                if (!(b.floor_fraction < b.rim_start &&
                      b.rim_start < b.rim_end && b.rim_end < 1))
                    fail(layer.path, "invalid bowl range");
                relief.layers.push_back({radius, b});
            } else
                fail(layer.path + ".op", "expected bench or bowl");
        }
        return std::make_shared<const Landform>(TerrainOp::None,
                                                std::move(relief));
    }
    if (op == "polar_cap") {
        PolarCap p;
        p.enabled = true;
        field.object({"op", "temperature_lt_c", "torus_rows_per_100",
                      "sphere_width_per_512", "snow_m", "min_torus_rows",
                      "min_sphere_width", "fade_regions", "cooling_fraction",
                      "suppress_vegetation", "freeze_to_bed"});
        p.min_torus_rows = field.get("min_torus_rows").integer(1, 50);
        p.min_sphere_width = field.get("min_sphere_width").integer(1, 512);
        p.fade_regions = field.get("fade_regions").number(0, 1);
        p.cooling_fraction = field.get("cooling_fraction").number(0, 1);
        p.suppress_vegetation = field.get("suppress_vegetation").boolean();
        p.freeze_to_bed = field.get("freeze_to_bed").boolean();
        p.temperature_lt_c = field.get("temperature_lt_c").number(-100, 100);
        p.torus_rows_per_100 = field.get("torus_rows_per_100").integer(1, 50);
        p.sphere_width_per_512 =
            field.get("sphere_width_per_512").integer(1, 512);
        p.snow_m = field.get("snow_m").integer(1, 16);
        return std::make_shared<const Landform>(TerrainOp::PolarCap, p);
    }
    if (op == "frozen_cover") {
        FrozenCover p;
        auto layer = field.get("layer").text();
        if (layer == "sheet") {
            field.object({"op", "layer", "depth_m", "sphere_temperature_lt_c"});
            p.sphere_temperature_lt_c =
                field.get("sphere_temperature_lt_c").number(-100, 100);
        } else if (layer == "thin")
            field.object({"op", "layer", "depth_m"});
        else
            fail(field.path + ".layer", "expected thin or sheet");
        p.depth_m = field.get("depth_m").integer(1, 16);
        return std::make_shared<const Landform>(
            layer == "sheet" ? TerrainOp::Sheet : TerrainOp::ThinIce, p);
    }
    if (op == "basin") {
        Basin p;
        p.enabled = true;
        field.object({"op", "coverage_min", "desert_temperature_gte_c",
                      "desert_humidity_lt", "desert_salt", "desert_chance",
                      "keep_sphere_pocket"});
        p.coverage_min =
            field.get("coverage_min")
                .integer(1, WorldWrap::RegionSize * WorldWrap::RegionSize);
        p.desert_temperature_gte_c =
            field.get("desert_temperature_gte_c").number(-100, 100);
        p.desert_humidity_lt = field.get("desert_humidity_lt").number(0, 1);
        p.desert_salt = field.get("desert_salt").uinteger(UINT32_MAX);
        p.desert_chance = field.get("desert_chance").number(0, 1);
        p.keep_sphere_pocket = field.get("keep_sphere_pocket").boolean();
        return std::make_shared<const Landform>(TerrainOp::Basin, p);
    }
    if (op == "distributary") {
        Distributary p;
        p.enabled = true;
        field.object({"op", "salt", "chance", "strength_min", "wide_min",
                      "guaranteed_min", "half_width_min", "outlets_min",
                      "mark_fork", "mark_inlets", "mark_mouths"});
        p.salt = field.get("salt").uinteger(UINT32_MAX);
        p.chance = field.get("chance").number(0, 1);
        p.strength_min = field.get("strength_min").number(0, 512);
        p.wide_min = field.get("wide_min").number(0, 512);
        p.guaranteed_min = field.get("guaranteed_min").number(p.wide_min, 512);
        p.half_width_min = field.get("half_width_min").number(6, 128);
        p.outlets_min = field.get("outlets_min").integer(0, 5);
        p.mark_fork = field.get("mark_fork").boolean();
        p.mark_inlets = field.get("mark_inlets").boolean();
        p.mark_mouths = field.get("mark_mouths").boolean();
        if (!p.mark_fork && !p.mark_inlets && !p.mark_mouths)
            fail(field.path, "missing fan label target");
        return std::make_shared<const Landform>(TerrainOp::Distributary, p);
    }
    if (op == "pocket") {
        Pocket p;
        p.enabled = true;
        field.object({"op", "salt", "chance", "saturation_gt", "min_radius",
                      "max_radius", "min_depth_m", "max_depth_m", "bank_m",
                      "lake_bank"});
        p.salt = field.get("salt").uinteger(UINT32_MAX);
        p.chance = field.get("chance").number(0, 1);
        p.saturation_gt = field.get("saturation_gt").number(0, 1);
        p.min_radius = field.get("min_radius").number(1, 10);
        p.max_radius = field.get("max_radius").number(1, 10);
        p.min_depth_m = field.get("min_depth_m").integer(1, 9);
        p.max_depth_m = field.get("max_depth_m").integer(1, 9);
        p.bank_m = field.get("bank_m").number(0, 11);
        p.lake_bank = field.get("lake_bank").boolean();
        if (p.min_radius > p.max_radius || p.min_depth_m > p.max_depth_m)
            fail(field.path, "invalid pocket range");
        return std::make_shared<const Landform>(TerrainOp::Pocket, p);
    }
    if (op == "mosaic") {
        Mosaic p;
        p.enabled = true;
        field.object({"op", "zone", "salt", "saturation_gt", "humidity_gt",
                      "strength_min", "strength_gt", "pool_gt", "edge_penalty",
                      "max_depth_m"});
        const auto zone = field.get("zone").text();
        if (zone != "core" && zone != "fringe")
            fail(field.path + ".zone", "expected core or fringe");
        p.salt = field.get("salt").uinteger(UINT32_MAX);
        p.saturation_gt = field.get("saturation_gt").number(0, 1);
        p.humidity_gt = field.get("humidity_gt").number(-1, 1);
        p.strength_min = field.get("strength_min").number(.01, 1);
        p.strength_gt = field.get("strength_gt").number(-1, 1);
        p.pool_gt = field.get("pool_gt").number(0, 1);
        p.edge_penalty = field.get("edge_penalty").number(0, 1);
        p.max_depth_m =
            field.get("max_depth_m").integer(1, zone == "core" ? 5 : 1);
        return std::make_shared<const Landform>(
            zone == "core" ? TerrainOp::MosaicCore : TerrainOp::MosaicFringe,
            p);
    }
    if (op == "bench") {
        Bench p;
        p.priority = field.get("priority").integer(-32768, 32767);
        p.salt = field.get("salt").uinteger(UINT32_MAX);
        p.chance = field.get("chance").number(0, 1);
        p.height_gt = field.get("height_gt").number(0, 1);
        p.height_lt = field.get("height_lt").number(0, 1);
        p.min_radius = field.get("min_radius").number(0.61, 1.5);
        p.max_radius = field.get("max_radius").number(0.61, 1.5);
        p.rise_m = field.get("rise_m").integer(0, 6);
        p.core = field.get("core").number(0, 1);
        p.warp = field.get("warp").number(0, 0.25);
        field.object({"op", "priority", "salt", "chance", "height_gt",
                      "height_lt", "min_radius", "max_radius", "rise_m", "core",
                      "warp"});
        if (p.height_gt >= p.height_lt || p.min_radius > p.max_radius ||
            p.core > .9)
            fail(field.path, "invalid bench range");
        return std::make_shared<const Landform>(TerrainOp::Bench, p);
    }
    if (op == "bowl") {
        Bowl p;
        p.priority = field.get("priority").integer(-32768, 32767);
        p.salt = field.get("salt").uinteger(UINT32_MAX);
        p.chance = field.get("chance").number(0, 1);
        p.fallback = field.get("fallback").boolean();
        p.min_radius = field.get("min_radius").number(0.1, 1.5);
        p.max_radius = field.get("max_radius").number(0.1, 1.5);
        p.min_depth_m = field.get("min_depth_m").integer(1, 16);
        p.max_depth_m = field.get("max_depth_m").integer(1, 16);
        p.rim_m = field.get("rim_m").integer(0, 4);
        p.floor_fraction = field.get("floor_fraction").number(0, 1);
        p.rim_start = field.get("rim_start").number(0, 1);
        p.rim_end = field.get("rim_end").number(0, 1);
        field.object({"op", "priority", "salt", "chance", "fallback",
                      "min_radius", "max_radius", "min_depth_m", "max_depth_m",
                      "rim_m", "floor_fraction", "rim_start", "rim_end"});
        if (p.min_radius > p.max_radius || p.min_depth_m > p.max_depth_m ||
            !(p.floor_fraction < p.rim_start && p.rim_start < p.rim_end &&
              p.rim_end < 1))
            fail(field.path, "invalid bowl range");
        return std::make_shared<const Landform>(TerrainOp::Bowl, p);
    }
    if (op == "pan") {
        Pan p;
        p.salt = field.get("salt").uinteger(UINT32_MAX);
        p.chance = field.get("chance").number(0, 1);
        p.humidity_lt = field.get("humidity_lt").number(0, 1);
        p.temperature_gt_c = field.get("temperature_gt_c").integer(-100, 100);
        p.drop_m = field.get("drop_m").integer(0, 16);
        p.edge_fade = field.get("edge_fade").number(0.05, 1);
        p.warp = field.get("warp").number(0, 0.06);
        p.depression_chance = field.get("depression_chance").number(0, 1);
        field.object({"op", "salt", "chance", "humidity_lt", "temperature_gt_c",
                      "drop_m", "edge_fade", "warp", "depression_chance"});

        return std::make_shared<const Landform>(TerrainOp::Pan, p);
    }
    if (op == "dome") {
        Dome p;
        p.salt = field.get("salt").uinteger(UINT32_MAX);
        p.chance = field.get("chance").number(0, 1);
        p.humidity_lt = field.get("humidity_lt").number(0, 1);
        p.min_half = field.get("min_half").number(3, 10);
        p.max_half = field.get("max_half").number(3, 10);
        p.edge_fade = field.get("edge_fade").number(0.05, 1);
        p.warp = field.get("warp").number(0, 0.14);
        p.min_lift_m = field.get("min_lift_m").integer(0, 30);
        p.max_lift_m = field.get("max_lift_m").integer(0, 30);
        p.ribs = field.get("ribs").number(0, 3.2);
        p.erosion = field.get("erosion").number(0, 4.8);
        p.shore_span = field.get("shore_span").number(0.1, 7);
        field.object({"op", "salt", "chance", "humidity_lt", "min_half",
                      "max_half", "edge_fade", "warp", "min_lift_m",
                      "max_lift_m", "ribs", "erosion", "shore_span"});
        if (p.min_half > p.max_half || p.min_lift_m > p.max_lift_m)
            fail(field.path, "invalid dome range");
        return std::make_shared<const Landform>(TerrainOp::Dome, p);
    }
    if (op == "cone") {
        Cone p;
        p.salt = field.get("salt").uinteger(UINT32_MAX);
        p.province_salt = field.get("province_salt").uinteger(UINT32_MAX);
        p.site_salt = field.get("site_salt").uinteger(UINT32_MAX);
        p.province_chance = field.get("province_chance").number(0, 1);
        p.cluster_gt = field.get("cluster_gt").number(0, 1);
        p.background_gt = field.get("background_gt").number(0, 1);
        p.min_radius = field.get("min_radius").number(32, 190);
        p.max_radius = field.get("max_radius").number(32, 190);
        p.min_vent = field.get("min_vent").number(2, 8);
        p.max_vent = field.get("max_vent").number(2, 8);
        p.low_m = field.get("low_m").integer(45, 75);
        p.low_max_m = field.get("low_max_m").integer(45, 75);
        p.medium_m = field.get("medium_m").integer(130, 190);
        p.medium_max_m = field.get("medium_max_m").integer(130, 190);
        p.high_m = field.get("high_m").integer(240, 320);
        p.high_max_m = field.get("high_max_m").integer(240, 320);
        p.flank_power = field.get("flank_power").number(2.2, 6);
        p.bowl_fraction = field.get("bowl_fraction").number(0.01, 0.3);
        p.lava_m = field.get("lava_m").integer(1, 7);
        p.basalt_fraction = field.get("basalt_fraction").number(0, 1);
        p.fill_bowl = field.get("fill_bowl").boolean();
        p.vent_heat = field.get("vent_heat").boolean();
        field.object({"op",
                      "salt",
                      "province_salt",
                      "site_salt",
                      "province_chance",
                      "cluster_gt",
                      "background_gt",
                      "min_radius",
                      "max_radius",
                      "min_vent",
                      "max_vent",
                      "low_m",
                      "low_max_m",
                      "medium_m",
                      "medium_max_m",
                      "high_m",
                      "high_max_m",
                      "flank_power",
                      "bowl_fraction",
                      "lava_m",
                      "basalt_fraction",
                      "fill_bowl",
                      "vent_heat"});
        if (p.min_radius > p.max_radius || p.min_vent > p.max_vent ||
            p.low_m > p.low_max_m || p.medium_m > p.medium_max_m ||
            p.high_m > p.high_max_m)
            fail(field.path, "invalid cone range");
        return std::make_shared<const Landform>(TerrainOp::Cone, p);
    }
    if (op == "strip") {
        Strip p;
        p.salt = field.get("salt").uinteger(UINT32_MAX);
        p.choice_salt = field.get("choice_salt").uinteger(UINT32_MAX);
        p.chance = field.get("chance").number(0, 1);
        p.min_members = field.get("min_members").integer(2, 5);
        p.max_members = field.get("max_members").integer(2, 5);
        p.min_drop_m = field.get("min_drop_m").integer(1, 256);
        p.depth_m = field.get("depth_m").integer(1, 20);
        p.bend = field.get("bend").number(0, 12);
        p.bend_span = field.get("bend_span").number(0, 14);
        p.floor_half = field.get("floor_half").number(1, 3);
        p.floor_span = field.get("floor_span").number(0, 2);
        p.wall = field.get("wall").number(1, 4);
        p.wall_span = field.get("wall_span").number(0, 3);
        p.prefer_plains = field.get("prefer_plains").boolean();
        field.object({"op", "salt", "choice_salt", "chance", "min_members",
                      "max_members", "min_drop_m", "depth_m", "bend",
                      "bend_span", "floor_half", "floor_span", "wall",
                      "wall_span", "prefer_plains"});
        if (p.min_members > p.max_members)
            fail(field.path, "invalid strip length");
        return std::make_shared<const Landform>(TerrainOp::Strip, p);
    }
    if (op == "ridge") {
        Ridge p;
        p.salt = field.get("salt").uinteger(UINT32_MAX);
        p.site_salt = field.get("site_salt").uinteger(UINT32_MAX);
        p.chance = field.get("chance").number(0, 1);
        p.jitter = field.get("jitter").number(0, 0.25);
        p.half_length = field.get("half_length").number(0.25, 0.92);
        p.length_span = field.get("length_span").number(0, 0.28);
        p.width = field.get("width").number(0.15, 0.47);
        p.max_rise_m = field.get("max_rise_m").integer(24, 256);
        p.taper = field.get("taper").number(1, 4);
        p.crest_power = field.get("crest_power").number(1, 4);
        p.shoulder = field.get("shoulder").number(0.05, 1);
        p.clearance = field.get("clearance").number(0, 0.93);
        p.overhang_start = field.get("overhang_start").number(0.25, 0.9);
        p.exclude_snowfields = field.get("exclude_snowfields").boolean();
        field.object({"op", "salt", "site_salt", "chance", "jitter",
                      "half_length", "length_span", "width", "max_rise_m",
                      "taper", "crest_power", "shoulder", "clearance",
                      "overhang_start", "exclude_snowfields"});

        return std::make_shared<const Landform>(TerrainOp::Ridge, p);
    }
    if (op == "ice_mass") {
        IceMass p;
        p.salt = field.get("salt").uinteger(UINT32_MAX);
        p.site_salt = field.get("site_salt").uinteger(UINT32_MAX);
        p.temperature_lt_c = field.get("temperature_lt_c").integer(-100, 100);
        p.coast_chance = field.get("coast_chance").number(0, 1);
        p.sea_chance = field.get("sea_chance").number(0, 1);
        p.land_chance = field.get("land_chance").number(0, 1);
        p.relief_bonus = field.get("relief_bonus").number(0, 1);
        p.relief_m = field.get("relief_m").integer(1, 500);
        p.min_extent = field.get("min_extent").number(32, 192);
        p.max_extent = field.get("max_extent").number(32, 192);
        p.mound_chance = field.get("mound_chance").number(0, 1);
        p.pointed_chance = field.get("pointed_chance").number(0, 1);
        p.min_rise_m = field.get("min_rise_m").integer(5, 30);
        p.max_rise_m = field.get("max_rise_m").integer(5, 30);
        p.min_bend = field.get("min_bend").number(0, 0.5);
        p.max_bend = field.get("max_bend").number(0, 0.5);
        p.ground_to_sea = field.get("ground_to_sea").boolean();
        field.object({"op", "salt", "site_salt", "temperature_lt_c",
                      "coast_chance", "sea_chance", "land_chance",
                      "relief_bonus", "relief_m", "min_extent", "max_extent",
                      "mound_chance", "pointed_chance", "min_rise_m",
                      "max_rise_m", "min_bend", "max_bend", "ground_to_sea"});
        if (p.min_extent > p.max_extent || p.min_rise_m > p.max_rise_m ||
            p.min_bend > p.max_bend || p.land_chance + p.relief_bonus > 1)
            fail(field.path, "invalid ice mass range");
        return std::make_shared<const Landform>(TerrainOp::IceMass, p);
    }
    fail(field.path + ".op", "unknown landform operation");
}
std::vector<EffectDefinition> effects(Field list, const std::string& owner) {
    std::vector<EffectDefinition> result;
    const auto count = list.count(MaxEffects);
    for (size_t i = 0; i < count; ++i) {
        result.push_back(effect(list.at(i), owner));
    }
    return result;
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

std::string atlasTextureKey(Field field) {
    auto value = field.text();
    if (value.empty() || value.size() > 128 ||
        value.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_.") !=
            value.npos ||
        value.front() == '.')
        fail(field.path, "expected texture key");
    return value;
}

AtlasViewDefinition atlasView(Field item, bool topDown) {
    item.object({"texture", "style", "pivot", "min_px", "max_px"});
    const bool texture = item.value.contains("texture");
    const bool style = item.value.contains("style");
    if (texture == style)
        fail(item.path, "expected exactly one of texture or style");
    AtlasViewDefinition view;
    if (texture) {
        view.source = AtlasViewSource::Texture;
        view.texture = atlasTextureKey(item.get("texture"));
    } else {
        view.source = AtlasViewSource::Procedural;
        auto styleField = item.get("style");
        auto name = styleField.text();
        if (name == "cave")
            view.style = ProceduralStyle::Cave;
        else if (name == "caldera") {
            if (!topDown) fail(styleField.path, "caldera is top_down only");
            view.style = ProceduralStyle::Caldera;
        } else if (name == "mountain_profile") {
            if (topDown) fail(styleField.path, "mountain_profile is side only");
            view.style = ProceduralStyle::MountainProfile;
        } else {
            fail(styleField.path, "unknown procedural style");
        }
    }
    if (item.value.contains("pivot")) {
        auto pivot = item.get("pivot");
        if (!pivot.value.is_array() || pivot.value.size() != 2)
            fail(pivot.path, "expected two normalized coordinates");
        auto coordinate = [](Field value) {
            double n = value.number(0, 1);
            return n;
        };
        view.pivotX = coordinate(pivot.at(0));
        view.pivotY = coordinate(pivot.at(1));
    }
    view.minPx = item.get("min_px").integer(1, MaxAtlasWidthPx);
    view.maxPx = item.get("max_px").integer(1, MaxAtlasWidthPx);
    if (view.minPx > view.maxPx)
        fail(item.path + ".max_px", "width bounds out of order");
    return view;
}

AtlasDefinition atlasDefinition(Field item) {
    item.object({"anchor", "priority", "layer", "top_down", "side"});
    AtlasDefinition atlas;
    if (item.value.contains("anchor")) {
        auto anchor = item.get("anchor");
        auto name = anchor.text();
        if (name == "owner")
            atlas.anchor = AtlasAnchor::Owner;
        else if (name == "region")
            atlas.anchor = AtlasAnchor::Region;
        else
            fail(anchor.path, "expected owner or region");
    }
    if (item.value.contains("priority"))
        atlas.priority =
            int16_t(item.get("priority").integer(INT16_MIN, INT16_MAX));
    if (item.value.contains("layer"))
        atlas.layer = int16_t(item.get("layer").integer(INT16_MIN, INT16_MAX));
    if (item.value.contains("top_down"))
        atlas.topDown = atlasView(item.get("top_down"), true);
    if (item.value.contains("side"))
        atlas.side = atlasView(item.get("side"), false);
    if (!atlas.topDown && !atlas.side)
        fail(item.path, "expected top_down or side");
    return atlas;
}
}  // namespace

Definition parse(std::string file, std::string_view source) {
    Definition d{};
    d.file = file;
    d.key = "<unknown>";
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
                    "terrain_role", "label", "display_order", "placement",
                    "soil_effects", "effects", "noise_fields", "landform",
                    "atlas", "cave_entrance"});
        if (root.contains("cave_entrance")) {
            doc.object({"schema_version", "id", "kind", "label", "atlas",
                        "cave_entrance"});
            const auto e = doc.get("cave_entrance");
            e.object({"shape", "weight", "half_width", "height", "length"});
            auto name = e.get("shape").text();
            MouthShape shape;
            if (name == "steps")
                shape = MouthShape::Steps;
            else if (name == "hillside")
                shape = MouthShape::Hillside;
            else if (name == "fissure")
                shape = MouthShape::Fissure;
            else
                fail(e.path + ".shape", "unknown cave entrance");
            d.entrance = CaveEntrance{shape, e.get("weight").integer(1, 1000),
                                      e.get("half_width").number(1.25, 5),
                                      e.get("height").integer(4, 12),
                                      e.get("length").integer(6, 28)};
        }
        if (root.contains("landform"))
            d.landform = landform(doc.get("landform"));
        d.key = doc.get("id").key();
        doc.get("schema_version").integer(1, 1);
        if (root.contains("label")) d.label = doc.get("label").text();
        if (root.contains("display_order"))
            d.displayOrder = doc.get("display_order").integer(0, 32767);
        if (root.contains("terrain_role")) {
            auto role = doc.get("terrain_role").text();
            if (root.contains("landform"))
                fail("$.terrain_role",
                     "landform already supplies an operation");
            if (role == "dunes")
                d.terrainRole = TerrainOp::Dunes;
            else if (role == "reef")
                d.terrainRole = TerrainOp::Reef;
            else if (role == "sandy_coast")
                d.terrainRole = TerrainOp::SandyCoast;
            else if (role == "forest_canopy")
                d.terrainRole = TerrainOp::ForestCanopy;
            else if (role == "frozen_ground")
                d.terrainRole = TerrainOp::FrozenGround;
            else
                fail("$.terrain_role", "unknown terrain role");
        }
        if (root.contains("tags")) d.tags = tags(doc.get("tags"));
        if (root.contains("materials"))
            d.materialSlots = materialSlots(doc.get("materials"));
        if (root.contains("atlas")) d.atlas = atlasDefinition(doc.get("atlas"));
        if (root.contains("placement")) {
            auto list = doc.get("placement");
            const auto count = list.count(2);
            for (size_t i = 0; i < count; ++i) {
                auto rule = placement(list.at(i));
                if (i && d.placement.front().topology == rule.topology)
                    fail(list.at(i).path + ".topology",
                         "ambiguous regional write");
                d.placement.push_back(std::move(rule));
            }
        }
        if (root.contains("soil_effects"))
            d.soilEffects = soilEffects(doc.get("soil_effects"), d.placement);
        if (root.contains("effects"))
            d.effects = effects(doc.get("effects"), d.key);
        if (!root.contains("placement") && d.materialSlots.empty() &&
            d.soilEffects.empty() && d.effects.empty() && !d.landform &&
            !d.entrance)
            fail("$.placement", "required");
        if (root.contains("noise_fields")) {
            auto fields = doc.get("noise_fields");
            const auto size = fields.count(16);
            for (size_t i = 0; i < size; ++i)
                d.noiseFields.push_back(noiseField(fields.at(i)));
        }
        // Freeze defaults before the authoring schema can evolve.
        root["kind"] = "feature";
        if (root.contains("placement"))
            for (auto& rule : root.at("placement")) {
                if (!rule.contains("priority")) rule["priority"] = 0;
                if (rule.at("strategy") != "per_region") {
                    if (!rule.contains("shape")) rule["shape"] = "square";
                    if (!rule.contains("write")) rule["write"] = "members";
                    if (!rule.contains("fallback")) rule["fallback"] = "none";
                }
                auto& footprint = rule["footprint"];
                for (auto name : {"halo_regions", "radius_regions"})
                    if (!footprint.contains(name)) footprint[name] = 0;
            }
        if (root.contains("effects"))
            for (auto& e : root.at("effects")) {
                if (!e.contains("priority")) e["priority"] = 0;
                if (!e.contains("channel")) e["channel"] = d.key;
                if (e.at("op") == "quality_floor" && !e.contains("ceiling"))
                    e["ceiling"] = 100;
                if (e.at("op") == "quality_sparse") {
                    if (!e.contains("divisor")) e["divisor"] = 2;
                    if (!e.contains("minimum")) e["minimum"] = 1;
                }
            }
        if (root.contains("noise_fields"))
            for (auto& field : root.at("noise_fields")) {
                if (!field.contains("seed_salt")) field["seed_salt"] = 0;
                if (field.at("sampler").get<std::string>().starts_with(
                        "tileable") &&
                    !field.contains("seed_offset"))
                    field["seed_offset"] = {{"x", 0}, {"z", 0}};
            }
        // Presentation art is outside generation identity and save snapshots.
        root.erase("atlas");
        d.snapshot = root.dump();
        return d;
    } catch (const std::exception& e) {
        throw std::runtime_error(file + " [" + d.key + "] " + e.what());
    }
}
}  // namespace features
