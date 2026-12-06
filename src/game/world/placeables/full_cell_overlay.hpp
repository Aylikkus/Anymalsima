#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "world/placeables/placed_item_store.hpp"

namespace sky {
struct Column;
class Tile;
}  // namespace sky

// Immutable, revisioned projection of a placed store's certified full cells
// (docs/handoff/items.md, step 14).
//
// A full cell is a whole world tile explicitly declared opaque by an item
// author. It feeds sky/sunlight/block-light opacity and fluid barriers, while
// partial-cell furniture (books, chairs, lamps) contributes nothing here even
// though its collider still blocks characters.
//
// The overlay is plain spatial data: no ECS, Jolt, bgfx or Luau handles. The
// owner publishes a new immutable instance when the placed store changes; the
// sky heightmap, light snapshots and fluid solver consume it without taking
// locks on the store itself.
namespace anym::placeables {

struct FullCellChange {
    uint64_t revision = 0;
    // Chunk buckets whose overlay contents differ from the previous revision.
    std::vector<PlacedChunk> chunks;
};

class FullCellOverlay {
   public:
    static constexpr int ChunkSide = 16;
    static constexpr int ChunkCellCount = ChunkSide * ChunkSide * ChunkSide;

    FullCellOverlay() = default;
    // Normalizes the input into a deterministic, cell-sorted overlay. Duplicate
    // cells keep the lowest placed ID, matching FullCellSnapshot.
    explicit FullCellOverlay(std::vector<FullCell> cells,
                             uint64_t revision = 0);
    explicit FullCellOverlay(std::vector<WorldCell> cells,
                             uint64_t revision = 0);
    explicit FullCellOverlay(std::span<const WorldCell> cells,
                             uint64_t revision = 0);

    bool empty() const { return cells_.empty(); }
    uint64_t revision() const { return revision_; }
    std::span<const FullCell> cells() const { return cells_; }

    // Canonical world-cell lookup.
    bool contains(const WorldCell& cell) const;
    bool contains(int64_t x, int64_t y, int64_t z) const;
    const FullCell* find(const WorldCell& cell) const;

    // Sorted (lowest first) world Y values occupying one canonical column.
    std::span<const int64_t> column(int64_t x, int64_t z) const;
    std::optional<int64_t> columnTop(int64_t x, int64_t z) const;
    std::optional<WorldAabb> chunkBounds(const PlacedChunk& chunk) const;

    // Local Chunk::cell indices (0..4095) that are full in this bucket.
    std::span<const uint16_t> chunkCells(const PlacedChunk& chunk) const;
    bool hasChunk(const PlacedChunk& chunk) const;
    std::span<const PlacedChunk> chunks() const { return chunkView_; }
    bool chunkCell(const PlacedChunk& chunk, int index) const;

    static PlacedChunk chunkOf(const WorldCell& cell);
    static int localIndex(const WorldCell& cell);

   private:
    void rebuildIndex();

    std::vector<FullCell> cells_;
    std::map<PlacedChunk, std::vector<uint16_t>> chunks_;
    std::map<std::pair<int64_t, int64_t>, std::vector<int64_t>> columns_;
    std::vector<PlacedChunk> chunkView_;
    uint64_t revision_ = 0;
};

// Projects the authoritative store snapshot into its immutable obstruction
// overlay. Unknown definitions and inactive construction sites contribute
// nothing because the store's fullCellSnapshot() already excludes them.
FullCellOverlay buildFullCellOverlay(const FullCellSnapshot& snapshot);
FullCellOverlay buildFullCellOverlay(const PlacedItemStore& store);

// Chunk buckets whose contents differ between two successful publications.
// Empty overlays and removals are included through the union of occupied
// buckets, so callers can invalidate newly opened columns as well as darkened
// ones.
std::vector<PlacedChunk> changedFullCellChunks(const FullCellOverlay& before,
                                               const FullCellOverlay& after);

// Applies the overlay to one sky column. The base column is rebuilt only when
// this world column actually holds a full cell; otherwise it is returned
// unchanged. Overlay cells are opaque cubes and replace a partially
// transmitting run at the same height.
sky::Column applyFullCells(const sky::Column& base,
                           const FullCellOverlay& overlay, int64_t x,
                           int64_t z);

// Same, for one 16x16 chunk tile. Returns the input tile when the bucket has
// no full cells.
sky::Tile applyFullCells(const sky::Tile& base, const FullCellOverlay& overlay,
                         int32_t chunkX, int32_t chunkZ);

}  // namespace anym::placeables
