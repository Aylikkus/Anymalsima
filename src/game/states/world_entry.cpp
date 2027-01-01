#include "world_entry.hpp"

#include <algorithm>

#include "core/assets_api.hpp"
#include "world/generation/terrain_sampler.hpp"

WorldEntry prepareWorldEntry(const World& world, const IAssets& assets,
                             const WorldMeta& meta,
                             const std::vector<TreeLandmark>* landmarks) {
    WorldEntry result;
    if (landmarks) {
        result.landmarks = *landmarks;
    } else {
        const TreeSpeciesTable species(assets);
        result.landmarks =
            placeTreeLandmarks(species, world, treeGenerationSeed(world));
    }
    result.ice = std::make_unique<surface_ice::Regional>(world);
    result.ice->update(meta.worldDays);
    if (!meta.camera) {
        const Vec2u start = meta.startColumn();
        const Vec2u region{start.x / WorldWrap::RegionSize,
                           start.y / WorldWrap::RegionSize};
        const auto terrain =
            TerrainNeighborhood::capture(world, region, assets);
        const TerrainSampler sampler(terrain);
        const int x = int(start.x);
        const int z = int(start.y);
        int ground = sampler.tileSurface(x, z);
        if (world.caverns) {
            const auto air = world.caverns->column(x, z);
            if (air.containsAir(ground))
                ground = air.intervals[air.count - 1].minY - 1;
        }
        result.startSurface =
            std::max(ground, sampler.water(x, z, ground).surfaceY);
    }
    return result;
}

Vec2 startCameraXZ(const WorldMeta& meta) {
    const Vec2u column = meta.startColumn();
    // The camera stands at the centre of the canonical start column, so a
    // selected pin and the region/chunk focus agree on the same tile.
    return {float(column.x) + 0.5f, float(column.y) + 0.5f};
}
