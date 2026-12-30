#pragma once

#include <bit>

#include "feature_baseline.hpp"
#include "world/world.hpp"

namespace test {
inline uint64_t mixHash(uint64_t hash, uint64_t value) {
    hash ^= value + 0x9E3779B97F4A7C15ull + (hash << 6) + (hash >> 2);
    return hash;
}

inline uint64_t sphereRegionFingerprint(const World& world) {
    uint64_t hash = 14695981039346656037ull;
    for (const Region& region : world.regions) {
        hash = mixHash(hash, uint64_t(region.coord.x));
        hash = mixHash(hash, uint64_t(region.coord.y));
        hash = mixHash(hash, std::bit_cast<uint32_t>(region.height));
        hash = mixHash(hash, std::bit_cast<uint32_t>(region.temperature));
        hash = mixHash(hash, std::bit_cast<uint32_t>(region.temperature_c));
        hash = mixHash(hash, std::bit_cast<uint32_t>(region.humidity));
        hash = mixHash(hash, uint64_t(region.land_height_m));
        hash = mixHash(hash, uint64_t(uint32_t(region.water_distance)));
        hash = mixHash(hash, uint64_t(test::baselineBits(world, region)));
        hash = mixHash(hash, uint64_t(region.land));
        hash = mixHash(hash, uint64_t(region.biome));
        hash = mixHash(hash, uint64_t(region.vegetation));
        hash = mixHash(hash, uint64_t(region.ravine));
        hash = mixHash(hash, uint64_t(region.landform_level_m));
    }
    hash = mixHash(hash, uint64_t(world.rivers.size()));
    for (const RiverPolyline& river : world.rivers) {
        hash = mixHash(hash, uint64_t(river.path.size()));
        hash = mixHash(hash, uint64_t(river.frames.size()));
        if (!river.path.empty()) {
            hash = mixHash(hash,
                           std::bit_cast<uint32_t>(river.path.front().first.x));
            hash = mixHash(hash,
                           std::bit_cast<uint32_t>(river.path.front().first.y));
            hash = mixHash(hash,
                           std::bit_cast<uint32_t>(river.path.back().first.x));
            hash = mixHash(hash,
                           std::bit_cast<uint32_t>(river.path.back().first.y));
        }
    }
    return hash;
}
}  // namespace test
