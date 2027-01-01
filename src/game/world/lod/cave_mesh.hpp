#pragma once
#include "world/chunk/chunk_mesher.hpp"
#include "world/generation/surface_sampler.hpp"
#include "world/lighting/light_sources.hpp"

namespace caves {
// Slabs that can own a wall, including the rock across a chunk border.
std::vector<ChunkCoord> wallSlabs(const Fields& fields, int cx, int cz);

// Only inward-facing terrain. Exterior terrain and added pieces have their
// own render paths. Vertices are local to the slab owning the solid cell.
void appendWalls(ChunkMesh& mesh, ChunkCoord coord, const World& world,
                 SurfaceSampler& ground, const EditMap* edits, int spacing,
                 std::span<const LightSource> lights = {});
}  // namespace caves
