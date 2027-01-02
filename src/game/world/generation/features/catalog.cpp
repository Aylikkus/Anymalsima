#include "catalog.hpp"

#include <algorithm>
#include <bit>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <tuple>

#include "context.hpp"
#include "core/assets_api.hpp"
#include "items/block.hpp"
#include "items/material.hpp"
#include "landform_program.hpp"
#include "spatial.hpp"
#include "world/generation/region.hpp"

namespace features {
const IceProfile& iceProfile(const Context* context) {
    return profiles(context).ice;
}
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

std::optional<Id> Catalog::findFeature(std::string_view key) const {
    auto it =
        std::lower_bound(keys.begin(), keys.end(), key,
                         [](const std::string& value, std::string_view target) {
                             return std::string_view(value) < target;
                         });
    if (it == keys.end() || std::string_view(*it) != key) return std::nullopt;
    return Id(it - keys.begin());
}

uint8_t Catalog::materialBlockForRegion(const Region& region,
                                        const Context* context,
                                        MaterialRole role) const {
    const auto index = size_t(role);
    if (index >= roleFeatures.size()) return 0;
    const auto& candidates = roleFeatures[index];
    for (Id id : candidates) {
        const auto& ref = references[id];
        const bool present =
            ref.operation != TerrainOp::None
                ? region.hasOperation(ref.operation)
                : context && context->pool.contains(region.features, ref);
        if (present) return materialBlock(id, role);
    }
    return candidates.size() == 1 ? materialBlock(candidates.front(), role) : 0;
}

uint8_t Catalog::materialBlockByRole(MaterialRole role) const {
    const auto index = size_t(role);
    if (index >= roleFeatures.size() || roleFeatures[index].empty()) return 0;
    uint8_t block = 0;
    for (Id id : roleFeatures[index]) {
        const auto value = materialBlock(id, role);
        if (!block)
            block = value;
        else if (block != value)
            return 0;  // ambiguous role binding for a global consumer
    }
    return block;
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
        std::string key;
        std::string path =
            "soil_effects[" + std::to_string(effects.size()) + "]";
        if (effect.block) {
            key = *effect.block;
            path += ".block";
        } else {
            path += ".role";
            const auto slot = std::ranges::find_if(
                d.materialSlots, [&](const MaterialSlotDefinition& material) {
                    return material.role == *effect.role;
                });
            if (slot == d.materialSlots.end())
                error(d, path, "material role is not bound");
            key = slot->block;
        }
        const auto& block = resolveBlock(d, path, key, assets);
        if (!inertBlock(block) ||
            block.renderCategory != BlockRenderCategory::TERRAIN_ROCK ||
            !hasRockTag(block))
            error(d, path,
                  key +
                      ": expected inert opaque terrain rock with "
                      "rock tag");
        effects.push_back(
            {effect.operation, block.id, effect.weightAbove, effect.topology});
    }
    return effects;
}

uint8_t effectBlock(const Definition& d, const EffectDefinition& effect,
                    size_t index, const IAssets* assets) {
    std::string key;
    std::string path = "effects[" + std::to_string(index) + "]";
    if (effect.block) {
        key = *effect.block;
        path += ".block";
    } else {
        path += ".role";
        const auto slot = std::ranges::find_if(
            d.materialSlots, [&](const MaterialSlotDefinition& material) {
                return material.role == *effect.role;
            });
        if (slot == d.materialSlots.end())
            error(d, path, "material role is not bound");
        key = slot->block;
    }
    const auto& block = resolveBlock(d, path, key, assets);
    if (!inertBlock(block) ||
        (block.renderCategory != BlockRenderCategory::TERRAIN_SOIL &&
         (block.renderCategory != BlockRenderCategory::TERRAIN_ROCK ||
          !hasRockTag(block))))
        error(d, path, key + ": expected inert opaque terrain solid");
    return block.id;
}

