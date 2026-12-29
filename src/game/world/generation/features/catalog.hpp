#pragma once

#include <memory>

#include "definition.hpp"

struct Region;
class IAssets;

namespace features {
using Id = uint16_t;

// IDs index keys in lexical order. They are local to this catalog.
struct BoundNoise {
    Id field;
    NoiseRange range;
};

struct Rule {
    Id writer;
    std::optional<Id> prerequisite;
    Predicate when;
    std::optional<BoundNoise> noise;
    bool exclude = false;
    bool clearVegetation = false;

    // Tests local fields only. Membership reads belong to the stage executor.
    bool matchesFields(const Region& region, bool ocean) const;
};

struct SoilEffect {
    SoilOperation operation;
    uint8_t blockId;
    double weightAbove;
    std::optional<WorldShape> topology;
};

struct Catalog {
    static constexpr auto TypeName = "features";
    std::vector<std::string> keys;
    std::vector<NoiseField> noiseFields;
    // Indexed by feature ID, in authored operation order.
    std::vector<std::vector<SoilEffect>> soilEffects;
    std::vector<Rule> torus;
    std::vector<Rule> sphere;
};

std::shared_ptr<const Catalog> compile(std::vector<Definition> definitions,
                                       const IAssets* assets = nullptr);
}  // namespace features
