#pragma once

#include "world/save/world_meta.hpp"
#include "world/hydrology/surface_ice.hpp"
#include "world/trees/tree_generator.hpp"

// CPU-only work shared by new and saved worlds. The ice field refers to the
// same World instance that gameplay takes ownership of.
struct WorldEntry {
    std::vector<TreeLandmark> landmarks;
    std::unique_ptr<surface_ice::Regional> ice;
    std::optional<int> startSurface;
};

WorldEntry prepareWorldEntry(const World& world, const IAssets& assets,
                             const WorldMeta& meta);
