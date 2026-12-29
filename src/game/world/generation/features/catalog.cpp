#include "catalog.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <stdexcept>
#include <tuple>

#include "core/assets_api.hpp"
#include "items/block.hpp"
#include "items/material.hpp"
#include "world/generation/region.hpp"

namespace features {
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
           (!when.vegetation || region.vegetation == *when.vegetation) &&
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

std::vector<Rule> schedule(const std::vector<Definition>& definitions,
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
    auto reject = [&](Id id, const std::string& reason) {
        const auto& d = definitions[id];
        auto index = writers[id] - d.placement.data();
        error(d,
              "placement[" + std::to_string(index) +
                  (writers[id]->exclude ? "].excludes_feature"
                                        : "].requires_feature"),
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

    auto before = [&](Id a, Id b) {
        return std::tie(writers[a]->priority, a) <
               std::tie(writers[b]->priority, b);
    };
    std::ranges::sort(order, before);
    std::vector<Rule> rules;
    rules.reserve(order.size());
    for (Id id : order) {
        if (reads[id] && !before(*reads[id], id)) reject(id, "forward read of");
        const auto& writer = *writers[id];
        Rule rule{id, reads[id],      writer.when,
                  {}, writer.exclude, writer.clearVegetation};
        if (writer.noise) {
            const auto& d = definitions[id];
            auto index = writers[id] - d.placement.data();
            auto path = "placement[" + std::to_string(index) + "].noise.id";
            const auto& condition = *writer.noise;
            auto it = fields.find(condition.key);
            if (it == fields.end())
                error(d, path, "unknown noise field " + condition.key);
            if (std::holds_alternative<TorusNoise>(
                    catalog.noiseFields[it->second]) !=
                (shape == WorldShape::Torus))
                error(d, path,
                      "incompatible sampler topology for " + condition.key);
            rule.noise = BoundNoise{it->second, condition.range};
        }
        rules.push_back(rule);
    }
    return rules;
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
    for (const auto& d : definitions)
        result->soilEffects.push_back(bindSoil(d, assets));
    auto fields = bindFields(*result, definitions);
    result->torus = schedule(definitions, *result, fields, WorldShape::Torus);
    result->sphere =
        schedule(definitions, *result, fields, WorldShape::SphereOctahedral);
    return result;
}
}  // namespace features
