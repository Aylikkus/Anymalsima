#pragma once
#include "world/chunk/chunk_mesher.hpp"
#include "world/generation/surface_sampler.hpp"
#include "world/lighting/light_sources.hpp"

struct Flora;
namespace caves {
// Slabs that can own a wall, including the rock across a chunk border.
std::vector<TilePos> visibleCells(const Fields& fields, int cx, int cz,
                                  SurfaceSampler& surface);
std::unordered_set<ChunkCoord> visibleWalls(
    const SurfaceTopology& topology, Vec3d eye, int radius,
    const std::unordered_map<ChunkCoord, std::vector<TilePos>>& columns,
    const EditMap* edits);

// Only inward-facing terrain. Exterior terrain and added pieces have their
// own render paths. Vertices are local to the slab owning the solid cell.
void appendWalls(ChunkMesh& mesh, ChunkCoord coord, const World& world,
                 SurfaceSampler& ground, const EditMap* edits, int spacing,
                 std::span<const LightSource> lights = {},
                 std::span<const Flora> plants = {});
}  // namespace caves
