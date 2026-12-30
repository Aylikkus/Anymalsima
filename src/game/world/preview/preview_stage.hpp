#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include "world/enums.hpp"
#include "world/generation/features/set.hpp"
#include "world/world_wrap.hpp"

namespace features {
struct Context;
}
class World;
struct WorldGenSettings;
namespace preview_river_clip {
struct Inputs;
}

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
    enum Flags : uint8_t { Wet = 1u << 0 };

    float height = 0.0f;
    float humidity = 0.0f;
    float temperatureC = 0.0f;
    int32_t landHeightSeaM = 0;
    int32_t landHeightM = 0;
    features::Set features;
    int8_t biome = 0;
    int8_t land = 0;
    int8_t vegetation = 0;
    int8_t riverFlow = 0;
    uint8_t flags = 0;
    float riverStrength = 0.0f;
    // Metres of generated snow, when sampled for the sphere atlas.
    float snowDepth = -1.f;

    bool wet() const { return (flags & Wet) != 0; }
    bool hasFeature(FeatureMask feature) const {
        return (features & feature) != FeatureMask::None;
    }
};

// An immutable snapshot published after one generation barrier. Small worlds
// finish immediately; large ones update the same map as each stage arrives.
struct PreviewStage {
    PreviewStageKind kind = PreviewStageKind::Water;
    uint64_t generationId = 0;
    // World dimensions in regions.
    int width = 0;
    int height = 0;
    // World shape, so a sphere's square atlas stays bounded while it is
    // still being generated.
    WorldShape shape = WorldShape::Torus;
    // Published cell grid. Full resolution until the creation menu asks for a
    // screen-bounded summary; regional coordinates still come from width and
    // height, so orbits, wrap and labels stay exact.
    int sampleWidth = 0;
    int sampleHeight = 0;
    bool wrapZ = true;
    uint32_t featureSeed = 0;
    float minTempC = -40.0f;
    float maxTempC = 50.0f;
    std::vector<PreviewCell> cells;
    std::shared_ptr<const features::Context> featureContext;

    bool hasCells() const { return !cells.empty(); }
    bool isSphere() const { return shape == WorldShape::SphereOctahedral; }
    bool isWaterFrame() const {
        return kind == PreviewStageKind::Water && cells.empty();
    }
    bool isMilestoneOnly() const { return kind == PreviewStageKind::Hydrology; }
    // Maps a canonical region coordinate onto the published summary. Full
    // stages return the exact same cell; bounded stages use the nearest
    // sampled region.
    const PreviewCell& cellAt(int regionX, int regionZ) const {
        if (sampleWidth <= 0)
            return cells[size_t(regionZ) * size_t(width) + size_t(regionX)];
        const int sx = std::min(sampleWidth - 1,
                                regionX * sampleWidth / std::max(1, width));
        const int sz = std::min(sampleHeight - 1,
                                regionZ * sampleHeight / std::max(1, height));
        return cells[size_t(sz) * size_t(sampleWidth) + size_t(sx)];
    }
    // Region represented by one published sample. The sample is taken at the
    // centre of its bin, which is also the region cellAt maps back to it.
    int regionXForSample(int sampleX) const {
        if (sampleWidth <= 0) return sampleX;
        return std::min(std::max(0, width - 1),
                        int((int64_t(sampleX) * 2 + 1) * width /
                            std::max(1, sampleWidth * 2)));
    }
    int regionZForSample(int sampleZ) const {
        if (sampleHeight <= 0) return sampleZ;
        return std::min(std::max(0, height - 1),
                        int((int64_t(sampleZ) * 2 + 1) * height /
                            std::max(1, sampleHeight * 2)));
    }
    WorldWrap wrap() const {
        return WorldWrap::fromRegions(width, wrapZ ? height : 0);
    }
    // Approximate resident bytes of the reduced cell array.
    size_t byteSize() const;
};

// A stage sink stamps its run identity and hands the owned stage to a consumer.
// Generation itself never keeps a pointer into the generator's live World.
struct PreviewStageSink {
    uint64_t generationId = 0;
    // Zero means full per-region resolution. The creation menu fills these
    // with its map widget's pixel extent so a large world publishes a
    // screen-sized summary instead of one 36-byte cell per region.
    int maxCellsX = 0;
    int maxCellsY = 0;
    std::function<void(PreviewStage&&)> publish;
    std::function<void(preview_river_clip::Inputs&&)> publishRiverClips;
    std::shared_ptr<std::atomic<bool>> riverClipCancel;
    std::shared_ptr<const features::Context> featureContext;

    explicit operator bool() const { return bool(publish); }
    void operator()(PreviewStage&& stage) const {
        if (!publish) return;
        stage.generationId = generationId;
        // Water and milestone frames do not capture a World.
        if (!stage.featureContext) stage.featureContext = featureContext;
        publish(std::move(stage));
    }
};

namespace preview_stage {

PreviewStage waterFrame(int width, int height, uint64_t generationId = 0,
                        WorldShape shape = WorldShape::Torus);
PreviewCell regionCell(const World& world, size_t index);
PreviewStage capture(const World& world, PreviewStageKind kind,
                     int maxCellsX = 0, int maxCellsY = 0);
// A label-only event for a long pass that has no new map pixels yet.
PreviewStage milestone(PreviewStageKind kind);

}  // namespace preview_stage
