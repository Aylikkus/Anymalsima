#include "world/placeables/full_cell_overlay.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <tuple>

#include "world/sky/sky_column.hpp"

namespace anym::placeables {
namespace {

static_assert(FullCellOverlay::ChunkSide == Chunk::SIZE_X &&
                  FullCellOverlay::ChunkSide == Chunk::SIZE_Y &&
                  FullCellOverlay::ChunkSide == Chunk::SIZE_Z,
              "full-cell overlay chunk indexing must match Chunk");

int64_t floorDiv(int64_t value, int64_t divisor) {
    const int64_t quotient = value / divisor;
    return (value % divisor) < 0 ? quotient - 1 : quotient;
}

int64_t floorMod(int64_t value, int64_t divisor) {
    const int64_t remainder = value % divisor;
    return remainder < 0 ? remainder + divisor : remainder;
}

}  // namespace

FullCellOverlay::FullCellOverlay(std::vector<FullCell> cells, uint64_t revision)
    : cells_(std::move(cells)), revision_(revision) {
    rebuildIndex();
}

FullCellOverlay::FullCellOverlay(std::span<const WorldCell> cells,
                                 uint64_t revision)
    : revision_(revision) {
    cells_.reserve(cells.size());
    for (const WorldCell& cell : cells) cells_.push_back({cell, 0});
    rebuildIndex();
}

FullCellOverlay::FullCellOverlay(std::vector<WorldCell> cells,
                                 uint64_t revision)
    : FullCellOverlay(std::span<const WorldCell>(cells), revision) {}

void FullCellOverlay::rebuildIndex() {
    std::sort(cells_.begin(), cells_.end(),
              [](const FullCell& a, const FullCell& b) {
                  if (a.cell != b.cell) return a.cell < b.cell;
                  return a.owner < b.owner;
              });
    cells_.erase(std::unique(cells_.begin(), cells_.end(),
                             [](const FullCell& a, const FullCell& b) {
                                 return a.cell == b.cell;
                             }),
                 cells_.end());

    chunks_.clear();
    columns_.clear();
    for (const FullCell& cell : cells_) {
        const PlacedChunk chunk = chunkOf(cell.cell);
        chunks_[chunk].push_back(uint16_t(localIndex(cell.cell)));
        columns_[{cell.cell.x, cell.cell.z}].push_back(cell.cell.y);
    }
    chunkView_.clear();
    chunkView_.reserve(chunks_.size());
    for (auto& [chunk, cells] : chunks_) {
        std::sort(cells.begin(), cells.end());
        chunkView_.push_back(chunk);
    }
}

bool FullCellOverlay::contains(const WorldCell& cell) const {
    return find(cell) != nullptr;
}

bool FullCellOverlay::contains(int64_t x, int64_t y, int64_t z) const {
    return contains(WorldCell{x, y, z});
}

const FullCell* FullCellOverlay::find(const WorldCell& cell) const {
    const auto found =
        std::lower_bound(cells_.begin(), cells_.end(), cell,
                         [](const FullCell& entry, const WorldCell& value) {
                             return entry.cell < value;
                         });
    return found != cells_.end() && found->cell == cell ? &*found : nullptr;
}

std::span<const int64_t> FullCellOverlay::column(int64_t x, int64_t z) const {
    const auto found = columns_.find({x, z});
    if (found == columns_.end()) return {};
    return found->second;
}

std::optional<int64_t> FullCellOverlay::columnTop(int64_t x, int64_t z) const {
    const auto cells = column(x, z);
    if (cells.empty()) return std::nullopt;
    return cells.back();
}

std::optional<WorldAabb> FullCellOverlay::chunkBounds(
    const PlacedChunk& chunk) const {
    const auto found = chunks_.find(chunk);
    if (found == chunks_.end() || found->second.empty()) return std::nullopt;
    const int64_t baseX = int64_t(chunk.x) * ChunkSide;
    const int64_t baseY = int64_t(chunk.y) * ChunkSide;
    const int64_t baseZ = int64_t(chunk.z) * ChunkSide;
    WorldAabb bounds;
    bounds.min = {std::numeric_limits<double>::infinity(),
                  std::numeric_limits<double>::infinity(),
                  std::numeric_limits<double>::infinity()};
    bounds.max = {-std::numeric_limits<double>::infinity(),
                  -std::numeric_limits<double>::infinity(),
                  -std::numeric_limits<double>::infinity()};
    for (const uint16_t index : found->second) {
        const int x = index % ChunkSide;
        const int y = (index / ChunkSide) % ChunkSide;
        const int z = index / (ChunkSide * ChunkSide);
        const double wx = double(baseX + x);
        const double wy = double(baseY + y);
        const double wz = double(baseZ + z);
        bounds.min.x = std::min(bounds.min.x, wx);
        bounds.min.y = std::min(bounds.min.y, wy);
        bounds.min.z = std::min(bounds.min.z, wz);
        bounds.max.x = std::max(bounds.max.x, wx + 1.0);
        bounds.max.y = std::max(bounds.max.y, wy + 1.0);
        bounds.max.z = std::max(bounds.max.z, wz + 1.0);
    }
    return bounds;
}

std::span<const uint16_t> FullCellOverlay::chunkCells(
    const PlacedChunk& chunk) const {
    const auto found = chunks_.find(chunk);
    if (found == chunks_.end()) return {};
    return found->second;
}

bool FullCellOverlay::hasChunk(const PlacedChunk& chunk) const {
    return chunks_.contains(chunk);
}

bool FullCellOverlay::chunkCell(const PlacedChunk& chunk, int index) const {
    const auto cells = chunkCells(chunk);
    return !cells.empty() &&
           std::binary_search(cells.begin(), cells.end(), uint16_t(index));
}

PlacedChunk FullCellOverlay::chunkOf(const WorldCell& cell) {
    return {int32_t(floorDiv(cell.x, ChunkSide)),
            int32_t(floorDiv(cell.y, ChunkSide)),
            int32_t(floorDiv(cell.z, ChunkSide))};
}

int FullCellOverlay::localIndex(const WorldCell& cell) {
    const int x = int(floorMod(cell.x, ChunkSide));
    const int y = int(floorMod(cell.y, ChunkSide));
    const int z = int(floorMod(cell.z, ChunkSide));
    return (z * ChunkSide + y) * ChunkSide + x;
}

FullCellOverlay buildFullCellOverlay(const FullCellSnapshot& snapshot) {
    return FullCellOverlay(snapshot.cells, snapshot.revision);
}

FullCellOverlay buildFullCellOverlay(const PlacedItemStore& store) {
    return buildFullCellOverlay(store.fullCellSnapshot());
}

std::vector<PlacedChunk> changedFullCellChunks(const FullCellOverlay& before,
                                               const FullCellOverlay& after) {
    std::vector<PlacedChunk> changed;
    const auto first = before.chunks();
    const auto second = after.chunks();
    size_t i = 0, j = 0;
    while (i < first.size() || j < second.size()) {
        if (j == second.size() || (i < first.size() && first[i] < second[j])) {
            changed.push_back(first[i++]);
        } else if (i == first.size() || second[j] < first[i]) {
            changed.push_back(second[j++]);
        } else {
            const auto a = before.chunkCells(first[i]);
            const auto b = after.chunkCells(second[j]);
            if (!std::ranges::equal(a, b)) changed.push_back(first[i]);
            ++i;
            ++j;
        }
    }
    return changed;
}

sky::Column applyFullCells(const sky::Column& base,
                           const FullCellOverlay& overlay, int64_t x,
                           int64_t z) {
    const auto cells = overlay.column(x, z);
    if (cells.empty()) return base;

    int from = base.top();
    const int64_t highest = cells.back();
    if (highest > from) {
        from = highest > std::numeric_limits<int>::max()
                   ? std::numeric_limits<int>::max()
                   : int(highest);
    }
    if (from == sky::None) return base;
    return sky::scanColumn(from, 0, [&](int y) {
        const auto found =
            std::lower_bound(cells.begin(), cells.end(), int64_t(y));
        if (found != cells.end() && *found == int64_t(y))
            return voxel_light::Cell(sky::Opaque);
        return base.cellAt(y);
    });
}

sky::Tile applyFullCells(const sky::Tile& base, const FullCellOverlay& overlay,
                         int32_t chunkX, int32_t chunkZ) {
    bool any = false;
    std::array<sky::Column, sky::Tile::Size> columns;
    for (int i = 0; i < sky::Tile::Size; ++i) {
        const int64_t x = int64_t(chunkX) * FullCellOverlay::ChunkSide +
                          (i % FullCellOverlay::ChunkSide);
        const int64_t z = int64_t(chunkZ) * FullCellOverlay::ChunkSide +
                          (i / FullCellOverlay::ChunkSide);
        const sky::Column previous = base.column(i);
        columns[size_t(i)] = applyFullCells(previous, overlay, x, z);
        any |= !(columns[size_t(i)] == previous);
    }
    return any ? sky::Tile(columns) : base;
}

}  // namespace anym::placeables
