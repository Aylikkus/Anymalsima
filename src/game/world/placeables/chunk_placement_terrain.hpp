#pragma once

#include <cstdint>
#include <limits>
#include <optional>

#include "world/chunk/chunk_manager.hpp"
#include "world/placeables/placement.hpp"

// Bridges the owner-thread chunk query to placement validation. A cell in an
// unloaded, queued or unready chunk is unknown rather than air, so a preview
// cannot pretend a missing slab is empty.
namespace anym::placeables {

class ChunkPlacementTerrain final : public PlacementTerrain {
   public:
    explicit ChunkPlacementTerrain(ChunkManager& chunks) : chunks_(chunks) {}

    // ChunkManager has no cheap global solid stamp. Zero disables the
    // commit-time terrain comparison; the caller still owns the same-thread
    // preview/commit window and the store revision check remains active.
    uint64_t revision() const override { return 0; }

    std::optional<bool> solidAt(int64_t x, int64_t y,
                                int64_t z) const override {
        if (x < std::numeric_limits<int>::min() ||
            x > std::numeric_limits<int>::max() ||
            y < std::numeric_limits<int>::min() ||
            y > std::numeric_limits<int>::max() ||
            z < std::numeric_limits<int>::min() ||
            z > std::numeric_limits<int>::max())
            return std::nullopt;
        const auto cell = chunks_.solidCellAt(TilePos{int(x), int(y), int(z)});
        if (!cell) return std::nullopt;
        return cell->cell.hasSolid();
    }

    std::optional<bool> liquidAt(int64_t x, int64_t y,
                                 int64_t z) const override {
        if (x < std::numeric_limits<int>::min() ||
            x > std::numeric_limits<int>::max() ||
            y < std::numeric_limits<int>::min() ||
            y > std::numeric_limits<int>::max() ||
            z < std::numeric_limits<int>::min() ||
            z > std::numeric_limits<int>::max())
            return std::nullopt;
        const Tile* tile = chunks_.tileAt(int(x), int(y), int(z));
        if (!tile) return std::nullopt;
        return tile->isLiquid();
    }

   private:
    ChunkManager& chunks_;
};

}  // namespace anym::placeables
