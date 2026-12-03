#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "world/world_wrap.hpp"

// World-anchored decorations for the world-creation atlas.
//
// The rasterizer owns the projection and the palette; this header only names
// the geometry it can draw. Everything here is in world units (tiles), so a
// resize reprojects the same anchors instead of moving them.
namespace preview_symbols {

// One sampled point of a reach centreline. `width` is the full wetted width
// in tiles, not a radius.
struct RiverPoint {
    float x = 0.0f;
    float z = 0.0f;
    float width = 0.0f;
};

struct RiverPath {
    std::vector<RiverPoint> points;
    uint32_t reach = 0;
};

// A massive tree. All landmark species share one atlas silhouette; the mark
// only carries the anchor and the species' crown radius in tiles.
struct LandmarkTree {
    double x = 0.0;
    double z = 0.0;
    float radius = 0.0f;
};

// One ordinary tree at the start site, using the same generated anchor, age
// and crown as the far billboards of world entry. `radius` is the current
// initial-day crown radius in tiles; the rasterizer draws it overhead.
struct TreeMark {
    double x = 0.0;
    double z = 0.0;
    float radius = 0.0f;
    bool conifer = false;
};

struct Data {
    std::vector<RiverPath> rivers;
    std::vector<LandmarkTree> landmarkTrees;
    std::vector<TreeMark> trees;
};

// One published hydrology span, copied out of the generator for preview use.
struct RiverSegmentInput {
    int fromX = 0;
    int fromZ = 0;
    int toX = 0;
    int toZ = 0;
    float radius0 = 0.0f;
    float radius1 = 0.0f;
    uint32_t reach = 0;
};

// Stitch spans into continuous polylines. Consecutive spans of one reach join
// by their nearest wrapped image, and separate branches (delta distributaries)
// stay separate paths.
std::vector<RiverPath> stitchRiverPaths(
    std::span<const RiverSegmentInput> segments, WorldWrap wrap);

// Projected width of a reach: width in tiles times atlas pixels per region,
// divided by 128 tiles per region.
double riverWidthPixels(float widthTiles, double pixelsPerRegion);
// Fade a projected reach in near one pixel and omit it below the tuned cutoff.
double riverCoverage(double widthPixels);

}  // namespace preview_symbols
