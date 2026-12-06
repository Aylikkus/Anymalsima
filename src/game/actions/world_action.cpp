#include "actions/world_action.hpp"

#include <climits>
#include <string>

#include "world/chunk/chunk_manager.hpp"
#include "world/editing/world_editor.hpp"
#include "world/trees/tree_generator.hpp"

namespace anym::actions {
namespace {

const char* editStatusText(EditStatus status) {
    switch (status) {
        case EditStatus::Applied:
            return "applied";
        case EditStatus::Unchanged:
            return "the block did not change";
        case EditStatus::NotLoaded:
            return "the chunk is not loaded";
        case EditStatus::Occupied:
            return "the cell is occupied";
        case EditStatus::Empty:
            return "the cell has no solid block";
        case EditStatus::InvalidBlock:
            return "the block definition is invalid";
        case EditStatus::Blocked:
            return "a plant blocks the edit";
    }
    return "unknown edit status";
}

}  // namespace

EditorActionEnvironment::EditorActionEnvironment(
    ChunkManager& chunks, WorldEditor& editor, const DataStorage<Block>& blocks)
    : chunks_(chunks), editor_(editor), blocks_(blocks) {}

TilePos EditorActionEnvironment::canonicalTile(TilePos tile) const {
    const WorldWrap wrap = chunks_.wrap();
    TilePos canonical = tile;
    canonical.x = int(wrap.wrapTile(tile.x));
    canonical.z = int(wrap.wrapTileZ(tile.z));
    return canonical;
}

const Tree* EditorActionEnvironment::ownerTree(const Block& block,
                                               TilePos tile) const {
    const auto column = chunks_.treeColumn(unsigned(tile.x / Chunk::SIZE_X),
                                           unsigned(tile.z / Chunk::SIZE_Z));
    if (!column) return nullptr;
    const Tree* best = nullptr;
    int64_t nearest = INT64_MAX;
    for (const TreeColumn::Entry& entry : column->trees) {
        const TreeInstance& tree = *entry.tree;
        const TreeSpeciesRule* rule = chunks_.treeSpecies().find(tree.species);
        if (!rule || !rule->ownsWood(block.id)) continue;
        const int shift = entry.anchor.x - tree.anchor.x;
        const auto& box = tree.wood;
        if (tile.x < box.x0 + shift || tile.x >= box.x1 + shift ||
            tile.y < box.y0 || tile.y >= box.y1 || tile.z < box.z0 ||
            tile.z >= box.z1)
            continue;
        const int64_t dx = tile.x - entry.anchor.x;
        const int64_t dz = tile.z - entry.anchor.z;
        const int64_t distance = dx * dx + dz * dz;
        if (distance < nearest) {
            nearest = distance;
            best = &rule->species;
        }
    }
    return best;
}

std::optional<ActionTarget> EditorActionEnvironment::breakTarget(
    TilePos tile, std::string& reason) const {
    const TilePos canonical = canonicalTile(tile);
    const Tile* live = chunks_.tileAt(canonical.x, canonical.y, canonical.z);
    if (!live) {
        reason = "target chunk is not loaded";
        return std::nullopt;
    }
    if (live->block_id == 0) {
        reason = "target is air";
        return std::nullopt;
    }
    if (live->isLiquid()) {
        reason = "target is liquid";
        return std::nullopt;
    }
    const Block& block = blocks_.get(live->block_id);
    const ChunkCoord coord{unsigned(canonical.x / Chunk::SIZE_X),
                           unsigned(canonical.y / Chunk::SIZE_Y),
                           unsigned(canonical.z / Chunk::SIZE_Z)};
    const uint64_t revision = chunks_.collisionRevision(coord);
    if (block.properties.natural_growth)
        return livingWoodActionTarget(block, ownerTree(block, canonical),
                                      revision);
    return blockActionTarget(block, revision);
}

bool EditorActionEnvironment::breakBlock(TilePos tile, std::string& reason) {
    const TilePos canonical = canonicalTile(tile);
    const EditStatus status = editor_.removeBlock(canonical);
    if (status == EditStatus::Applied) return true;
    reason = editStatusText(status);
    return false;
}

}  // namespace anym::actions
