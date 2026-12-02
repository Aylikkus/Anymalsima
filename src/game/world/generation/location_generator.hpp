#pragma once
#include "core/assets_api.hpp"
#include "world/chunk/chunk.hpp"
#include "world/chunk/chunk_coord.hpp"
#include "world/consts.hpp"
#include "world/generation/region.hpp"
#include "world/generation/soil_generator.hpp"
#include "world/generation/terrain_sampler.hpp"

// Pure stateless generator — no ownership, no side effects.
// Takes a region and a chunk coord, fills a Chunk.
class LocationGenerator {
   public:
    explicit LocationGenerator() {}

    // Fill one chunk. coord is in world-chunk space (region-offset included).
    // Optional immutable columns enable relief; omitted inputs keep flat
    // fixtures.
    void generateChunk(Chunk& chunk, const ChunkCoord& coord,
                       const ChunkCoord& regionOriginChunk,
                       const Region& region,
                       const std::vector<RegionLayer>& layers,
                       const SoilProfile& soil = {},
                       const ChunkColumnInputs* columns = nullptr,
                       uint8_t iceBlock = 0, uint8_t snowBlock = 0) const;

    // The generated substrate material at a solid terrain cell.
    static uint8_t terrainBlock(const Region& region,
                                const std::vector<RegionLayer>& layers,
                                const SoilColumn& soil, int surfaceY, int y);

    // Solid terrain of one generated column, including an attached cliff
    // floor and roof. 0 for the open recess and above the highest ground.
    static uint8_t columnBlock(const Region& region,
                               const std::vector<RegionLayer>& layers,
                               const ColumnGenerationInput& column, int y);

    // True when generateChunk would leave every tile of the chunk as air, so
    // callers may skip the worker job. Keep every "is this chunk air?" rule
    // here (future sky islands and underworld layers must extend it).
    bool isAirChunk(const ChunkCoord& coord, const ChunkColumnInputs& columns,
                    bool featureSnow = false) const;

   private:
    static const RegionLayer* layerAtDepth(
        const std::vector<RegionLayer>& layers, int depth_m);

    void generateColumn(Chunk& chunk, int localX, int localZ, int chunkBaseY,
                        const Region& region,
                        const std::vector<RegionLayer>& layers,
                        const SoilColumn& soil, const SoilColumn& floorSoil,
                        int surfaceY, int floorY, int roofUnderY,
                        WaterSurface water, TileShape shape, uint8_t iceBlock,
                        uint8_t snowBlock, int iceDepth,
                        bool featureSnowCap = true, int lavaTopY = -1,
                        uint8_t ventBlockId = 0, int ventY = -1) const;
};
