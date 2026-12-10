#pragma once

#include <cstdint>
#include <limits>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "physics/physics.hpp"
#include "world/chunk/chunk_manager.hpp"
#include "world/topology/surface_topology.hpp"

// Owns disposable Jolt static colliders for the world volume around a moving
// consumer. The renderer, mesh upload state and region files play no part:
// a cell is collidable as soon as its ChunkManager snapshot is Ready.
//
// One collision slab of static compound bodies is created per resident signed
// chunk image. A sphere's Rotate180 image is one canonical snapshot drawn and
// collided at the mirrored unwrapped origin, so its bodies carry the half-turn
// pose. Full cubes are merged into boxes; shaped and compound cells contribute
// one convex hull per solid part. subShape -> cell resolution is kept for
// impacts that need the owning tile.
class VoxelCollision {
   public:
    explicit VoxelCollision(ChunkManager& chunks);
    ~VoxelCollision();
    VoxelCollision(const VoxelCollision&) = delete;
    VoxelCollision& operator=(const VoxelCollision&) = delete;

    // Rebuild only when a cell, its shape/piece revision, environmental cover
    // or the resident set within the window changed. `radiusChunks` is the
    // half-extent of the chunk window around `center`.
    void refresh(physics::World& world, physics::Vec3 center,
                 int radiusChunks = 4);
    void refresh(physics::World& world, std::span<const physics::Vec3> centers,
                 int radiusChunks);
    // Upper bound for building new static slabs in one refresh. Bodies stay
    // suspended until their slabs exist, so a huge swept area is streamed
    // over several frames instead of stalling one. Infinite by default.
    void setBuildBudget(double milliseconds) { buildBudgetMs = milliseconds; }
    void clear();

    uint64_t revision() const { return revision_; }
    size_t slabCount() const { return slabs.size(); }
    // A ready empty slab is safe to enter, just like one with colliders.
    bool readyAt(physics::Vec3 point) const;
    // Cell and piece owning a world-space contact against collider user data.
    // Resolves against the chunk snapshot the collider was built from.
    struct HitCell {
        TilePos pos;
        tile_geometry::PieceId piece = 0;
        bool valid = false;
    };
    HitCell cellAt(uint64_t userData, physics::Vec3 point) const;

   private:
    struct Slab {
        ChunkCoord coord;
        SurfaceTurn turn = SurfaceTurn::Identity;
        uint64_t revision;
        std::shared_ptr<const ChunkEnvironment> environment;
        physics::Vec3 origin;
        std::vector<std::pair<uint32_t, uint64_t>> bodies;
        std::vector<std::pair<TilePos, tile_geometry::PieceId>> cells;
        // Dense cell -> index into `cells`, so a contact resolves its owning
        // tile in constant time instead of scanning up to 4096 entries.
        std::vector<int32_t> lookup;
        bool complete = true;
    };
    ChunkManager& chunks;
    physics::World* world_ = nullptr;
    std::unordered_map<TilePos, Slab> slabs;
    std::unordered_map<uint64_t, TilePos> bodyCoords;
    double buildBudgetMs = std::numeric_limits<double>::infinity();
    uint64_t revision_ = 0;
    uint64_t nextBodyKey = 1;
};
