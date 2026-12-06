#pragma once

#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "items/block.hpp"
#include "items/tree.hpp"

// One native world object a tool or station can act on. Definitions never see
// model data or Luau: matching is by stable target tags plus native hardness
// and tree rules.
namespace anym::actions {

struct ActionTarget {
    // Stable content key: the block key, or the species key for tree wood.
    std::string key;
    // The wood block key for a tree target; empty for an ordinary block.
    std::string block_key;
    std::string species;
    std::vector<std::string> tags;
    int hardness = 0;
    // Current world revision expected by an action (step 14 revalidates it).
    uint64_t revision = 0;
    bool tree_wood = false;
    const Tree* tree = nullptr;

    bool hasTag(std::string_view tag) const {
        return std::find(tags.begin(), tags.end(), tag) != tags.end();
    }

    // Any overlap accepts, matching a capability's target_tags list.
    bool accepts(const std::vector<std::string>& accepted) const {
        if (accepted.empty()) return false;
        for (const std::string& tag : accepted)
            if (hasTag(tag)) return true;
        return false;
    }
};

inline ActionTarget blockActionTarget(const Block& block,
                                      uint64_t revision = 0) {
    ActionTarget target;
    target.key = block.name;
    target.block_key = block.name;
    target.tags = block.target_tags;
    target.hardness = block.properties.hardness;
    target.revision = revision;
    return target;
}

// Living wood without a resolved species is still a valid target: a loaded
// natural-growth block can be queried while its region tree job has not
// produced the column yet. Tree rules stay native once the species is known.
inline ActionTarget livingWoodActionTarget(const Block& block, const Tree* tree,
                                           uint64_t revision = 0) {
    if (!block.properties.natural_growth)
        throw std::invalid_argument(
            "livingWoodActionTarget requires a natural_growth block");
    ActionTarget target;
    target.key = tree ? tree->name : block.name;
    target.block_key = block.name;
    target.species = tree ? tree->name : std::string();
    target.tags = block.target_tags;
    // The adapter exposes the same query as a block while keeping the
    // species' native cut rules reachable on the target.
    for (const char* tag : {"tree_wood", "living_wood"})
        if (!target.hasTag(tag)) target.tags.emplace_back(tag);
    target.hardness = block.properties.hardness;
    target.revision = revision;
    target.tree_wood = true;
    target.tree = tree;
    return target;
}

inline ActionTarget treeWoodActionTarget(const Block& block, const Tree& tree,
                                         uint64_t revision = 0) {
    return livingWoodActionTarget(block, &tree, revision);
}

}  // namespace anym::actions
