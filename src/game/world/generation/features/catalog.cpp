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
#include "spatial.hpp"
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

uint8_t Catalog::materialBlock(Id feature, MaterialRole role) const {
    if (feature >= materials.size()) return 0;
    for (const auto& material : materials[feature])
        if (material.role == role) return material.blockId;
    return 0;
}

bool Predicate::reads(Test field) const {
    return test == field ||
           std::ranges::any_of(children, [&](const Predicate& child) {
               return child.reads(field);
           });
}

namespace {
[[noreturn]] void error(const Definition& d, const std::string& field,
                        const std::string& reason) {
    throw std::runtime_error(d.file + " [" + d.key + "] $." + field + ": " +
                             reason);
}

const Block& resolveBlock(const Definition& d, const std::string& path,
                          const std::string& key, const IAssets* assets) {
    auto reject = [&](const std::string& reason) {
        error(d, path, key + ": " + reason);
    };
    if (!assets || !assets->hasStorage<Block>())
        reject("missing block registry");
    const auto& blocks = assets->getStorage<Block>();
    if (!blocks.indexByName.contains(key)) reject("unknown block");
    const auto& block = blocks.get(key);
    if (!assets->hasStorage<Material>() ||
        !assets->getStorage<Material>().indexByName.contains(block.material))
        reject("missing material " + block.material);
    return block;
}

bool inertBlock(const Block& block) {
    return block.id && !block.properties.natural_growth &&
           !block.properties.flammable && block.properties.opacity == 15 &&
           !block.thermal && !block.light && !block.iceStrength;
}

bool hasRockTag(const Block& block) {
    return std::ranges::find(block.target_tags, "rock") !=
           block.target_tags.end();
}

std::string_view materialRoleKey(MaterialRole role) {
    switch (role) {
        case MaterialRole::Ash:
            return "ash";
        case MaterialRole::Basalt:
            return "basalt";
        case MaterialRole::VolcanicVent:
            return "volcanic_vent";
        case MaterialRole::SaltCrust:
            return "salt_crust";
        case MaterialRole::Permafrost:
            return "permafrost";
        case MaterialRole::Glacier:
            return "glacier";
    }
    return "unknown";
}

std::string_view worldMaterialRoleKey(WorldMaterialRole role) {
    switch (role) {
        case WorldMaterialRole::FrozenWater:
            return "frozen_water";
        case WorldMaterialRole::SnowDeposit:
            return "snow_deposit";
    }
    return "unknown";
}

uint8_t validateFeatureMaterial(const Definition& d, const std::string& path,
                                const std::string& key, MaterialRole role,
                                const IAssets* assets) {
    const auto& block = resolveBlock(d, path, key, assets);
    auto reject = [&](const std::string& reason) {
        error(d, path, key + ": " + reason);
    };
    switch (role) {
        case MaterialRole::Ash:
            if (!inertBlock(block) ||
                block.renderCategory != BlockRenderCategory::TERRAIN_SOIL)
                reject("expected inert opaque terrain soil");
            break;
        case MaterialRole::Basalt:
        case MaterialRole::SaltCrust:
        case MaterialRole::Permafrost:
            if (!inertBlock(block) ||
                block.renderCategory != BlockRenderCategory::TERRAIN_ROCK ||
                !hasRockTag(block))
                reject("expected inert opaque terrain rock with rock tag");
            break;
        case MaterialRole::VolcanicVent:
            if (block.renderCategory != BlockRenderCategory::TERRAIN_ROCK ||
                !block.thermal || !block.thermal->emits() ||
                block.properties.natural_growth || block.properties.flammable ||
                block.properties.opacity != 15 || block.light ||
                block.iceStrength)
                reject("expected opaque emitting thermal vent rock");
            break;
        case MaterialRole::Glacier:
            if (!block.id ||
                block.renderCategory != BlockRenderCategory::TERRAIN_ROCK ||
                !block.iceStrength || block.thermal || block.light ||
                block.properties.natural_growth || block.properties.flammable ||
                block.properties.opacity != 15)
                reject("expected opaque terrain ice with ice strength");
            break;
    }
    return block.id;
}

void validateFootprints(const Definition& d) {
    for (size_t i = 0; i < d.placement.size(); ++i) {
        const auto& fp = d.placement[i].footprint;
        const auto path = "placement[" + std::to_string(i) + "].footprint.";
        if (fp.radiusRegions > MaxFootprintRadiusRegions)
            error(d, path + "radius_regions",
                  "footprint radius exceeds " +
                      std::to_string(MaxFootprintRadiusRegions) + " regions");
        if (fp.haloRegions > MaxHaloRadiusRegions)
            error(d, path + "halo_regions",
                  "halo radius exceeds " +
                      std::to_string(MaxHaloRadiusRegions) + " regions");
    }
}

std::vector<SoilEffect> bindSoil(const Definition& d, const IAssets* assets) {
    std::vector<SoilEffect> effects;
    for (const auto& effect : d.soilEffects) {
        const auto path =
            "soil_effects[" + std::to_string(effects.size()) + "].block";
        const auto& block = resolveBlock(d, path, effect.block, assets);
        if (!inertBlock(block) ||
            block.renderCategory != BlockRenderCategory::TERRAIN_ROCK ||
            !hasRockTag(block))
            error(d, path,
                  effect.block +
                      ": expected inert opaque terrain rock with "
                      "rock tag");
        effects.push_back(
            {effect.operation, block.id, effect.weightAbove, effect.topology});
    }
    return effects;
}

std::vector<FeatureMaterial> bindMaterials(const Definition& d,
                                           const IAssets* assets) {
    std::vector<FeatureMaterial> materials;
    std::array<bool, MaterialRoleCount> seen{};
    for (const auto& slot : d.materialSlots) {
        const auto roleName = materialRoleKey(slot.role);
        const auto path = "materials." + std::string(roleName);
        if (seen[size_t(slot.role)]) error(d, path, "duplicate material role");
        seen[size_t(slot.role)] = true;
        const auto id =
            validateFeatureMaterial(d, path, slot.block, slot.role, assets);
        materials.push_back({slot.role, id});
    }
    std::ranges::sort(materials, {}, &FeatureMaterial::role);
    return materials;
}

WorldMaterials bindWorldMaterials(const Definition& d, const IAssets* assets) {
    std::array<uint8_t, WorldMaterialRoleCount> blocks{};
    std::array<bool, WorldMaterialRoleCount> seen{};
    for (const auto& slot : d.worldMaterialSlots) {
        const auto roleName = worldMaterialRoleKey(slot.role);
        const auto path = "materials." + std::string(roleName);
        if (seen[size_t(slot.role)]) error(d, path, "duplicate material role");
        seen[size_t(slot.role)] = true;
        const auto& block = resolveBlock(d, path, slot.block, assets);
        auto reject = [&](const std::string& reason) {
            error(d, path, slot.block + ": " + reason);
        };
        if (slot.role == WorldMaterialRole::FrozenWater) {
            if (!block.id ||
                block.renderCategory != BlockRenderCategory::TERRAIN_ROCK ||
                !block.iceStrength || block.thermal || block.light ||
                block.properties.natural_growth || block.properties.flammable ||
                block.properties.opacity != 15)
                reject("expected opaque terrain ice with ice strength");
        } else {
            if (!inertBlock(block) ||
                (block.renderCategory != BlockRenderCategory::TERRAIN_ROCK &&
                 block.renderCategory != BlockRenderCategory::TERRAIN_SOIL))
                reject("expected inert opaque terrain solid");
        }
        blocks[size_t(slot.role)] = block.id;
    }
    if (!seen[size_t(WorldMaterialRole::FrozenWater)])
        error(d, "materials.frozen_water", "required");
    if (!seen[size_t(WorldMaterialRole::SnowDeposit)])
        error(d, "materials.snow_deposit", "required");
    return {blocks[size_t(WorldMaterialRole::FrozenWater)],
            blocks[size_t(WorldMaterialRole::SnowDeposit)]};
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
    auto placementPath = [&](Id id, std::string_view field) {
        const auto& d = definitions[id];
        auto index = writers[id] - d.placement.data();
        return "placement[" + std::to_string(index) + "]." + std::string(field);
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

    std::vector<std::vector<Id>> clears(keys.size());
    for (Id id : order) {
        const auto& targets = writers[id]->clearsFeatures;
        if (targets.size() > size_t(MaxClearedFeatures))
            error(definitions[id], placementPath(id, "clears_features"),
                  "expected at most " + std::to_string(MaxClearedFeatures) +
                      " cleared features");
        for (size_t i = 0; i < targets.size(); ++i) {
            const auto& key = targets[i];
            auto rejectClear = [&](const std::string& reason) {
                error(definitions[id],
                      placementPath(
                          id, "clears_features[" + std::to_string(i) + "]"),
                      reason + " " + key);
            };
            auto it = std::lower_bound(keys.begin(), keys.end(), key);
            if (it == keys.end() || *it != key) rejectClear("unknown feature");
            auto target = Id(it - keys.begin());
            if (target == id) rejectClear("cannot clear itself:");
            if (!writers[target]) rejectClear("no writer on this topology for");
            if (std::ranges::find(clears[id], target) != clears[id].end())
                rejectClear("duplicate feature clear:");
            if (writers[target]->stage >= writers[id]->stage)
                rejectClear("target must be written in an earlier stage:");
            clears[id].push_back(target);
        }
    }

    for (Id id : order) {
        if (!reads[id]) continue;
        for (Id other : order) {
            if (other == id || writers[other]->stage != writers[id]->stage)
                continue;
            if (std::ranges::find(clears[other], *reads[id]) ==
                clears[other].end())
                continue;
            error(
                definitions[id],
                placementPath(id, writers[id]->exclude ? "excludes_feature"
                                                       : "requires_feature"),
                "reads feature cleared in the same stage: " + keys[*reads[id]]);
        }
    }

    auto orderKey = [&](Id id) {
        return std::tie(writers[id]->stage, writers[id]->priority, id);
    };
    auto before = [&](Id a, Id b) { return orderKey(a) < orderKey(b); };
    // A vegetation read must see every same-stage vegetation write. Allowing
    // a reader before a writer would make the result depend on an accidental
    // priority or lexical ordering rather than the declared stage sequence.
    for (Id id : order) {
        const auto& spec = writers[id]->spatial;
        std::string_view path = "when";
        bool vegetation = writers[id]->when.reads(Test::Vegetation);
        if (!vegetation && spec && spec->excludeIf &&
            spec->excludeIf->reads(Test::Vegetation)) {
            vegetation = true;
            path = "exclude_if";
        }
        if (!vegetation) continue;
        for (Id other : order) {
            if (other == id || !writers[other]->vegetationWrite ||
                writers[other]->stage != writers[id]->stage)
                continue;
            if (!before(other, id))
                error(definitions[id], placementPath(id, path),
                      "vegetation read before write in the same stage: " +
                          keys[other]);
        }
    }
    StageSchedule result{};
    for (Id id : order) {
        if (reads[id] && !before(*reads[id], id)) reject(id, "forward read of");
        const auto& writer = *writers[id];
        Rule rule{};
        rule.writer = id;
        rule.prerequisite = reads[id];
        rule.footprint = writer.footprint;
        rule.when = writer.when;
        std::string_view path = "when";
        auto bind = [&](auto&& visit, Predicate& p, bool neighbor) -> void {
            auto invalid = [&](std::string reason) {
                error(definitions[id], placementPath(id, path),
                      reason + " " + p.key);
            };
            if (p.test == Test::Feature) {
                auto it = std::ranges::lower_bound(keys, p.key);
                if (it == keys.end() || *it != p.key)
                    invalid("unknown feature");
                p.ids.push_back(Id(it - keys.begin()));
            } else if (p.test == Test::Tag) {
                auto tag = catalog.findTag(p.key);
                if (!tag) invalid("unknown tag");
                for (Id target : catalog.taggedFeatures(*tag))
                    if (writers[target]) p.ids.push_back(target);
                if (p.ids.empty()) invalid("no writer on this topology for");
            }
            for (Id target : p.ids) {
                if (!writers[target]) invalid("no writer on this topology for");
                if (path == "remove_when" && !neighbor &&
                    writers[target]->stage == writer.stage)
                    continue;
                if (!before(target, id) ||
                    (neighbor && writers[target]->stage == writer.stage))
                    invalid("forward read of");
                for (Id other : order)
                    if (other != id && writers[other]->stage == writer.stage &&
                        std::ranges::find(clears[other], target) !=
                            clears[other].end())
                        invalid("reads feature cleared in the same stage:");
            }
            for (auto& child : p.children)
                visit(visit, child, neighbor || p.test == Test::Neighbor);
        };
        bind(bind, rule.when, false);
        if (writer.spatial) {
            auto spec = std::make_shared<Spatial>(*writer.spatial);
            path = "exclude_if";
            if (spec->excludeIf) bind(bind, *spec->excludeIf, false);
            path = "remove_when";
            if (spec->removeWhen) bind(bind, *spec->removeWhen, false);
            rule.spatial = std::move(spec);
        }
        rule.exclude = writer.exclude;
        rule.vegetationWrite = writer.vegetationWrite;
        rule.clearFeatures = clears[id];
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
    std::vector<Definition> features;
    std::vector<Definition> worldMaterials;
    for (auto& d : definitions) {
        if (d.kind == DefinitionKind::WorldMaterials)
            worldMaterials.push_back(std::move(d));
        else
            features.push_back(std::move(d));
    }
    auto byKey = [](const Definition& a, const Definition& b) {
        return std::tie(a.key, a.file) < std::tie(b.key, b.file);
    };
    std::ranges::sort(features, byKey);
    std::ranges::sort(worldMaterials, byKey);
    if (worldMaterials.size() > 1)
        error(worldMaterials[1], "kind",
              "duplicate world materials definition");
    for (const auto& d : features) validateFootprints(d);
    auto result = std::make_shared<Catalog>();
    std::set<Token> tokens;
    for (const auto& d : features) {
        if (!result->keys.empty() && result->keys.back() == d.key)
            error(d, "id", "duplicate feature");
        if (result->keys.size() > std::numeric_limits<Id>::max())
            error(d, "id", "feature ID capacity exceeded");
        if (!tokens.insert(token(d.key)).second)
            error(d, "id", "feature token collision");
        result->references.emplace_back(d.key);
        result->keys.push_back(d.key);
    }
    std::set<std::string> uniqueTags;
    for (const auto& d : features)
        for (const auto& tag : d.tags) uniqueTags.insert(tag);
    if (uniqueTags.size() > std::numeric_limits<TagId>::max())
        error(features.front(), "tags", "tag capacity exceeded");
    result->tagKeys.assign(uniqueTags.begin(), uniqueTags.end());
    result->featureTags.resize(features.size());
    result->tagFeatures.resize(result->tagKeys.size());
    for (size_t i = 0; i < features.size(); ++i) {
        for (const auto& tag : features[i].tags) {
            auto it = std::lower_bound(result->tagKeys.begin(),
                                       result->tagKeys.end(), tag);
            result->featureTags[i].push_back(
                TagId(it - result->tagKeys.begin()));
        }
        auto& tags = result->featureTags[i];
        std::ranges::sort(tags);
        for (TagId tag : tags) result->tagFeatures[tag].push_back(Id(i));
    }
    for (const auto& d : features) {
        result->soilEffects.push_back(bindSoil(d, assets));
        result->materials.push_back(bindMaterials(d, assets));
    }
    if (!worldMaterials.empty())
        result->worldMaterials =
            bindWorldMaterials(worldMaterials.front(), assets);
    for (const auto& d : features) result->snapshot.push_back(d.snapshot);
    for (const auto& d : worldMaterials) result->snapshot.push_back(d.snapshot);
    if (assets) {
        for (auto type :
             {"blocks", "rocks", "soils", "ground_covers", "flora", "trees"})
            result->dependencies.emplace_back(type,
                                              assets->dataFingerprint(type));
    }
    auto fields = bindFields(*result, features);
    result->torus = schedule(features, *result, fields, WorldShape::Torus);
    result->sphere =
        schedule(features, *result, fields, WorldShape::SphereOctahedral);
    return result;
}
}  // namespace features
