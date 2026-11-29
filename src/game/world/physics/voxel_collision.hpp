#pragma once

#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "physics/physics.hpp"
#include "world/chunk/chunk_manager.hpp"

// Owns disposable Jolt static colliders for the world volume around a moving
// consumer. The renderer, mesh upload state and region files play no part:
// a cell is collidable as soon as its ChunkManager snapshot is Ready.
//
// One static compound body is created per resident chunk. Full cubes are
// merged into boxes; shaped and compound cells contribute one convex hull per
// solid part. subShape -> cell resolution is kept for impacts that need the
// owning tile.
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
    void clear();

    bool built() const { return built_; }
    uint64_t revision() const { return revision_; }
    // Chunk owning a collider body's stable user data, or null.
    const ChunkCoord* chunkFor(uint64_t userData) const;
    // True when the chunk owning this cell has a collider in the current
    // window. A missing body means the slab is unknown or rebuilding.
    bool hasBodyFor(TilePos pos) const;
    // Cell and piece owning a world-space contact against collider user data.
    // Resolves against the chunk snapshot the collider was built from.
    struct HitCell {
        TilePos pos;
        tile_geometry::PieceId piece = 0;
        bool valid = false;
    };
    HitCell cellAt(uint64_t userData, physics::Vec3 point) const;

   private:
    struct Body {
        uint32_t id = 0;
        ChunkCoord coord;
        uint64_t key = 0;
    };
    ChunkManager& chunks;
    physics::World* world_ = nullptr;
    std::vector<Body> bodies;
    std::unordered_map<uint64_t,
                       std::vector<std::pair<TilePos, tile_geometry::PieceId>>>
        bodyCells;
    std::unordered_map<uint64_t, ChunkCoord> bodyCoords;
    std::unordered_set<ChunkCoord> bodyChunkSet;
    uint64_t revision_ = 0;
    uint64_t nextBodyKey = 1;
    bool built_ = false;
};
