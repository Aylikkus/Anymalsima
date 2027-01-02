#pragma once

#include <array>
#include <cstdint>
#include <memory>

#include "world/consts.hpp"
#include "world/generation/caves/cave_path.hpp"
#include "world/generation/caves/cave_plan.hpp"
#include "world/topology/surface_topology.hpp"

// Cave shape sampler, step 4 of docs/handoff/caverns.md.
//
// The sampler turns planner candidates into the solid cells to remove. It
// answers one canonical column at a time with a compact list of disjoint air
// intervals, so stacked rooms, floors and ceilings survive. Shapes are built
// from nodes, local links, owned cross-region connections, dead-end spurs and
// walkable surface entrance routes. Chunk fields hold only the 16x16 columns
// of one chunk and the shapes overlapping it; there is never a world-sized
// voxel field.
namespace caves {

struct CaveAirInterval {
    int minY = 0;
    int maxY = -1;

    bool valid() const { return minY <= maxY; }
    int height() const { return valid() ? maxY - minY + 1 : 0; }
    bool contains(int y) const { return y >= minY && y <= maxY; }
};

inline constexpr int MaxCaveColumnIntervals = 16;

struct CaveColumnAir {
    std::array<CaveAirInterval, MaxCaveColumnIntervals> intervals{};
    int count = 0;
    // One bit per disjoint interval, indexed from the bottom.
    uint16_t soil = 0;

    bool soilAt(int y) const {
        for (int i = 0; i < count; ++i)
            if (intervals[i].minY == y + 1) return soil & (1u << i);
        return false;
    }

    bool empty() const { return count == 0; }
    bool containsAir(int y) const;
    bool overlaps(int y0, int y1) const;
    // A standing floor at the bottom of an interval with `clearance` air
    // tiles above it. The character is 1.7 tiles tall, so clearance 2 fits.
    bool supportsFeet(int feetY, int clearance = 2) const;
    int walkableFloorCount(int clearance = 2) const;

    const CaveAirInterval* begin() const { return intervals.data(); }
    const CaveAirInterval* end() const { return intervals.data() + count; }
};

// Simplified geometry handed to the distant cave LOD. It mirrors the exact
// sampler's owner shapes (so far walls follow the same corridors and mouth
// routes) while the LOD may rasterize chambers as conservative ellipsoids.
struct CaveLodShape {
    enum class Type : uint8_t { Chamber, Corridor };
    Type type = Type::Chamber;
    double anchorX = 0, anchorZ = 0;
    double radiusX = 0, radiusZ = 0, verticalRadius = 0;
    int centerY = 0;
    std::vector<path::PathVertex> path;
    double wallNoiseAmplitude = 0;
    bool opensRoof = false;
    double minX = 0, maxX = 0, minZ = 0, maxZ = 0;
    int minY = 0, maxY = -1;
};

// Air intervals of one canonical chunk, indexed by the canonical chunk's
// local column. Copying returns the small per-chunk table only.
class CaveChunkField {
   public:
    CaveChunkField() = default;

    int64_t chunkX() const { return chunkX_; }
    int64_t chunkZ() const { return chunkZ_; }
    bool empty() const { return empty_; }
    int minY() const { return minY_; }
    int maxY() const { return maxY_; }

    // x/z are canonical tile coordinates inside this chunk.
    const CaveColumnAir& column(int64_t x, int64_t z) const;

   private:
    friend class CaveSampler;

    int64_t chunkX_ = 0;
    int64_t chunkZ_ = 0;
    bool empty_ = true;
    int minY_ = 1;
    int maxY_ = 0;
    std::array<CaveColumnAir, WorldWrap::ChunkSize * WorldWrap::ChunkSize>
        columns_{};
};

namespace tuning {
// Passage dimensions are the initial tuning values from step 4: narrow
// passages are 2-4 tiles wide (half-width ~1-2), chambers keep the planner
// radius, entrances follow a descending walkable corridor.
inline constexpr double PassageHalfWidthMin = 1.0;
inline constexpr double PassageHalfWidthMax = 1.7;
inline constexpr double SpurHalfWidthMin = 0.75;
inline constexpr double SpurHalfWidthMax = 1.2;
inline constexpr double EntranceHalfWidth = 1.75;

inline constexpr int PassageHeight = 4;
inline constexpr int SpurHeight = 3;
inline constexpr int MinimumHeadroom = 2;
inline constexpr double MaxFloorGrade = .40;

inline constexpr double WallNoiseAmplitude = .35;
inline constexpr double ChamberNoiseAmplitude = .22;
inline constexpr double WallNoiseScale = 11.0;
inline constexpr double WallDetailScale = 4.5;

inline constexpr int LinkMaxHorizontal = 176;
inline constexpr double LocalLinkMaxDistance = 168.0;
inline constexpr double BranchChance = .34;
inline constexpr int BranchLengthMin = 12;
inline constexpr int BranchLengthMax = 28;
inline constexpr double VerticalLinkChance = .4;
inline constexpr double VerticalLinkHorizontal = 22.0;

inline constexpr double EntranceInwardMin = 32.0;
inline constexpr double EntranceInwardMax = 58.0;
inline constexpr double EntranceOpeningRadius = 2.5;

inline constexpr int WetBuffer = 5;
inline constexpr int WetBankBuffer = 4;
inline constexpr int SiteBuffer = 2;
}  // namespace tuning

// Builds and queries cave shapes. The sampler is immutable after construction
// and thread-safe; only a bounded owner-shape cache is synchronized. The
// planner (and its terrain callback) must outlive the sampler.
class CaveSampler {
   public:
    explicit CaveSampler(const CavePlanner& planner, CaveTerrain exact = {});
    ~CaveSampler();

    CaveSampler(const CaveSampler&) = delete;
    CaveSampler& operator=(const CaveSampler&) = delete;

    const CavePlanner& planner() const { return planner_; }
    const SurfaceTopology& topology() const { return planner_.topology(); }
    const CaveTerrain& terrain() const { return planner_.terrain(); }

    // Canonical terrain query used by roof and wet/site protection.
    CaveColumn terrainAt(int64_t x, int64_t z) const;

    // Build the air intervals of one canonical chunk. Out-of-range chunks
    // return an empty field.
    CaveChunkField buildChunk(int64_t chunkX, int64_t chunkZ) const;

    // Convenience for a single canonical column; builds its chunk field once.
    CaveColumnAir column(int64_t x, int64_t z) const;

   private:
    friend class Fields;
    struct Impl;
    std::unique_ptr<Impl> impl_;
    const CavePlanner& planner_;
};

// Shared by all terrain jobs of one stationary gameplay World. Like the
// surface sampler this borrows the immutable map for its entire lifetime.
class Fields {
   public:
    explicit Fields(const World& world);
    ~Fields();
    std::shared_ptr<const CaveChunkField> chunk(int x, int z) const;
    CaveColumnAir column(int x, int z) const;
    // Fast surface rejection: only columns near an entrance mouth can have
    // roof-opening air at the generated surface.
    bool entrance(int x, int z, int surface) const;
    // Resolved catalog ID for an open entrance, or -1 for a rejected site.
    int entranceFeature(const CaveNode& node) const;
    // Exact owner shapes converted for the distant simplified cave shell.
    std::vector<CaveLodShape> farShapes(int64_t regionX, int64_t regionZ) const;
    const CavePlanner& planner() const;

   private:
    struct State;
    std::unique_ptr<State> state;
};

}  // namespace caves
