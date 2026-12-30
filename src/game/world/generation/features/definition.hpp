#pragma once

#include <bitset>
#include <memory>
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

// Placement bounds in regions. A rule may write inside its footprint radius
// and read an additional halo around it. Both limits keep worker queries on
// the fixed canonical captures used by generation and preview.
inline constexpr int MaxFootprintRadiusRegions = 10;
inline constexpr int MaxHaloRadiusRegions = 2;

struct Footprint {
    uint8_t radiusRegions = 0;
    uint8_t haloRegions = 0;

    int footprintSpan() const { return 2 * int(radiusRegions) + 1; }
    int haloSpan() const { return 2 * int(haloRegions) + 1; }
    int footprintArea() const { return footprintSpan() * footprintSpan(); }
};

enum class Test : uint8_t {
    All,
    Any,
    Not,
    Neighbor,
    Feature,
    Tag,
    Land,
    Vegetation,
    Biome,
    Crust,
    Flow,
    Ocean,
    Height,
    Elevation,
    WaterDistance,
    Temperature,
    Humidity,
    Strength
};

// Integer bounds stay exact in double. Float limits are rounded at parse
// time, including the next representable value for strict comparisons.
struct Predicate {
    Test test = Test::All;
    std::vector<Predicate> children;
    std::bitset<9> mask;
    double low = 0, high = 0;
    int dx = 0, dz = 0;
    std::string key;
    std::vector<uint16_t> ids;

    bool reads(Test field) const;
};

struct Spatial;
struct RollDefinition {
    uint32_t salt;
    double below;
};

struct TorusNoise {
    float scaleRegions;
    float seedX = 0;
    float seedZ = 0;
    uint32_t seedSalt = 0;
};

struct SphereNoise {
    double frequency;
    uint32_t seedSalt = 0;
};

struct TorusValueNoise {
    int scaleRegions;
    float seedX = 0;
    float seedZ = 0;
    uint32_t seedSalt = 0;
};

struct SphereValueNoise {
    double frequency;
    uint32_t seedSalt = 0;
};

using NoiseField =
    std::variant<TorusNoise, SphereNoise, TorusValueNoise, SphereValueNoise>;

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

inline constexpr int MaxClearedFeatures = 8;

struct Placement {
    WorldShape topology;
    Stage stage = Stage::Regional;
    int16_t priority = 0;
    Footprint footprint;
    Predicate when;
    std::shared_ptr<const Spatial> spatial;
    std::optional<std::string> requiresFeature;
    std::optional<NoiseCondition> noise;
    std::optional<RollDefinition> roll;
    std::vector<std::string> clearsFeatures;
    std::optional<VegetationType> vegetationWrite;
    bool exclude = false;
};

enum class SoilOperation {
    ReplaceDrySurface,
    ReplaceSurface,
    ReplaceSubstrate
};

enum class MaterialRole : uint8_t {
    Ash = 0,
    Basalt,
    VolcanicVent,
    SaltCrust,
    Permafrost,
    Glacier,
};
inline constexpr size_t MaterialRoleCount = size_t(MaterialRole::Glacier) + 1;

enum class WorldMaterialRole : uint8_t {
    FrozenWater = 0,
    SnowDeposit,
};
inline constexpr size_t WorldMaterialRoleCount =
    size_t(WorldMaterialRole::SnowDeposit) + 1;

struct SoilEffectDefinition {
    SoilOperation operation;
    std::string block;
    double weightAbove;
    std::optional<WorldShape> topology;
};

struct MaterialSlotDefinition {
    MaterialRole role;
    std::string block;
};

struct WorldMaterialSlotDefinition {
    WorldMaterialRole role;
    std::string block;
};

enum class DefinitionKind : uint8_t { Feature, WorldMaterials };

struct Definition {
    std::string file;
    std::string key;
    DefinitionKind kind = DefinitionKind::Feature;
    std::vector<std::string> tags;
    std::vector<MaterialSlotDefinition> materialSlots;
    std::vector<WorldMaterialSlotDefinition> worldMaterialSlots;
    std::vector<Placement> placement;
    std::vector<SoilEffectDefinition> soilEffects;
    std::vector<NoiseDefinition> noiseFields;
    std::string snapshot;
};

Definition parse(std::string file, std::string_view source);
}  // namespace features
