#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include "world/enums.hpp"
#include "world/world_wrap.hpp"

struct RiverMesh;
class World;
struct WorldGenSettings;

// The generation barriers the world-creation map can show. Each stage owns
// the reduced fields needed to draw it, so the UI never reads the actively
// mutating generator.
enum class PreviewStageKind : uint8_t {
    Water = 0,  // Plain zero-depth frame, published before any work.
    Relief,     // Height and land classification.
    Climate,    // Humidity and temperature.
    Waterways,  // Coarse river routes.
    Biomes,     // Biome, vegetation and provisional landmark colors.
    Hydrology,  // Label only: the long lake/river refinement pass.
    Final,      // Shores, lakes, rivers and land labels.
};

// One region of the reduced preview. Only fields the map draws or reports are
// copied; entities, layers and other generator scratch stay with the World.
struct PreviewCell {
    enum Flags : uint8_t { Wet = 1u << 0, PreviewRiver = 1u << 1 };

    float height = 0.0f;
    float humidity = 0.0f;
    float temperatureC = 0.0f;
    int32_t landHeightSeaM = 0;
    int32_t landHeightM = 0;
    uint32_t features = 0;
    int8_t biome = 0;
    int8_t land = 0;
    int8_t vegetation = 0;
    int8_t riverFlow = 0;
    uint8_t flags = 0;
    float riverStrength = 0.0f;

    bool wet() const { return (flags & Wet) != 0; }
    bool previewRiver() const { return (flags & PreviewRiver) != 0; }
    bool hasFeature(FeatureMask feature) const {
        return (features & uint32_t(feature)) != 0;
    }
};

// An immutable snapshot published after one generation barrier. Small worlds
// finish immediately; large ones update the same map as each stage arrives.
struct PreviewStage {
    PreviewStageKind kind = PreviewStageKind::Water;
    uint64_t generationId = 0;
    int width = 0;
    int height = 0;
    bool wrapZ = true;
    uint32_t featureSeed = 0;
    float minTempC = -40.0f;
    float maxTempC = 50.0f;
    std::vector<PreviewCell> cells;
    // Coarse routes at Waterways, refined reaches at Final. Shared between
    // stages published from the same run so ownership does not multiply.
    std::shared_ptr<const RiverMesh> rivers;

    bool hasCells() const { return !cells.empty(); }
    bool isWaterFrame() const {
        return kind == PreviewStageKind::Water && cells.empty();
    }
    bool isMilestoneOnly() const { return kind == PreviewStageKind::Hydrology; }
    WorldWrap wrap() const {
        return WorldWrap::fromRegions(width, wrapZ ? height : 0);
    }
    // Approximate resident bytes, including a shared river mesh's vertices.
    size_t byteSize() const;
};

// A stage sink stamps its run identity and hands the owned stage to a consumer.
// Generation itself never keeps a pointer into the generator's live World.
struct PreviewStageSink {
    uint64_t generationId = 0;
    std::function<void(PreviewStage&&)> publish;

    explicit operator bool() const { return bool(publish); }
    void operator()(PreviewStage&& stage) const {
        if (!publish) return;
        stage.generationId = generationId;
        publish(std::move(stage));
    }
};

namespace preview_stage {

PreviewStage waterFrame(int width, int height, uint64_t generationId = 0);
PreviewStage capture(const World& world, PreviewStageKind kind,
                     std::shared_ptr<const RiverMesh> rivers = {});
// A label-only event for a long pass that has no new map pixels yet.
PreviewStage milestone(PreviewStageKind kind);

}  // namespace preview_stage
