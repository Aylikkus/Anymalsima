#pragma once

#include "core/geometry.hpp"
#include "world/hydrology/surface_ice.hpp"
#include "world/save/world_meta.hpp"
#include "world/trees/tree_generator.hpp"

// CPU-only work shared by new and saved worlds. The ice field refers to the
// same World instance that gameplay takes ownership of.
struct WorldEntry {
    std::vector<TreeLandmark> landmarks;
    std::unique_ptr<surface_ice::Regional> ice;
    std::optional<int> startSurface;
};

WorldEntry prepareWorldEntry(
    const World& world, const IAssets& assets, const WorldMeta& meta,
    const std::vector<TreeLandmark>* landmarks = nullptr);

// The horizontal camera position for a fresh world. It shares the pinned
// column with prepareWorldEntry and the region focus: the selected tile, or a
// legacy region's centre column. Vec2::y is the world Z coordinate.
Vec2 startCameraXZ(const WorldMeta& meta);
