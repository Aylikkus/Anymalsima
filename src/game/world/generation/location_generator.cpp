#include "world/generation/location_generator.hpp"

#include <algorithm>
#include <cmath>

#include "world/hydrology/fluid_cell.hpp"
#include "world/voxels/tile_piece.hpp"

const RegionLayer* LocationGenerator::layerAtDepth(
    const std::vector<RegionLayer>& layers, int depth_m) {
    for (const auto& layer : layers) {
        int top = layer.depth_from_surface_m;
        int bottom = top + layer.thickness_m;
        if (depth_m >= top && depth_m < bottom) return &layer;
    }
    if (layers.empty()) throw std::runtime_error("Empty rock layer stack");
    return &layers.back();
}

uint8_t LocationGenerator::terrainBlock(int rockCeiling,
                                        const std::vector<RegionLayer>& layers,
                                        const SoilColumn& soil, int surfaceY,
                                        int y) {
    const int depth = surfaceY - y;
    for (int i = 0; i < soil.count; ++i) {
        const auto& horizon = soil.layers[i];
        if (depth >= horizon.depth_from_surface_m &&
            depth < horizon.depth_from_surface_m + horizon.thickness_m)
            return horizon.block_id;
    }
    return layerAtDepth(layers, std::max(0, rockCeiling - y))->block_id;
}

uint8_t LocationGenerator::columnBlock(const Region& region,
                                       const std::vector<RegionLayer>& layers,
                                       const ColumnGenerationInput& column,
                                       int y) {
    if (column.carved(y)) return 0;
    if (column.caveSoil && column.air && column.air->soilAt(y))
        return column.caveSoil;
    const auto& rocks = column.rock.layers ? *column.rock.layers : layers;
    const int ceiling =
        column.rock.layers ? column.rock.ceiling : region.land_height_m;
    const int bed = column.waterBedY();
    const SoilColumn& lower =
        column.overhang() ? column.floorSoil : column.soil;
    if (y <= bed) {
        const bool top = y == column.surface_y;
        return terrainBlock(ceiling, rocks, top ? column.soil : lower,
                            top ? column.surface_y : bed, y);
    }
    if (column.overhang() && y >= column.roofUnderY && y <= column.surface_y) {
        static const SoilColumn noSoil{};
        if (y == column.surface_y)
            return terrainBlock(ceiling, rocks, column.soil, column.surface_y,
                                y);
        return terrainBlock(ceiling, rocks, noSoil, column.surface_y, y);
    }
    return 0;
}

void LocationGenerator::generateColumn(
    Chunk& chunk, int localX, int localZ, int chunkBaseY, int rockCeiling,
    const std::vector<RegionLayer>& layers, const SoilColumn& soil,
    const SoilColumn& floorSoil, int surfaceY, int floorY, int roofUnderY,
    WaterSurface water, TileShape shape, uint8_t iceBlock, uint8_t snowBlock,
    int iceDepth, bool featureSnowCap, int lavaTopY, uint8_t ventBlockId,
    int ventY) const {
    static const SoilColumn noSoil{};
    const bool roof = roofUnderY >= 0 && roofUnderY <= surfaceY;
    const int bedY = roof ? floorY : surfaceY;
    const bool feature = iceDepth > 0;
    const double waterline = water.height();
    const double iceBottom = waterline - iceDepth;
    const int snowY = water.topTile() + 1;
    for (int localY = 0; localY < Chunk::SIZE_Y; ++localY) {
        const int tileY = chunkBaseY + localY;
        Tile& tile = chunk.tiles[localZ][localY][localX];
        tile.clearCover();
        tile.waterOrigin = WaterOrigin::Independent;

        if (tileY <= floorY) {
            // The ordinary ground/seabed. Under an overhang its top belongs to
            // the floor substrate; elsewhere surfaceY and floorY coincide.
            const bool top = tileY == surfaceY;
            const SoilColumn& profile = top ? soil : floorSoil;
            const int profileTop = top ? surfaceY : floorY;
            tile.block_id =
                terrainBlock(rockCeiling, layers, profile, profileTop, tileY);
            if (top && ventY == surfaceY && ventBlockId)
                tile.block_id = ventBlockId;
            tile.liquid = LiquidType::None;
            tile.liquidLevel = 0;
            if (tileY == profileTop && profile.cover)
                tile.setCover(profile.cover, profile.coverDensity);
            if (top && shape.code()) {
                // A ramped surface shares its cell with water. The partial
                // solid supplies the free volume; the liquid head follows
                // the shared waterline and is clipped to the solid's open
                // space, exactly like a local finite-volume cell.
                if (water.wet() && water.height() > double(tileY)) {
                    tile_geometry::CellGeometry geometry;
                    tile_geometry::TilePiece piece;
                    piece.id = 1;
                    piece.blockId = tile.block_id;
                    piece.shape = shape;
                    if (geometry.tryAdd(piece) ==
                        tile_geometry::PiecePlacement::Added) {
                        const auto profile = fluid::Profile::make(geometry);
                        const float local = float(std::clamp(
                            water.height() - double(tileY), 0.0, 1.0));
                        if (profile.volumeAt(local) > 1e-6f) {
                            tile.liquid = water.kind();
                            tile.liquidLevel = uint8_t(std::clamp(
                                int(std::lround(local * 255.f)), 0, 255));
                        }
                    }
                }
                chunk.setCell(Chunk::cell(localX, localY, localZ), tile, shape);
            }

        } else if (roof && tileY >= roofUnderY && tileY <= surfaceY) {
            // Attached rock slab: the top is walkable ground, the underside
            // and core are bare regional rock.
            if (tileY == surfaceY) {
                tile.block_id =
                    terrainBlock(rockCeiling, layers, soil, surfaceY, tileY);
                if (soil.cover) tile.setCover(soil.cover, soil.coverDensity);
            } else {
                tile.block_id =
                    terrainBlock(rockCeiling, layers, noSoil, surfaceY, tileY);
            }
            tile.liquid = LiquidType::None;
            tile.liquidLevel = 0;

        } else if (lavaTopY >= 0 && tileY > surfaceY && tileY <= lavaTopY) {
            // Stamp the untouched vent fill. Chunk publication projects the
            // finite crater level and local deposits from the lava ledger.
            tile.block_id = 0;
            tile.liquid = LiquidType::Lava;
            tile.liquidLevel = 255;

        } else if (feature && iceBlock && water.wet() &&
                   water.fills(tileY, bedY) && tileY + 1 > iceBottom &&
                   tileY < waterline) {
            tile.block_id = iceBlock;
            tile.liquid = LiquidType::None;
            tile.liquidLevel = 0;
        } else if (water.fills(tileY, bedY)) {
            tile.block_id = 0;
            tile.liquid = water.kind();
            tile.liquidLevel = water.fillAt(tileY, bedY);
        } else if (featureSnowCap && feature && snowBlock && water.wet() &&
                   tileY == snowY && tileY > bedY) {
            tile.block_id = snowBlock;
            tile.liquid = LiquidType::None;
            tile.liquidLevel = 0;
        } else {
            tile.block_id = 0;
            tile.liquid = LiquidType::None;
            tile.liquidLevel = 0;
        }
    }
}

