#pragma once

#include "actions/action_service.hpp"
#include "items/block.hpp"
#include "serialization/data_storage_api.hpp"

class ChunkManager;
class WorldEditor;

// Concrete world adapter for break actions. It reads the live tile and block
// definition, resolves living tree wood to its species target, and commits
// removals through WorldEditor so the existing tree cut rules run. Main
// thread only, like ChunkManager and WorldEditor.
namespace anym::actions {

class EditorActionEnvironment final : public ActionEnvironment {
   public:
    EditorActionEnvironment(ChunkManager& chunks, WorldEditor& editor,
                            const DataStorage<Block>& blocks);

    TilePos canonicalTile(TilePos tile) const override;
    std::optional<ActionTarget> breakTarget(TilePos tile,
                                            std::string& reason) const override;
    bool breakBlock(TilePos tile, std::string& reason) override;

   private:
    const Tree* ownerTree(const Block& block, TilePos tile) const;

    ChunkManager& chunks_;
    WorldEditor& editor_;
    const DataStorage<Block>& blocks_;
};

}  // namespace anym::actions
