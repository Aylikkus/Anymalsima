#pragma once

#include <bitset>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "world/enums.hpp"

namespace features {
// Ordered placement barriers. Stage order is part of the runtime contract.
enum class Stage : uint8_t { Regional = 0, RareVegetation = 1 };

inline constexpr size_t StageCount = size_t(Stage::RareVegetation) + 1;
inline constexpr Stage LastStage = Stage::RareVegetation;

// Conjunction of independent tests on the candidate region.
struct Predicate {
    std::optional<std::bitset<8>> land;
    std::optional<int> waterDistance;
    std::optional<float> temperatureAbove;
    bool inclusiveLower = false;
    std::optional<float> temperatureBelow;
    std::optional<std::bitset<5>> vegetation;
    std::optional<float> humidityAbove;
    std::optional<float> humidityBelow;
    std::optional<bool> ocean;
};

struct RollDefinition {
    uint32_t salt;
    double below;
};

struct TorusNoise {
    float scaleRegions;
    float seedX = 0;
    float seedZ = 0;
};

struct SphereNoise {
    double frequency;
};

using NoiseField = std::variant<TorusNoise, SphereNoise>;

struct NoiseDefinition {
    std::string key;
    NoiseField field;
};

struct NoiseRange {
    double above;
    std::optional<double> below;

    bool contains(double value) const {
        return value > above && (!below || value < *below);
    }
};

struct NoiseCondition {
    std::string key;
    NoiseRange range;
};

struct Placement {
    WorldShape topology;
    Stage stage = Stage::Regional;
    int16_t priority = 0;
    Predicate when;
    std::optional<std::string> requiresFeature;
    std::optional<NoiseCondition> noise;
    std::optional<RollDefinition> roll;
    std::optional<std::string> clearsFeature;
    bool exclude = false;
    bool clearVegetation = false;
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
    std::vector<NoiseDefinition> noiseFields;
};

Definition parse(std::string file, std::string_view source);
}  // namespace features
