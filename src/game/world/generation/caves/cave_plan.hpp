#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "world/consts.hpp"
#include "world/topology/surface_field.hpp"
#include "world/topology/surface_topology.hpp"

class World;

// Cavern plan, step 3 of docs/handoff/caverns.md.
//
// The planner decides where cave systems may grow before any voxel is carved.
// It owns no world-sized storage: every region plan and every owned
// cross-region connection is derived lazily from the dedicated cave seed
// stream, the topology and the immutable terrain query. Nothing here needs to
// be saved; the saved seed, topology, dimensions and terrain/hydrology inputs
// reproduce the same plan. Callers may cache results, but the planner itself is
// const and thread-safe when the terrain callback is.
namespace caves {

// Carving and candidate depth bounds from step 4. Y=0-15 stays intact and a
// rock roof is kept below the local surface unless an entrance opens it.
inline constexpr int MinCarveY = 16;
inline constexpr int RoofKeep = 4;

// A dedicated stream derived from the world's master seed. These salts do not
// consume or change WorldGenSettings::fromSeed's existing terrain streams.
enum class SeedStream : uint64_t {
    Density = 1,
    Layout = 2,
    Entrance = 3,
    Connection = 4,
    Shape = 5,
    WallNoise = 6,
};

struct Seeds {
    uint32_t density = 0;
    uint32_t layout = 0;
    uint32_t entrance = 0;
    uint32_t connection = 0;
    uint32_t shape = 0;
    uint32_t wallNoise = 0;
};

uint32_t streamSeed(uint64_t worldSeed, SeedStream stream);
Seeds seedsFor(uint64_t worldSeed);

// One canonical column's generated terrain answer. `x/z` passed to a terrain
// callback are canonical tile coordinates in [0, period). waterTopY is the
// wet surface height, or -1 when the column is dry.
struct CaveColumn {
    int surfaceY = 0;
    int waterTopY = -1;
    bool protectedSite = false;
    // Molten or volcanic-vent columns stay solid with a protected buffer, so
    // carving can never expose lava, a vent or a protected structure site.
    bool lava = false;
    bool vent = false;
    // A dry exposed hillside or mountain face where a walking entrance may be
    // considered. Formation shape and exact clearance are decided in step 4.
    bool hillside = false;
};

using CaveTerrain = std::function<CaveColumn(int64_t x, int64_t z)>;

// Macro region adapter for planning against a generated map without sampling
// chunks. Terrain height is the region's land height, wet columns are those
// below sea level, and hillside uses the regional land class plus a seam-aware
// height step to neighbouring regions. Step 4 replaces this with an exact
// terrain/hydrology sampler for entrance validation and rock protection.
CaveTerrain worldCaveTerrain(const World& world);

// Broad continuous cave density in [0,1]. Torus noise repeats through the
// topology's periods; sphere noise is evaluated on the shared unit direction,
// so both shapes are continuous across wraps and atlas face edges. Values at
// or above threshold() are eligible for cave candidates.
class CaveDensityField {
   public:
    CaveDensityField() = default;
    CaveDensityField(const SurfaceTopology& topology, uint64_t worldSeed);

    double at(double x, double z) const;
    double threshold() const;
    uint32_t seed() const { return seed_; }
    const SurfaceTopology& topology() const { return topology_; }

   private:
    SurfaceTopology topology_{};
    SurfaceField field_{};
    uint32_t seed_ = 0;
};

enum class CaveNodeKind : uint8_t {
    Chamber = 0,
    Junction = 1,
    Entrance = 2,
};

// One candidate in a canonical region. The ID encodes the canonical region,
// kind and deterministic slot, so it is stable for a seed and never depends on
// generation order. Positions are canonical atlas tile coordinates. Entrance
// nodes anchor at their deep junction depth (centerY) and open at surfaceY.
struct CaveNode {
    uint64_t id = 0;
    CaveNodeKind kind = CaveNodeKind::Chamber;
    int regionX = 0;
    int regionZ = 0;
    double x = 0;
    double z = 0;
    int centerY = 0;
    int minY = 0;
    int maxY = 0;
    int surfaceY = -1;
    double radius = 0;
    double verticalRadius = 0;
    uint32_t seed = 0;
};

// One cross-region connection. Exactly one endpoint's region owns the edge;
// the owner is the lexicographically smaller canonical region. `dirX/dirZ` is
// the unit horizontal direction from -> to in the from endpoint's canonical
// chart frame, computed through the topology's nearest image. The connection
// bounds are the endpoint segment expanded by influenceRadius().
struct CaveConnection {
    uint64_t id = 0;
    uint64_t fromId = 0;
    uint64_t toId = 0;
    int ownerRegionX = 0;
    int ownerRegionZ = 0;
    double fromX = 0;
    double fromZ = 0;
    double toX = 0;
    double toZ = 0;
    int fromY = 0;
    int toY = 0;
    int minY = 0;
    int maxY = 0;
    double radius = 0;
    double length = 0;
    double dirX = 0;
    double dirZ = 0;
    uint32_t seed = 0;

