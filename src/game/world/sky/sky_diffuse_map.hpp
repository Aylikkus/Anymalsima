#pragma once

#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

// Coarse diffuse sky visibility for distant terrain, joins, structure slabs,
// foliage and items (docs/handoff/diffuse-skylight.md, stage 5).
//
// One texel covers 8 by 8 tiles over the same camera-centred 4096-tile window
// as SkyOcclusionMap. Each texel stores four channel values: ground diffuse
// exposure, diffuse exposure at a reference height above the local ground,
// the local ground height and that reference height. Values between the two
// heights interpolate; above the map or without data the shader returns no
// fill rather than flashing daylight. The worker traces the fine 4-tile
// terrain and structure grid, preserving gaps below suspended solids.
class SkyDiffuseMap {
   public:
    static constexpr int TilesPerTexel = 8;
    static constexpr int Size = 512;
    static constexpr int Extent = Size * TilesPerTexel;  // tiles per side
    static constexpr int Snap = 512;
    // Input grids are aligned with SkyOcclusionMap's 4-tile raster.
    static constexpr int FineTilesPerTexel = 4;
    static constexpr int FineSize = Extent / FineTilesPerTexel;
    static constexpr int FineCellsY = 1024 / FineTilesPerTexel;
    static constexpr int FineWords = (FineCellsY + 63) / 64;

    bool recentres(double eyeX, double eyeZ) const {
        return !built || snapped(eyeX) != centreX || snapped(eyeZ) != centreZ;
    }
    // ground/top: FineSize^2 row-major heights (exclusive tops, world Y),
    // top including structures; solid: FineSize^2 * FineWords bit grid of
    // 4-tile solid cells for structures and edits.
    void build(double eyeX, double eyeZ, std::span<const float> ground,
               std::span<const float> top, std::span<const uint64_t> solid);
    bool valid() const { return built; }
    double originX() const { return minX; }
    double originZ() const { return minZ; }
    // RGBA floats per texel, row-major (Z rows, X columns): ground
    // diffuse, upper diffuse, ground height, reference height.
    const std::vector<float>& texels() const { return data; }
    const std::vector<uint16_t>& texelHalves() const { return halves; }
    // Diffuse sky exposure in 0..1 at a world point. Outside the built
    // window or without data this is 0 (conservative, no daylight flash).
    float exposure(double x, double y, double z) const;

   private:
    static double snapped(double v) {
        return std::floor(v / Snap) * Snap + Snap / 2.0;
    }
    std::vector<float> data;
    std::vector<uint16_t> halves;
    double minX = 0, minZ = 0;
    double centreX = 0, centreZ = 0;
    bool built = false;
};
