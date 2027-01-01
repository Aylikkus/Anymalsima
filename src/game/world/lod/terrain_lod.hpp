#pragma once

#include <array>
#include <atomic>
#include <functional>
#include <iterator>
#include <optional>
#include <set>
#include <span>
#include <vector>

#include "render/frustrum.hpp"
#include "world/chunk/chunk_coord.hpp"
#include "world/generation/surface_sampler.hpp"

class SurfaceTopology;

namespace TerrainLod {
inline constexpr int Cells = 32;
inline constexpr int RootSpacing = 64;
// Player-selectable terrain detail ("terrainDetail" setting).
struct Quality {
    size_t gpuBudget;     // resident LOD meshes and material maps
    size_t uploadBudget;  // LOD bytes uploaded per frame
    float viewDistance;   // LOD range, fog end and far plane
    float exactRadius;    // stepped (spacing 1) patches around the camera
    float pixelError;     // projected error that splits a patch
    int materialMap;      // smooth patch material texels per side
    int chunkRadius;      // detailed voxel streaming and draw radius
    // The distant grass canopy (terrain surface lift) stays visible out to
    // here before fading out completely. It is just the coarse terrain
    // surface, so the far field forms the landscape without blade meshes.
    float grassLodDistance;
};
inline constexpr Quality Qualities[] = {
    {64u << 20, 2u << 20, 4096, 128, 2.0f, 32, 4, 768},    // Low
    {128u << 20, 3u << 20, 6144, 192, 1.4f, 64, 6, 1024},  // Medium
    {256u << 20, 4u << 20, 8192, 256, 1.0f, 64, 8, 1400},  // High
};
inline constexpr int QualityCount = int(std::size(Qualities));
inline constexpr int MaxChunkRadius = Qualities[QualityCount - 1].chunkRadius;
// Low preset defaults; also the smallest per-frame upload of any preset.
inline constexpr float ViewDistance = Qualities[0].viewDistance;
inline constexpr size_t GpuBudget = Qualities[0].gpuBudget;
inline constexpr size_t UploadBudget = Qualities[0].uploadBudget;
// A mesh depends only on its own square: edges toward finer or coarser
// neighbours are hidden by skirts, so a patch never rebuilds when a
// neighbour changes resolution. Edge order elsewhere: -X, +X, -Z, +Z.
struct Patch {
    int x = 0, z = 0, spacing = 1;
    // Non-zero when the world edge clips this patch in Z.
    // Zero means the square size().
    int sizeZ = 0;
    int size() const { return Cells * spacing; }
    int zExtent() const { return sizeZ ? sizeZ : size(); }
    bool operator==(const Patch&) const = default;
    auto operator<=>(const Patch&) const = default;
};

float horizontalDistance(const Patch& patch, Vec3d focus, int periodX = 0,
                         int periodZ = 0);

// Nearby siblings share a parent distance so the renderer can show their
// whole split as soon as the group arrives.
struct BuildPriority {
    int tier;
    float distance;
    int coarseFirst;
    float patchDistance;
    auto operator<=>(const BuildPriority&) const = default;
};
BuildPriority buildPriority(const Patch& patch, Vec3d focus, float exactRadius,
                            int depth, int periodX, int periodZ);
struct SurfaceBand {
    int x, z, minY, maxY;
    // A tall exact patch can retain the part outside the loaded slabs.
    bool partial = false;
    SurfaceBand clipToSlabs(int low, int high) const {
        return {x, z, std::max(minY, low), std::min(maxY, high),
                minY < low || maxY > high};
    }
    bool containsSlab(int y) const { return y >= minY && y <= maxY; }
    bool operator==(const SurfaceBand&) const = default;
};
struct Geometry {
    std::vector<BlockVertex> vertices;
    std::vector<uint32_t> indices;
    AABB bounds{};
    Vec2i origin{0, 0};  // horizontal origin subtracted before vertex storage
    size_t bytes() const {
        return vertices.size() * sizeof(BlockVertex) +
               indices.size() * sizeof(uint32_t);
    }
};
struct ColumnBands {
    SurfaceBand ground;
    std::optional<SurfaceBand> water;
};
ColumnBands sampleBands(int cx, int cz, SurfaceSampler& sampler);

// A far-field standing grass clump sampled on a coarse grid across a patch
// (TerrainLod::GrassCells per side). Drawn instanced by FloraRenderer with
// the grass program; the mesh is shared per band/variant and scaled to the
// clump cell, so the far field reads as standing grass out to the preset's
// grassLodDistance without individual blades near the eye.
struct GrassClump {
    float x = 0, y = 0, z = 0;  // patch-local (origin-relative) XZ, plant Y
    float height = 0, coverage = 0;
    float r = 1, g = 1, b = 1;
    uint16_t seed = 0;
    uint8_t species = 0, variant = 0;
};
inline constexpr int GrassCells = 8;

struct Mesh : Geometry {
    Geometry water;
    LakeMeshSurface lakeSurface;
    bool provisionalWater = false;
    bool weatherAffectsWater = false;
    std::vector<GrassClump> grass;
    // RG: surface material layer, BA: bare rock layer, little endian.
    std::vector<uint8_t> materials;
    int mapSize = 1;
    // Ground cover (CoverTexel per texel): R overlay layer + 1, G density,
    // BA tint RGB565. coverSize texels per side over the whole patch.
    std::vector<uint8_t> covers;
    int coverSize = 1;
    std::vector<ColumnBands> bands;
    // RG: water boundary Y, little endian, zero for dry ground.
    std::vector<uint8_t> waterLevels;
    int waterMapSize = 1;
    float error = 0;
    size_t bytes() const {
        return Geometry::bytes() + water.bytes() + materials.size() +
               covers.size() + waterLevels.size() +
               grass.size() * sizeof(GrassClump);
    }
};
using ErrorFn = std::function<float(const Patch&)>;
// periodX > 0: the world wraps on X with this period (tiles). Selection then
// runs around the eye across the seam and returns canonical patches
// (x in [0, periodX)). Requires wrapsExactly(periodX, viewDistance).
// periodZ > 0 additionally wraps Z; an unaligned final root is clipped to
// the real depth instead of requiring wrapsExactly.
// Previously split patches keep their detail through a small exit band.
// `sphere` selects in one signed unwrapped chart (both axes) and canonicalizes
// each result through the joint-parity rule, so a patch just across a seam
// keeps the reflected partner coordinate instead of only wrapping X. Torus
// selection leaves it false.
std::vector<Patch> select(int width, int depth, Vec3d eye, float viewportHeight,
                          const ErrorFn& error, bool coarse = false,
                          float pixelError = 2, float exactRadius = 128,
                          std::optional<Vec3d> detailFocus = std::nullopt,
                          float viewDistance = ViewDistance, int periodX = 0,
                          int periodZ = 0,
                          const std::set<Patch>* previousSplits = nullptr,
                          bool sphere = false);
// The root lattice tiles the period and no patch is selected twice.
inline bool wrapsExactly(int periodX, float viewDistance) {
    constexpr int root = Cells * RootSpacing;
    return periodX > 0 && periodX % root == 0 &&
           2 * viewDistance + 2 * root <= periodX;
}
// Sphere atlas view/far-plane clamp: the root ring plus the requested range
// must fit in one atlas period, so distant selection never has to consider an
// atlas copy beyond the 3x3 neighbourhood. A world too small for even one
// root returns zero (distant terrain is disabled rather than bounded by a
// world wall).
inline float sphereViewLimit(int period, float requested) {
    constexpr int root = Cells * RootSpacing;
    return std::max(
        0.f, std::min(requested, (float(period) - 2.f * float(root)) / 2.f));
}
// The four quadrants of a patch, and the patch that contains it.
std::array<Patch, 4> children(const Patch& patch);
Patch parent(const Patch& patch, int depth = 0);
bool shareEdge(const Patch& a, const Patch& b, int periodX, int periodZ = 0);
// Smooth patches hang a skirt of this depth below every inner edge; stepped
// patches extend their boundary side walls this far below the lower column.
float skirtDepth(const Patch& patch, float error);
inline constexpr int SteppedSkirt = 8;
// materialMap: texels per side of a smooth patch's material map. Sampling it
// is the largest part of a smooth patch's build cost.
// wrapX/wrapZ: that axis wraps, so its edges get skirts toward the patch
// across the seam instead of walls down to the floor. patchLocal stores
// vertices and bounds relative to the patch origin.
Mesh build(const Patch& patch, SurfaceSampler& sampler,
           const std::atomic_bool& cancelled, int materialMap = Cells * 2,
           bool wrapX = false, bool waterOnly = false, bool wrapZ = false,
           bool patchLocal = false);
// Height of the actual triangulated LOD surface, for joining it to loaded
// column boundaries independently of the current LOD resolution.
float meshHeight(const Patch& patch, SurfaceSampler& sampler, float x, float z);
using DetailedFn = std::function<bool(int, int)>;
// Layout is canonical. Columns may use any wrapped image, and join vertices
// are stored relative to the supplied origin in that image. `topology`
// selects the signed sphere path: layout and columns are then signed chart
// patches/columns and each tile is mapped through the joint-parity rule for
// sampling.
Mesh joinDetails(std::span<const Patch> layout,
                 std::span<const SurfaceBand> columns, SurfaceSampler& sampler,
                 const DetailedFn& detailed, int periodX = 0, int periodZ = 0,
                 Vec2i origin = {0, 0},
                 const SurfaceTopology* topology = nullptr);
}  // namespace TerrainLod
