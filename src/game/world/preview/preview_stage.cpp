#include "world/preview/preview_stage.hpp"

#include "world/world.hpp"

namespace {
bool landIsWet(LandType land) {
    return land == LandType::DEEP_WATER || land == LandType::WATER ||
           land == LandType::SHORE;
}
}  // namespace

size_t PreviewStage::byteSize() const {
    return sizeof(PreviewStage) + cells.capacity() * sizeof(PreviewCell);
}

namespace preview_stage {

PreviewStage waterFrame(int width, int height, uint64_t generationId,
                        WorldShape shape) {
    PreviewStage stage;
    stage.kind = PreviewStageKind::Water;
    stage.generationId = generationId;
    stage.width = width;
    stage.height = height;
    stage.shape = shape;
    stage.wrapZ = true;
    return stage;
}

PreviewStage milestone(PreviewStageKind kind) {
    PreviewStage stage;
    stage.kind = kind;
    return stage;
}

PreviewCell regionCell(const World& world, size_t index) {
    const auto& region = world.regions[index];
    PreviewCell cell;
    cell.height = region.height;
    cell.humidity = region.humidity;
    cell.temperatureC = region.temperature_c;
    cell.landHeightSeaM = region.land_height_sea_m;
    cell.landHeightM = region.land_height_m;
    cell.features = uint32_t(region.features);
    cell.biome = int8_t(region.biome);
    cell.land = int8_t(region.land);
    cell.vegetation = int8_t(region.vegetation);
    cell.riverFlow = int8_t(region.river.flow);
    cell.riverStrength = region.river.strength;
    const bool wet = world.previewWater.size() == world.regions.size()
                         ? world.previewWater[index] != 0
                         : landIsWet(region.land);
    if (wet) cell.flags |= PreviewCell::Wet;
    return cell;
}

PreviewStage capture(const World& world, PreviewStageKind kind, int maxCellsX,
                     int maxCellsY) {
    PreviewStage stage;
    stage.kind = kind;
    stage.width = world.width;
    stage.height = world.height;
    stage.shape = world.shape;
    stage.featureContext = world.featureContext;
    stage.wrapZ = world.wrap().wrapsZ();
    stage.featureSeed = world.genSettings.feature_seed;
    stage.minTempC = world.min_temp_c;
    stage.maxTempC = world.max_temp_c;

    if (kind == PreviewStageKind::Water) return stage;

    const int regionsX = std::max(1, world.width);
    const int regionsZ = std::max(1, world.height);
    stage.sampleWidth =
        maxCellsX > 0 ? std::clamp(maxCellsX, 1, regionsX) : regionsX;
    stage.sampleHeight =
        maxCellsY > 0 ? std::clamp(maxCellsY, 1, regionsZ) : regionsZ;
    const size_t count = size_t(stage.sampleWidth) * size_t(stage.sampleHeight);
    stage.cells.resize(count);
    for (int sz = 0; sz < stage.sampleHeight; ++sz) {
        const int rz = stage.regionZForSample(sz);
        for (int sx = 0; sx < stage.sampleWidth; ++sx) {
            const int rx = stage.regionXForSample(sx);
            const size_t source = size_t(rz) * size_t(world.width) + size_t(rx);
            PreviewCell& cell =
                stage
                    .cells[size_t(sz) * size_t(stage.sampleWidth) + size_t(sx)];
            cell = regionCell(world, source);
        }
    }
    return stage;
}

}  // namespace preview_stage
