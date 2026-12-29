#include "catalog.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <tuple>

#include "core/assets_api.hpp"
#include "items/block.hpp"
#include "items/material.hpp"
#include "world/generation/region.hpp"

namespace features {
std::optional<TagId> Catalog::findTag(std::string_view key) const {
    auto it =
        std::lower_bound(tagKeys.begin(), tagKeys.end(), key,
                         [](const std::string& value, std::string_view target) {
                             return std::string_view(value) < target;
                         });
    if (it == tagKeys.end() || std::string_view(*it) != key)
        return std::nullopt;
    return TagId(it - tagKeys.begin());
}

bool Catalog::hasTag(Id feature, TagId tag) const {
    if (feature >= featureTags.size()) return false;
    const auto& tags = featureTags[feature];
    return std::binary_search(tags.begin(), tags.end(), tag);
}

std::span<const Id> Catalog::taggedFeatures(TagId tag) const {
    if (tag >= tagFeatures.size()) return {};
    return tagFeatures[tag];
}

bool Rule::matchesFields(const Region& region, bool ocean) const {
    return (!when.land || when.land->test(size_t(region.land))) &&
           (!when.waterDistance ||
            region.water_distance == *when.waterDistance) &&
           (!when.temperatureAbove ||
            (when.inclusiveLower
                 ? region.temperature_c >= *when.temperatureAbove
                 : region.temperature_c > *when.temperatureAbove)) &&
           (!when.temperatureBelow ||
            region.temperature_c < *when.temperatureBelow) &&
           (!when.vegetation ||
            when.vegetation->test(size_t(region.vegetation))) &&
           (!when.humidityAbove || region.humidity > *when.humidityAbove) &&
           (!when.humidityBelow || region.humidity < *when.humidityBelow) &&
           (!when.ocean || ocean == *when.ocean);
}

namespace {
[[noreturn]] void error(const Definition& d, const std::string& field,
                        const std::string& reason) {
    throw std::runtime_error(d.file + " [" + d.key + "] $." + field + ": " +
                             reason);
}

std::vector<SoilEffect> bindSoil(const Definition& d, const IAssets* assets) {
    std::vector<SoilEffect> effects;
    for (const auto& effect : d.soilEffects) {
        auto reject = [&](const std::string& reason) {
            error(d,
                  "soil_effects[" + std::to_string(effects.size()) + "].block",
                  effect.block + ": " + reason);
        };
        if (!assets || !assets->hasStorage<Block>())
            reject("missing block registry");
        const auto& blocks = assets->getStorage<Block>();
        if (!blocks.indexByName.contains(effect.block)) reject("unknown block");
        const auto& block = blocks.get(effect.block);
        if (!block.id ||
            block.renderCategory != BlockRenderCategory::TERRAIN_ROCK ||
            block.properties.natural_growth || block.properties.flammable ||
            block.properties.opacity != 15 || block.thermal || block.light ||
            block.iceStrength ||
            std::ranges::find(block.target_tags, "rock") ==
                block.target_tags.end())
            reject("expected inert opaque terrain rock with rock tag");
        if (!assets->hasStorage<Material>() ||
            !assets->getStorage<Material>().indexByName.contains(
                block.material))
            reject("missing material " + block.material);
        effects.push_back(
            {effect.operation, block.id, effect.weightAbove, effect.topology});
    }
    return effects;
}

using FieldIds = std::map<std::string, Id>;

FieldIds bindFields(Catalog& catalog,
                    const std::vector<Definition>& definitions) {
    FieldIds ids;
    for (const auto& d : definitions) {
        for (size_t i = 0; i < d.noiseFields.size(); ++i) {
            const auto& field = d.noiseFields[i];
            auto path = "noise_fields[" + std::to_string(i) + "].id";
            if (ids.size() > std::numeric_limits<Id>::max())
                error(d, path, "noise capacity exceeded");
            if (!ids.emplace(field.key, Id(ids.size())).second)
                error(d, path, "duplicate noise field " + field.key);
            catalog.noiseFields.push_back(field.field);
        }
    }
    return ids;
}

bool torusNoise(const NoiseField& field) {
    return std::holds_alternative<TorusNoise>(field) ||
           std::holds_alternative<TorusValueNoise>(field);
}

using StageSchedule = std::array<std::vector<Rule>, StageCount>;

std::vector<Rule>& stageRules(StageSchedule& schedule, Stage stage) {
    return schedule[size_t(stage)];
}

StageSchedule schedule(const std::vector<Definition>& definitions,
                       const Catalog& catalog, const FieldIds& fields,
                       WorldShape shape) {
    const auto& keys = catalog.keys;
    std::vector<const Placement*> writers(keys.size());
    std::vector<Id> order;
    for (size_t i = 0; i < keys.size(); ++i) {
        for (const auto& p : definitions[i].placement) {
            if (p.topology != shape) continue;
            writers[i] = &p;
            order.push_back(Id(i));
        }
    }
    auto placementPath = [&](Id id, const char* field) {
        const auto& d = definitions[id];
        auto index = writers[id] - d.placement.data();
        return "placement[" + std::to_string(index) + "]." + field;
    };
    auto reject = [&](Id id, const std::string& reason) {
        const auto& d = definitions[id];
        error(d,
              placementPath(id, writers[id]->exclude ? "excludes_feature"
                                                     : "requires_feature"),
              reason + " " + *writers[id]->requiresFeature);
    };
    std::vector<std::optional<Id>> reads(keys.size());
    for (Id id : order) {
        const auto& key = writers[id]->requiresFeature;
        if (!key) continue;
        auto it = std::lower_bound(keys.begin(), keys.end(), *key);
        if (it == keys.end() || *it != *key) reject(id, "unknown feature");
        auto target = Id(it - keys.begin());
        if (!writers[target]) reject(id, "no writer on this topology for");
        reads[id] = target;
    }

    // Walk single-prerequisite chains iteratively, even for very deep mods.
    enum class State { New, Visiting, Done };
    std::vector<State> state(keys.size());
    for (Id start : order) {
        std::optional<Id> current = start;
        while (current && state[*current] == State::New) {
            state[*current] = State::Visiting;
            current = reads[*current];
        }
        if (current && state[*current] == State::Visiting)
            reject(*current, "cycle through");
        current = start;
        while (current && state[*current] == State::Visiting) {
            state[*current] = State::Done;
            current = reads[*current];
        }
    }

    std::vector<std::optional<Id>> clears(keys.size());
    for (Id id : order) {
        const auto& key = writers[id]->clearsFeature;
        if (!key) continue;
        auto rejectClear = [&](const std::string& reason) {
            error(definitions[id], placementPath(id, "clears_feature"),
                  reason + " " + *key);
        };
        auto it = std::lower_bound(keys.begin(), keys.end(), *key);
        if (it == keys.end() || *it != *key) rejectClear("unknown feature");
        auto target = Id(it - keys.begin());
        if (!writers[target]) rejectClear("no writer on this topology for");
        if (writers[target]->stage >= writers[id]->stage)
            rejectClear("target must be written in an earlier stage:");
        clears[id] = target;
    }

    auto orderKey = [&](Id id) {
        return std::tie(writers[id]->stage, writers[id]->priority, id);
    };
    auto before = [&](Id a, Id b) { return orderKey(a) < orderKey(b); };
    StageSchedule result{};
    for (Id id : order) {
        if (reads[id] && !before(*reads[id], id)) reject(id, "forward read of");
        const auto& writer = *writers[id];
        Rule rule{};
        rule.writer = id;
        rule.prerequisite = reads[id];
        rule.when = writer.when;
        rule.exclude = writer.exclude;
        rule.clearVegetation = writer.clearVegetation;
        rule.clearFeature = clears[id];
        if (writer.roll)
            rule.roll = Roll{writer.roll->salt, writer.roll->below};
        if (writer.noise) {
            const auto& d = definitions[id];
            auto path = placementPath(id, "noise.id");
            const auto& condition = *writer.noise;
            auto it = fields.find(condition.key);
            if (it == fields.end())
                error(d, path, "unknown noise field " + condition.key);
            if (torusNoise(catalog.noiseFields[it->second]) !=
                (shape == WorldShape::Torus))
                error(d, path,
                      "incompatible sampler topology for " + condition.key);
            rule.noise = BoundNoise{it->second, condition.range};
        }
        auto& rules = stageRules(result, writer.stage);
        rules.push_back(rule);
    }
    for (auto& rules : result)
        std::ranges::sort(rules, [&](const Rule& a, const Rule& b) {
            return before(a.writer, b.writer);
        });
    return result;
}
}  // namespace

std::shared_ptr<const Catalog> compile(std::vector<Definition> definitions,
                                       const IAssets* assets) {
    std::ranges::sort(definitions, {}, [](const Definition& d) {
        return std::tie(d.key, d.file);
    });
    auto result = std::make_shared<Catalog>();
    for (const auto& d : definitions) {
        if (!result->keys.empty() && result->keys.back() == d.key)
            error(d, "id", "duplicate feature");
        if (result->keys.size() > std::numeric_limits<Id>::max())
            error(d, "id", "feature ID capacity exceeded");
        result->keys.push_back(d.key);
    }
    std::set<std::string> uniqueTags;
    for (const auto& d : definitions)
        for (const auto& tag : d.tags) uniqueTags.insert(tag);
    if (uniqueTags.size() > std::numeric_limits<TagId>::max())
        error(definitions.front(), "tags", "tag capacity exceeded");
    result->tagKeys.assign(uniqueTags.begin(), uniqueTags.end());
    result->featureTags.resize(definitions.size());
    result->tagFeatures.resize(result->tagKeys.size());
    for (size_t i = 0; i < definitions.size(); ++i) {
        for (const auto& tag : definitions[i].tags) {
            auto it = std::lower_bound(result->tagKeys.begin(),
                                       result->tagKeys.end(), tag);
            result->featureTags[i].push_back(
                TagId(it - result->tagKeys.begin()));
        }
        auto& tags = result->featureTags[i];
        std::ranges::sort(tags);
        for (TagId tag : tags) result->tagFeatures[tag].push_back(Id(i));
    }
    for (const auto& d : definitions)
        result->soilEffects.push_back(bindSoil(d, assets));
    auto fields = bindFields(*result, definitions);
    result->torus = schedule(definitions, *result, fields, WorldShape::Torus);
    result->sphere =
        schedule(definitions, *result, fields, WorldShape::SphereOctahedral);
    return result;
}
}  // namespace features
