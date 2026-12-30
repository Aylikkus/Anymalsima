#pragma once

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

#include "definition.hpp"
#include "set.hpp"

struct Region;
class IAssets;

namespace features {
using Id = uint16_t;
using TagId = uint16_t;

// IDs index keys in lexical order. They are local to this catalog.
struct BoundNoise {
    Id field;
    NoiseRange range;
};

struct Roll {
    uint32_t salt;
    double below;
};

struct Rule {
    Id writer;
    std::optional<Id> prerequisite;
    Footprint footprint;
    Predicate when;
    std::shared_ptr<const Spatial> spatial;
    std::optional<BoundNoise> noise;
    std::optional<Roll> roll;
    std::vector<Id> clearFeatures;
    std::optional<VegetationType> vegetationWrite;
    bool exclude = false;

    // Tests local fields only. Membership reads belong to the stage executor.
    bool matchesFields(const Region& region, bool ocean) const;
};

struct SoilEffect {
    SoilOperation operation;
    uint8_t blockId;
    double weightAbove;
    std::optional<WorldShape> topology;
};

struct FeatureMaterial {
    MaterialRole role;
    uint8_t blockId;
};

struct WorldMaterials {
    uint8_t frozenWaterBlock = 0;
    uint8_t snowDepositBlock = 0;
};

struct Catalog {
    static constexpr auto TypeName = "features";
    std::vector<std::string> snapshot;
    std::vector<std::pair<std::string, uint64_t>> dependencies;
    std::vector<std::string> keys;
    std::vector<Reference> references;
    std::vector<NoiseField> noiseFields;
    // Tag names are sorted; IDs index this vector.
    std::vector<std::string> tagKeys;
    // Indexed by feature ID; sorted tag IDs.
    std::vector<std::vector<TagId>> featureTags;
    // Indexed by tag ID; ascending feature IDs.
    std::vector<std::vector<Id>> tagFeatures;
    // Indexed by feature ID, in authored operation order.
    std::vector<std::vector<SoilEffect>> soilEffects;
    // Indexed by feature ID; sorted by role.
    std::vector<std::vector<FeatureMaterial>> materials;
    std::optional<WorldMaterials> worldMaterials;
    // Indexed by stage, then in execution order.
    std::array<std::vector<Rule>, StageCount> torus;
    std::array<std::vector<Rule>, StageCount> sphere;

    std::optional<TagId> findTag(std::string_view key) const;
    bool hasTag(Id feature, TagId tag) const;
    std::span<const Id> taggedFeatures(TagId tag) const;
    uint8_t materialBlock(Id feature, MaterialRole role) const;
};

std::shared_ptr<const Catalog> compile(std::vector<Definition> definitions,
                                       const IAssets* assets = nullptr);
}  // namespace features
