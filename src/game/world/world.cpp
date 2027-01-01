#include "world/world.hpp"

#include "world/generation/caves/cave_sampler.hpp"
#include "world/topology/surface_topology.hpp"

SurfaceTopology World::topology() const {
    return SurfaceTopology::fromWorld(shape, projectionVersion, width, height,
                                      generatorVersion);
}

World::MemoryUsage World::memoryUsage() const {
    MemoryUsage usage;
    usage.regions = uint64_t(regions.capacity()) * sizeof(Region);
    usage.regionEntities =
        uint64_t(regionEntities.size()) *
        (sizeof(std::vector<WorldEntity>) + sizeof(void*) * 2 + 32);
    for (const auto& [key, entities] : regionEntities) {
        (void)key;
        usage.regionEntities +=
            uint64_t(entities.capacity()) * sizeof(WorldEntity);
    }
    usage.previewWater = uint64_t(previewWater.capacity()) * sizeof(uint8_t);
    usage.rivers = uint64_t(rivers.capacity()) * sizeof(RiverPolyline);
    for (const auto& river : rivers) {
        usage.rivers +=
            uint64_t(river.path.capacity()) * sizeof(std::pair<Vec2, float>);
        usage.rivers += uint64_t(river.mesh.capacity()) * sizeof(RiverVertex);
    }
    return usage;
}

void World::ensureCaverns() {
    if (!caverns && generatorVersion >= WorldMeta::CavernVersion && width > 0 &&
        height > 0 && !regions.empty())
        caverns = std::make_shared<caves::Fields>(*this);
}

void World::update() {}

int64_t World::makeKey(int x, int y) {
    x = (x % width + width) % width;
    return (static_cast<int64_t>(y) << 32) | x;
}
