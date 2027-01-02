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

// One continuous local weight channel, sampled from the 3x3 region
// neighbourhood around a column. Fade and warp are delivered as floats,
// matching the original tuning table's precision.
struct WeightEffect {
    Id feature;
    float fade;
    float warp;
    uint32_t salt;
};

enum class QualityKind : uint8_t { Floor, Cap, Sparse };

struct QualityEffect {
    QualityKind kind;
    uint8_t channel;
    int floor = 0;
    int ceiling = 100;
    int cap = 0;
    double fraction = 0;
    double survivorGt = 0;
    int divisor = 1;
    int minimum = 0;
    uint32_t salt = 0;
};

struct DensityEffect {
    uint8_t channel;
    double primary;
    double secondary;
};

struct PatchEffect {
    uint8_t channel;
    uint8_t blockId;
    float minWeight;
    int broadScale;
    uint32_t broadSalt;
    double broadWeight;
    uint32_t detailSalt;
    double detailWeight;
    double thresholdBase;
    double thresholdSpan;
    bool bump;
    int bumpScale;
    uint32_t bumpSalt;
    double bumpGt;
};

struct FeatureMaterial {
    MaterialRole role;
    uint8_t blockId;
};

struct AtlasImage {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> rgba;
};

struct AtlasView {
    AtlasViewSource source = AtlasViewSource::Texture;
    ProceduralStyle style = ProceduralStyle::None;
    std::string texture;
    std::shared_ptr<const AtlasImage> image;
    double pivotX = 0.5;
    double pivotY = 0.5;
    int minPx = 1;
    int maxPx = 1;
};

struct FeatureAtlas {
    AtlasAnchor anchor = AtlasAnchor::Owner;
    int16_t priority = 0;
    int16_t layer = 0;
    std::optional<AtlasView> topDown;
    std::optional<AtlasView> side;
};

struct WorldMaterials {
    uint8_t frozenWaterBlock = 0;
    uint8_t snowDepositBlock = 0;
};

struct LandformProgram;
struct Catalog {
    std::vector<std::pair<Id, CaveEntrance>> entrances;
    std::shared_ptr<const LandformProgram> landforms;
    std::array<std::optional<Id>, size_t(TerrainOp::None)> owners{};
    std::vector<Id> displayOrder;
    std::vector<std::string> labels;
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
    // Optional presentation metadata. Kept outside generation snapshots.
    std::vector<std::optional<FeatureAtlas>> atlases;
    // Changes with atlas metadata and decoded texture pixels.
    uint64_t presentationRevision = 0;
    std::array<std::vector<Id>, MaterialRoleCount> roleFeatures;
    std::optional<WorldMaterials> worldMaterials;
    // Channels are ordered by channel key; operation lists are ordered by
    // (priority, feature key, authored index).
    std::vector<std::string> weightKeys;
    std::vector<WeightEffect> weights;
    std::vector<QualityEffect> qualityEffects;
    std::vector<DensityEffect> treeEffects;
    std::vector<DensityEffect> floraEffects;
    std::vector<DensityEffect> coverEffects;
    std::vector<PatchEffect> patches;
    // Indexed by stage, then in execution order.
    std::array<std::vector<Rule>, StageCount> torus;
    std::array<std::vector<Rule>, StageCount> sphere;

    std::optional<TagId> findTag(std::string_view key) const;
    bool hasTag(Id feature, TagId tag) const;
    std::span<const Id> taggedFeatures(TagId tag) const;
    uint8_t materialBlock(Id feature, MaterialRole role) const;
    // Find a stable key by exact text. Returns nullopt when absent.
    std::optional<Id> findFeature(std::string_view key) const;
    // Resolve one material role. A matching feature visible in `region` wins;
    // otherwise a role bound by exactly one feature resolves globally so
    // legacy border columns and non-regional consumers keep the same block.
    uint8_t materialBlockForRegion(const Region& region,
                                   const struct Context* context,
                                   MaterialRole role) const;
    uint8_t materialBlockByRole(MaterialRole role) const;
};

std::shared_ptr<const Catalog> compile(std::vector<Definition> definitions,
                                       const IAssets* assets = nullptr);
}  // namespace features