    double influenceRadius() const;
};

// Compact candidate list of one canonical region, plus its depth bounds.
struct CaveRegionPlan {
    int regionX = 0;
    int regionZ = 0;
    std::vector<CaveNode> nodes;
    int minY = WORLD_HEIGHT_Y;
    int maxY = -1;

    bool empty() const { return nodes.empty(); }
    bool overlapsSlab(int y0, int y1) const {
        return !empty() && minY <= y1 && maxY >= y0;
    }
};

// All candidates and owned connections whose bounds overlap one requested
// chunk rectangle, optionally filtered to a slab's Y range. Results carry
// canonical coordinates and stable IDs, sorted by ID.
struct CaveChunkPlan {
    std::vector<CaveNode> nodes;
    std::vector<CaveConnection> connections;
    int minY = WORLD_HEIGHT_Y;
    int maxY = -1;

    bool empty() const { return nodes.empty() && connections.empty(); }
    bool overlapsSlab(int y0, int y1) const {
        return !empty() && minY <= y1 && maxY >= y0;
    }
};

namespace tuning {
inline constexpr double DensityThreshold = 0.62;
inline constexpr int DensityScale = 360;
inline constexpr int DensityDetailScale = 112;
inline constexpr double CandidateMargin = 8.0;

inline constexpr int ChamberSlots = 4;
inline constexpr double ChamberRadiusMin = 10.0;
inline constexpr double ChamberRadiusMax = 24.0;
inline constexpr double ChamberVerticalMin = 6.0;
inline constexpr double ChamberVerticalMax = 14.0;

inline constexpr int JunctionSlots = 2;
inline constexpr double JunctionDensitySlack = 0.02;
inline constexpr double JunctionRadiusMin = 4.0;
inline constexpr double JunctionRadiusMax = 8.0;
inline constexpr double JunctionVerticalMin = 3.0;
inline constexpr double JunctionVerticalMax = 6.0;

inline constexpr double EntranceChance = 0.28;
inline constexpr int EntranceTries = 4;
inline constexpr double EntranceDensityThreshold = 0.60;
inline constexpr int EntranceDeepMin = 48;
inline constexpr int EntranceDeepMax = 176;
inline constexpr double EntranceRadius = 6.0;

inline constexpr int LinkRegionRadius = 2;
inline constexpr double MaxLinkDistance = 196.0;
inline constexpr double MaxLinkDrop = 96.0;
inline constexpr double LinkRadiusMin = 2.5;
inline constexpr double LinkRadiusMax = 4.5;
inline constexpr double LinkWindingMargin = 8.0;

// Regions searched around a requested chunk for nearby owners. Two regions
// cover the full MaxLinkDistance reach plus the passage winding margin.
inline constexpr int OwnerSearchRegionRadius = 2;
}  // namespace tuning

class CavePlanner {
   public:
    CavePlanner(const SurfaceTopology& topology, int widthRegions,
                int heightRegions, uint64_t worldSeed, CaveTerrain terrain);

    // Uses the world's topology/dimensions and the macro region adapter.
    // The terrain callback borrows the world, which must outlive the planner.
    static CavePlanner forWorld(const World& world);

    const SurfaceTopology& topology() const { return topology_; }
    const CaveDensityField& density() const { return density_; }
    const CaveTerrain& terrain() const { return terrain_; }
    const Seeds& seeds() const { return seeds_; }
    uint64_t worldSeed() const { return worldSeed_; }
    int widthRegions() const { return widthRegions_; }
    int heightRegions() const { return heightRegions_; }
    bool validRegion(int64_t regionX, int64_t regionZ) const {
        return regionX >= 0 && regionZ >= 0 && regionX < widthRegions_ &&
               regionZ < heightRegions_;
    }

    // Lazily derived candidate list for one canonical region.
    CaveRegionPlan regionPlan(int64_t regionX, int64_t regionZ) const;

    // Connections owned by one canonical region. Every cross-region edge is
    // emitted by exactly one owner (the lexicographically smaller canonical
    // region). Sorted by stable edge ID.
    std::vector<CaveConnection> connectionsOwnedBy(int64_t regionX,
                                                   int64_t regionZ) const;

    // Query the chunk column at canonical chunk (chunkX, chunkZ). Only
    // elements whose horizontal bounds overlap the chunk and whose depth range
    // overlaps [minY,maxY] are returned. Out-of-range chunks yield an empty
    // plan. Nearby owners are queried even when the chunk's own region has no
    // local starts.
    CaveChunkPlan queryChunk(int64_t chunkX, int64_t chunkZ,
                             int minY = MinCarveY,
                             int maxY = WORLD_HEIGHT_Y - 1) const;

   private:
    struct PlanCache;

    CaveRegionPlan buildRegionPlan(int64_t regionX, int64_t regionZ) const;
    std::vector<CaveConnection> buildConnectionsOwnedBy(int64_t regionX,
                                                        int64_t regionZ,
                                                        PlanCache& plans) const;

    SurfaceTopology topology_{};
    int widthRegions_ = 0;
    int heightRegions_ = 0;
    uint64_t worldSeed_ = 0;
    Seeds seeds_{};
    CaveDensityField density_{};
    CaveTerrain terrain_;
};

}  // namespace caves
