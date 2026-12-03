#include "world/preview/preview_stage.hpp"

#include "world/world.hpp"

namespace {
bool landIsWet(LandType land) {
    return land == LandType::DEEP_WATER || land == LandType::WATER ||
           land == LandType::SHORE;
}

size_t riverMeshBytes(const RiverMesh* mesh) {
    if (!mesh) return 0;
    size_t bytes = sizeof(RiverMesh);
    for (const auto& chunk : mesh->chunks)
        bytes += sizeof(RiverChunk) +
                 chunk.vertices.capacity() * sizeof(RiverVertex);
    return bytes;
}
}  // namespace

size_t PreviewStage::byteSize() const {
    return sizeof(PreviewStage) + cells.capacity() * sizeof(PreviewCell) +
           riverMeshBytes(rivers.get());
}

namespace preview_stage {

PreviewStage waterFrame(int width, int height, uint64_t generationId) {
    PreviewStage stage;
    stage.kind = PreviewStageKind::Water;
    stage.generationId = generationId;
    stage.width = width;
    stage.height = height;
    stage.wrapZ = true;
    return stage;
}

PreviewStage milestone(PreviewStageKind kind) {
    PreviewStage stage;
    stage.kind = kind;
    return stage;
}

PreviewStage capture(const World& world, PreviewStageKind kind,
                     std::shared_ptr<const RiverMesh> rivers) {
    PreviewStage stage;
    stage.kind = kind;
    stage.width = world.width;
    stage.height = world.height;
    stage.wrapZ = world.wrap().wrapsZ();
    stage.featureSeed = world.genSettings.feature_seed;
    stage.minTempC = world.min_temp_c;
    stage.maxTempC = world.max_temp_c;

    if (kind == PreviewStageKind::Water) return stage;

    const size_t count = world.regions.size();
    stage.cells.resize(count);
    const bool hasPublishedWater = world.previewWater.size() == count;
    for (size_t i = 0; i < count; ++i) {
        const Region& region = world.regions[i];
        PreviewCell& cell = stage.cells[i];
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
        if (region.previewRiver) cell.flags |= PreviewCell::PreviewRiver;
        const bool wet = hasPublishedWater ? world.previewWater[i] != 0
                                           : landIsWet(region.land);
        if (wet) cell.flags |= PreviewCell::Wet;
    }

    if (kind == PreviewStageKind::Waterways ||
        kind == PreviewStageKind::Biomes || kind == PreviewStageKind::Final) {
        stage.rivers = rivers
                           ? std::move(rivers)
                           : std::make_shared<const RiverMesh>(world.riverMesh);
    }
    return stage;
}

}  // namespace preview_stage