void compileEffects(const std::vector<Definition>& features, Catalog& catalog,
                    const IAssets* assets) {
    struct ChannelCandidate {
        std::string key;
        WeightEffect effect;
    };
    std::vector<ChannelCandidate> channels;
    for (size_t i = 0; i < features.size(); ++i) {
        const auto& d = features[i];
        for (size_t j = 0; j < d.effects.size(); ++j) {
            const auto& e = d.effects[j];
            if (e.operation != EffectOperation::RegionWeight) continue;
            if (!std::isfinite(e.fade) || !(e.fade > 0))
                error(d, "effects[" + std::to_string(j) + "].fade",
                      "expected positive distance");
            if (!std::isfinite(e.warp) || e.warp < 0)
                error(d, "effects[" + std::to_string(j) + "].warp",
                      "expected nonnegative distance");
            if (std::ranges::any_of(channels, [&](const auto& c) {
                    return c.key == e.channel;
                }))
                error(d, "effects[" + std::to_string(j) + "].channel",
                      "duplicate weight channel " + e.channel);
            channels.push_back(
                {e.channel, WeightEffect{Id(i), e.fade, e.warp, e.salt}});
        }
    }
    if (channels.size() > MaxWeightChannels)
        error(features.empty() ? Definition{} : features.front(), "effects",
              "weight channel capacity exceeded");
    std::ranges::sort(channels, {}, &ChannelCandidate::key);
    catalog.weightKeys.reserve(channels.size());
    catalog.weights.reserve(channels.size());
    std::map<std::string, uint8_t> channelIds;
    for (const auto& channel : channels) {
        channelIds.emplace(channel.key, uint8_t(catalog.weights.size()));
        catalog.weightKeys.push_back(channel.key);
        catalog.weights.push_back(channel.effect);
    }
    struct Entry {
        int16_t priority;
        size_t feature;
        size_t index;
    };
    std::vector<Entry> entries;
    for (size_t i = 0; i < features.size(); ++i)
        for (size_t j = 0; j < features[i].effects.size(); ++j)
            entries.push_back({features[i].effects[j].priority, i, j});
    std::ranges::sort(entries, [](const Entry& a, const Entry& b) {
        return std::tie(a.priority, a.feature, a.index) <
               std::tie(b.priority, b.feature, b.index);
    });
    for (const auto& entry : entries) {
        const auto& d = features[entry.feature];
        const auto& e = d.effects[entry.index];
        const auto path = "effects[" + std::to_string(entry.index) + "]";
        const auto channel = channelIds.find(e.channel);
        if (channel == channelIds.end())
            error(d, path + ".channel", "unknown weight channel " + e.channel);
        const uint8_t ch = channel->second;
        switch (e.operation) {
            case EffectOperation::RegionWeight:
                break;
            case EffectOperation::QualityFloor:
                catalog.qualityEffects.push_back({QualityKind::Floor, ch,
                                                  e.floor, e.ceiling, 0,
                                                  e.fraction, 0, 1, 0, 0});
                break;
            case EffectOperation::QualityCap:
                catalog.qualityEffects.push_back(
                    {QualityKind::Cap, ch, 0, 100, e.cap, 0, 0, 1, 0, 0});
                break;
            case EffectOperation::QualitySparse:
                catalog.qualityEffects.push_back(
                    {QualityKind::Sparse, ch, 0, 100, 0, 0, e.survivorGt,
                     e.divisor, e.minimum, e.salt});
                break;
            case EffectOperation::TreeDensity:
                catalog.treeEffects.push_back({ch, e.primary, e.secondary});
                break;
            case EffectOperation::FloraDensity:
                catalog.floraEffects.push_back({ch, e.primary, e.secondary});
                break;
            case EffectOperation::CoverDensity:
                catalog.coverEffects.push_back({ch, e.primary, e.secondary});
                break;
            case EffectOperation::SurfacePatch: {
                if (catalog.patches.size() >= MaxSurfacePatches)
                    error(d, path, "surface patch capacity exceeded");
                const uint8_t block = effectBlock(d, e, entry.index, assets);
                catalog.patches.push_back(
                    {ch, block, float(e.minWeight), e.broadScale, e.broadSalt,
                     e.broadWeight, e.detailSalt, e.detailWeight,
                     e.thresholdBase, e.thresholdSpan, e.bump, e.bumpScale,
                     e.bumpSalt, e.bumpGt});
                break;
            }
        }
    }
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
    if (d.landform && assets) {
        auto require = [&](MaterialRole role) {
            if (!seen[size_t(role)])
                error(d, "materials." + std::string(materialRoleKey(role)),
                      "required for landform");
        };
        if (d.landform->slot == TerrainOp::IceMass)
            require(MaterialRole::Glacier);
        if (d.landform->slot == TerrainOp::Cone) {
            require(MaterialRole::Basalt);
            require(MaterialRole::VolcanicVent);
        }
        if (d.landform->slot == TerrainOp::Pan)
            require(MaterialRole::SaltCrust);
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

AtlasView compileAtlasView(const Definition& d, const AtlasViewDefinition& view,
                           const std::string& path, const IAssets* assets) {
    AtlasView result;
    result.source = view.source;
    result.style = view.style;
    result.texture = view.texture;
    result.pivotX = view.pivotX;
    result.pivotY = view.pivotY;
    result.minPx = view.minPx;
    result.maxPx = view.maxPx;
    if (view.style == ProceduralStyle::Cave) {
        // A pale rim keeps the dark arch legible over forest and rock.
        static const auto icon = [] {
            auto image = std::make_shared<AtlasImage>();
            image->width = 16;
            image->height = 12;
            for (std::string_view row :
                 {"      ....      ", "    ..####..    ", "   .#++++++#.   ",
                  "  .#++==+++##.  ", "  .#+=####+=#.  ", " .#+=######+=#. ",
                  " .#+=######==#. ", ".#+=########==#.", ".#++##*#####==#.",
                  ".#==#***####==#.", " .############. ", "  ............  "})
                for (char c : row) {
                    const uint32_t rgba = c == '.'   ? 0xffedbcff
                                          : c == '#' ? 0x172032ff
                                          : c == '+' ? 0xbcaa87ff
                                          : c == '=' ? 0x74685eff
                                          : c == '*' ? 0x6befe3ff
                                                     : 0;
                    for (int n : {24, 16, 8, 0})
                        image->rgba.push_back(uint8_t(rgba >> n));
                }
            return image;
        }();
        result.source = AtlasViewSource::Texture;
        result.image = icon;
    } else if (view.source == AtlasViewSource::Texture) {
        if (!assets)
            error(d, path + ".texture",
                  view.texture + ": missing texture registry");
        if (!assets->hasTexture(view.texture))
            error(d, path + ".texture", view.texture + ": unknown texture");
        const TextureImage image = assets->textureImage(view.texture);
        if (image.size.x == 0 || image.size.y == 0)
            error(d, path + ".texture",
                  view.texture + ": invalid texture size");
        if (image.size.x > uint32_t(MaxAtlasTextureSide) ||
            image.size.y > uint32_t(MaxAtlasTextureSide))
            error(d, path + ".texture",
                  view.texture + ": texture exceeds " +
                      std::to_string(MaxAtlasTextureSide) + " pixels per side");
        const size_t bytes = size_t(image.size.x) * size_t(image.size.y) * 4;
        if (image.rgba.size() < bytes)
            error(d, path + ".texture",
                  view.texture + ": truncated texture pixels");
        auto pixels = std::make_shared<AtlasImage>();
        pixels->width = int(image.size.x);
        pixels->height = int(image.size.y);
        pixels->rgba.assign(image.rgba.begin(), image.rgba.begin() + bytes);
        result.image = std::move(pixels);
    }
    return result;
}

uint64_t atlasRevision(const std::vector<Definition>& features,
                       const Catalog& catalog) {
    uint64_t hash = 14695981039346656037ull;
    auto mix = [&](const void* data, size_t size) {
        const auto* bytes = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < size; ++i)
            hash = (hash ^ bytes[i]) * 1099511628211ull;
    };
    auto mixNumber = [&](const auto& value) { mix(&value, sizeof(value)); };
    bool any = false;
    for (size_t i = 0; i < catalog.atlases.size(); ++i) {
        if (!catalog.atlases[i]) continue;
        any = true;
        const auto& atlas = *catalog.atlases[i];
        mix(features[i].key.data(), features[i].key.size());
        mixNumber(uint8_t(atlas.anchor));
        mixNumber(atlas.priority);
        mixNumber(atlas.layer);
        auto mixView = [&](const std::optional<AtlasView>& view) {
            mixNumber(uint8_t(view ? 1 : 0));
            if (!view) return;
            mixNumber(uint8_t(view->source));
            mixNumber(uint8_t(view->style));
            mix(view->texture.data(), view->texture.size());
            mixNumber(view->pivotX);
            mixNumber(view->pivotY);
            mixNumber(view->minPx);
            mixNumber(view->maxPx);
            mixNumber(int32_t(view->image ? view->image->width : 0));
            mixNumber(int32_t(view->image ? view->image->height : 0));
            if (view->image)
                mix(view->image->rgba.data(), view->image->rgba.size());
        };
        mixView(atlas.topDown);
        mixView(atlas.side);
    }
    return any ? hash : 0;
}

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
        result->displayOrder.push_back(Id(result->keys.size()));
        result->labels.push_back(d.label);
        result->references.emplace_back(d.key);
        result->references.back().resolved = true;
        if (d.entrance)
            result->entrances.emplace_back(Id(result->keys.size()),
                                           *d.entrance);
        result->keys.push_back(d.key);
    }
    auto program = std::make_shared<LandformProgram>();
    // Partial headless catalogs without any landform pass retain the
    // context-free geometry defaults. A world catalog only selects installed
    // operations.
    const bool hasLandform =
        std::any_of(features.begin(), features.end(),
                    [](const Definition& d) { return d.landform != nullptr; });
    if (hasLandform) {
        program->ice.polar.enabled = false;
        program->ice.sheet.depth_m = 0;
    }
    program->basin.enabled = program->fan.enabled = false;
    program->pocket.enabled = program->core.enabled = program->fringe.enabled =
        false;
    program->bench.chance = program->bowl.chance = 0;
    program->bowl.fallback = false;
    program->pan.chance = program->pan.depression_chance =
        program->dome.chance = 0;
    program->cone.cluster_gt = program->cone.background_gt = 1;
    program->strip.chance = 0;
    program->ridge.chance = 0;
    program->ice_mass.coast_chance = program->ice_mass.sea_chance =
        program->ice_mass.land_chance = program->ice_mass.relief_bonus = 0;
    std::ranges::stable_sort(result->displayOrder, {},
                             [&](Id i) { return features[i].displayOrder; });
    for (size_t i = 0; i < features.size(); ++i) {
        const auto& d = features[i];
        auto slot = d.landform ? d.landform->slot : d.terrainRole;
        auto& ref = result->references[i];
        if (slot != TerrainOp::None) {
            auto& owner = result->owners[size_t(slot)];
            if (owner)
                error(d, d.landform ? "landform" : "terrain_role",
                      "conflicting operation owner");
            owner = Id(i);
            ref.operation = slot;
        }
        if (!d.landform) continue;
        if (const auto* local =
                std::get_if<LocalRelief>(&d.landform->parameters)) {
            if (d.placement.empty())
                error(d, "landform",
                      "local relief needs a new key and placement");
            if (program->local.size() >= 32)
                error(d, "landform", "too many local relief profiles");
            program->local.emplace_back(ref, *local);
            continue;
        }
        if (std::holds_alternative<FrozenCover>(d.landform->parameters)) {
            if (d.placement.empty())
                error(d, "placement", "frozen cover needs placement");
        } else if (!d.placement.empty())
            error(d, "landform", "ambiguous placement");
        switch (slot) {
            case TerrainOp::PolarCap:
                program->ice.polar = std::get<PolarCap>(d.landform->parameters);
                break;
            case TerrainOp::Sheet:
                program->ice.sheet =
                    std::get<FrozenCover>(d.landform->parameters);
                break;
            case TerrainOp::ThinIce:
                program->ice.thin =
                    std::get<FrozenCover>(d.landform->parameters);
                break;
            case TerrainOp::Basin:
                program->basin = std::get<Basin>(d.landform->parameters);
                break;
            case TerrainOp::Distributary:
                program->fan = std::get<Distributary>(d.landform->parameters);
                break;
            case TerrainOp::Pocket:
                program->pocket = std::get<Pocket>(d.landform->parameters);
                break;
            case TerrainOp::MosaicCore:
                program->core = std::get<Mosaic>(d.landform->parameters);
                break;
            case TerrainOp::MosaicFringe:
                program->fringe = std::get<Mosaic>(d.landform->parameters);
                break;
            case TerrainOp::Bench:
                program->bench = std::get<Bench>(d.landform->parameters);
                break;
            case TerrainOp::Bowl:
                program->bowl = std::get<Bowl>(d.landform->parameters);
                break;
            case TerrainOp::Pan:
                program->pan = std::get<Pan>(d.landform->parameters);
                break;
            case TerrainOp::Dome:
                program->dome = std::get<Dome>(d.landform->parameters);
                break;
            case TerrainOp::Cone:
                program->cone = std::get<Cone>(d.landform->parameters);
                break;
            case TerrainOp::Strip:
                program->strip = std::get<Strip>(d.landform->parameters);
                break;
            case TerrainOp::Ridge:
                program->ridge = std::get<Ridge>(d.landform->parameters);
                break;
            case TerrainOp::IceMass:
                program->ice_mass = std::get<IceMass>(d.landform->parameters);
                break;
            default:
                error(d, "landform", "unsupported operation");
        }
    }
    if (hasLandform || !worldMaterials.empty() || !program->local.empty())
        result->landforms = std::move(program);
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
    for (size_t i = 0; i < features.size(); ++i) {
        result->materials.push_back(bindMaterials(features[i], assets));
        result->soilEffects.push_back(bindSoil(features[i], assets));
        for (const auto& material : result->materials.back())
            result->roleFeatures[size_t(material.role)].push_back(Id(i));
    }
    compileEffects(features, *result, assets);
    result->atlases.reserve(features.size());
    for (const auto& d : features) {
        if (!d.atlas) {
            result->atlases.emplace_back(std::nullopt);
            continue;
        }
        FeatureAtlas atlas;
        atlas.anchor = d.atlas->anchor;
        atlas.priority = d.atlas->priority;
        atlas.layer = d.atlas->layer;
        if (d.atlas->topDown)
            atlas.topDown = compileAtlasView(d, *d.atlas->topDown,
                                             "atlas.top_down", assets);
        if (d.atlas->side)
            atlas.side =
                compileAtlasView(d, *d.atlas->side, "atlas.side", assets);
        result->atlases.push_back(std::move(atlas));
    }
    result->presentationRevision = atlasRevision(features, *result);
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
