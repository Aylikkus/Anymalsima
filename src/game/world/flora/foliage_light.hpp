#pragma once

#include <array>
#include <cstdint>

#include "world/chunk/chunk_manager.hpp"
#include "world/lighting/block_light_propagator.hpp"
#include "world/sky/sky_height_map.hpp"

// Near-field block light of foliage instances (FloraRenderer, TreeRenderer):
// the 4-bit levels and the chroma of the voxel field, packed into one
// instance float (i_data3.y) that foliage.vert decodes. Chroma uses
// BlockLightPropagator::encodeChroma bytes (128, 128 = white), the same as
// light volumes, so plants and crowns take the colour of the light that
// tints the blocks around them.
namespace foliage_light {

inline float coarseSky(const SkyOcclusionMap& map, WorldWrap wrap, double x,
                       double y, double z) {
    constexpr double half = SkyOcclusionMap::Extent * 0.5;
    return map.sky(wrap.imageX(x, map.originX() + half), y,
                   wrap.imageZ(z, map.originZ() + half));
}

// Sphere: pick the signed image of the canonical point nearest the map's
// signed window. Independent X/Z period shifts would select a Rotate180 copy
// of the terrain (and therefore the wrong column height).
inline float coarseSky(const SkyOcclusionMap& map,
                       const SurfaceTopology& topology, double x, double y,
                       double z) {
    constexpr double half = SkyOcclusionMap::Extent * 0.5;
    const auto image = topology.nearestPointImage(x, z, map.originX() + half,
                                                  map.originZ() + half);
    return map.sky(image.x, y, image.z);
}

struct SkySample {
    float direct = 1;
    float diffuse = 0;
};

inline float coarseDiffuse(const SkyDiffuseMap& map, WorldWrap wrap, double x,
                           double y, double z) {
    constexpr double half = SkyOcclusionMap::Extent * 0.5;
    return map.exposure(wrap.imageX(x, map.originX() + half), y,
                        wrap.imageZ(z, map.originZ() + half));
}

inline float coarseDiffuse(const SkyDiffuseMap& map,
                           const SurfaceTopology& topology, double x, double y,
                           double z) {
    constexpr double half = SkyOcclusionMap::Extent * 0.5;
    const auto image = topology.nearestPointImage(x, z, map.originX() + half,
                                                  map.originZ() + half);
    return map.exposure(image.x, y, image.z);
}

// Coarse diffuse sky visibility at a world point, or zero without a map.
inline float diffuseAt(const ChunkManager& chunks, const SkyHeightMap* map,
                       double x, double y, double z) {
    if (!map) return 0;
    const auto diffuse = map->skyDiffuse();
    if (!diffuse) return 0;
    const auto& topology = chunks.topology();
    if (topology.isSphere()) return coarseDiffuse(*diffuse, topology, x, y, z);
    return coarseDiffuse(*diffuse, chunks.wrap(), x, y, z);
}

// Use the voxel-resolution service when available, then its coarse maps for
// render-only samples outside the built columns (distant tree crowns).
inline SkySample sampleSky(const ChunkManager& chunks, const SkyHeightMap* map,
                           int x, int y, int z) {
    if (!map) return {1, 0};
    float direct = 1;
    if (const auto level = map->skyAt(x, y, z)) {
        direct = *level / 15.f;
    } else if (const auto coarse = map->skyOcclusion()) {
        const auto& topology = chunks.topology();
        if (topology.isSphere())
            direct = coarseSky(*coarse, topology, x + 0.5, y + 0.5, z + 0.5);
        else
            direct =
                coarseSky(*coarse, chunks.wrap(), x + 0.5, y + 0.5, z + 0.5);
    }
    return {direct, diffuseAt(chunks, map, x + 0.5, y + 0.5, z + 0.5)};
}

inline SkySample coarseSample(const ChunkManager& chunks,
                              const SkyHeightMap* map, double x, double y,
                              double z) {
    if (!map) return {1, 0};
    float direct = 1;
    if (const auto coarse = map->skyOcclusion()) {
        const auto& topology = chunks.topology();
        if (topology.isSphere())
            direct = coarseSky(*coarse, topology, x, y, z);
        else
            direct = coarseSky(*coarse, chunks.wrap(), x, y, z);
    }
    return {direct, diffuseAt(chunks, map, x, y, z)};
}

inline float sky(const ChunkManager& chunks, const SkyHeightMap* map, int x,
                 int y, int z) {
    return sampleSky(chunks, map, x, y, z).direct;
}

using Chroma = std::array<uint8_t, 2>;
inline constexpr Chroma White{128, 128};

// Chroma of the block light at a tile; white without a propagator or where
// only white light reaches.
inline Chroma at(const ChunkManager& chunks, const BlockLightPropagator* light,
                 int x, int y, int z) {
    if (!light || y < 0) return White;
    const auto wrap = chunks.wrap();
    const int64_t wx = wrap.wrapTile(x), wz = wrap.wrapTileZ(z);
    if (wx < 0 || wz < 0) return White;
    const auto* chroma = light->chroma({unsigned(wx / Chunk::SIZE_X),
                                        unsigned(y / Chunk::SIZE_Y),
                                        unsigned(wz / Chunk::SIZE_Z)});
    if (!chroma) return White;
    const int i =
        BlockLightPropagator::index(int(wx % Chunk::SIZE_X), y % Chunk::SIZE_Y,
                                    int(wz % Chunk::SIZE_Z)) *
        2;
    return {(*chroma)[i], (*chroma)[i + 1]};
}

// base, crown: block light levels 0..15 (plants pass the same level twice).
// An integer below 2^24, exact in a float: (base * 16 + crown) * 65536 +
// Co * 256 + Cg.
inline float pack(int base, int crown, Chroma chroma) {
    return float((uint32_t(base) * 16 + uint32_t(crown)) * 65536u +
                 uint32_t(chroma[0]) * 256u + chroma[1]);
}

}  // namespace foliage_light
