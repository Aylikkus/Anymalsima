#include "world/world.hpp"

World::MemoryUsage World::memoryUsage() const {
    MemoryUsage usage;
    usage.regions = uint64_t(regions.capacity()) * sizeof(Region);
    usage.previewWater = uint64_t(previewWater.capacity()) * sizeof(uint8_t);
    usage.rivers = uint64_t(rivers.capacity()) * sizeof(RiverPolyline);
    for (const auto& river : rivers) {
        usage.rivers +=
            uint64_t(river.path.capacity()) * sizeof(std::pair<Vec2, float>);
        usage.rivers += uint64_t(river.mesh.capacity()) * sizeof(RiverVertex);
    }
    return usage;
}

void World::update() {}

int64_t World::makeKey(int x, int y) {
    x = (x % width + width) % width;
    return (static_cast<int64_t>(y) << 32) | x;
}
