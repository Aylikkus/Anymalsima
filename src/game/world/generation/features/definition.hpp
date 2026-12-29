#pragma once

#include <bitset>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "world/enums.hpp"

namespace features {
// Conjunction of independent tests on the candidate region.
struct Predicate {
    std::optional<std::bitset<8>> land;
    std::optional<int> waterDistance;
    std::optional<float> temperatureAbove;
    std::optional<float> temperatureBelow;
    std::optional<float> humidityBelow;
    std::optional<bool> ocean;
};

struct Placement {
    WorldShape topology;
    int16_t priority = 0;
    Predicate when;
    std::optional<std::string> requiresFeature;
};

enum class SoilOperation { ReplaceDrySurface, ReplaceSubstrate };

struct SoilEffectDefinition {
    SoilOperation operation;
    std::string block;
    double weightAbove;
    std::optional<WorldShape> topology;
};

struct Definition {
    std::string file;
    std::string key;
    std::vector<Placement> placement;
    std::vector<SoilEffectDefinition> soilEffects;
};

Definition parse(std::string file, std::string_view source);
}  // namespace features