void LocationGenerator::generateChunk(
    Chunk& chunk, const ChunkCoord& coord, const ChunkCoord& regionOriginChunk,
    const Region& region, const std::vector<RegionLayer>& layers,
    const SoilProfile& soil, const ChunkColumnInputs* columns, uint8_t iceBlock,
    uint8_t snowBlock) const {
    chunk.clearSolidStorage();
    chunk.rootTerrain.reset();
    const int chunkBaseY = coord.y * Chunk::SIZE_Y;

    (void)regionOriginChunk;
    for (int localZ = 0; localZ < Chunk::SIZE_Z; ++localZ)
        for (int localX = 0; localX < Chunk::SIZE_X; ++localX) {
            const auto cover =
                columns ? columns->columns[localZ * Chunk::SIZE_X + localX].soil
                        : SoilGenerator::sample(
                              soil, region,
                              int64_t(coord.x) * Chunk::SIZE_X + localX,
                              int64_t(coord.z) * Chunk::SIZE_Z + localZ);
            const auto* column =
                columns ? &columns->columns[localZ * Chunk::SIZE_X + localX]
                        : nullptr;
            const int ground =
                column ? column->surface_y : region.land_height_m;
            const int floor =
                column ? column->waterBedY() : region.land_height_m;
            const SoilColumn& floorCover =
                column && column->overhang() ? column->floorSoil : cover;
            const auto* rock =
                column && column->rock.layers ? &column->rock : nullptr;
            generateColumn(
                chunk, localX, localZ, chunkBaseY,
                rock ? rock->ceiling : region.land_height_m,
                rock ? *rock->layers : layers, cover, floorCover, ground, floor,
                column ? column->roofUnderY : -1,
                column ? column->water : WaterSurface::sea(ground),
                column ? column->groundShape : TileShape{}, iceBlock, snowBlock,
                column && column->iceDepth >= 0 ? column->iceDepth
                                                : permanentIceDepth(region),
                !column || column->snowDepth == 0,
                column ? column->lavaTopY : -1,
                column ? column->ventBlockId : uint8_t(0),
                column ? column->ventY : -1);
            if (column && column->air)
                for (const auto range : *column->air) {
                    const int anchor = range.minY - 1 - chunkBaseY;
                    if (anchor >= 0 && anchor < Chunk::SIZE_Y) {
                        auto& tile = chunk.tiles[localZ][anchor][localX];
                        if (column->caveSoil &&
                            column->air->soilAt(range.minY - 1))
                            tile.block_id = column->caveSoil;
                        const auto slope = column->terrainShape(range.minY - 1);
                        if (slope.code() && tile.isSolid())
                            chunk.setCell(Chunk::cell(localX, anchor, localZ),
                                          tile, slope);
                    }
                    for (int y = std::max(chunkBaseY, range.minY);
                         y <=
                         std::min(chunkBaseY + Chunk::SIZE_Y - 1, range.maxY);
                         ++y)
                        chunk.tiles[localZ][y - chunkBaseY][localX] = {};
                }
        }
}

bool LocationGenerator::isAirChunk(const ChunkCoord& coord,
                                   const ChunkColumnInputs& columns,
                                   bool featureSnow) const {
    int top = -1;
    for (const auto& column : columns.columns)
        top = std::max(
            {top, column.surface_y, column.lavaTopY,
             column.water.topTile() +
                 (featureSnow && column.iceDepth != 0 && column.water.wet()
                      ? 1
                      : 0),
             column.water.wet() ? column.water.topTile() + int(column.snowDepth)
                                : column.surface_y + int(column.snowDepth)});
    return int(coord.y) * Chunk::SIZE_Y > top;
}
