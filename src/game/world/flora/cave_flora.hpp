#pragma once
#include <cstdint>

// The same canonical anchor decides both streamed instances and proxy
// lights. A site survives unloading and seasonal surface flora rolls.
namespace cave_flora {
inline uint32_t plantHash(int x, int y, int z, uint32_t seed) {
    uint32_t h = uint32_t(x) * 0x9e3779b9u ^ uint32_t(y) * 0x85ebca6bu ^
                 uint32_t(z) * 0xc2b2ae35u ^ seed;
    h = (h ^ (h >> 16)) * 0x7feb352du;
    h = (h ^ (h >> 15)) * 0x846ca68bu;
    return h ^ (h >> 16);
}

inline bool occupied(uint32_t hash, float density) {
    return double(hash) * (100. / 4294967296.) < density;
}
}  // namespace cave_flora
