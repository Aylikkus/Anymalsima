#include <array>
#include <chrono>
#include <iostream>
#include <vector>

#include "world/hydrology/fluid_cell.hpp"

// Lava reads only the per-face opening and sill of a solid cell. This
// compares that path with the 65-bucket water profile it used to build for
// every neighbour (Chunks/Lava ledger). Run from the repository root:
//
//   cmake --build build --target fluid_benchmark
//   ./build/tests/fluid_benchmark
namespace {

using tile_geometry::CellGeometry;
using tile_geometry::LayerThickness;
using tile_geometry::TilePiece;

CellGeometry slab() {
    CellGeometry geometry;
    geometry.tryAdd(TilePiece::layer(1, 1, LayerThickness::Cm50));
    return geometry;
}

CellGeometry sealedMiddle() {
    CellGeometry geometry;
    geometry.tryAdd(TilePiece::layer(1, 1, LayerThickness::Cm25, {0, .5f, 0}));
    return geometry;
}

CellGeometry closedCube() {
    CellGeometry geometry;
    geometry.tryAdd(TilePiece::layer(1, 1, LayerThickness::Cm100));
    return geometry;
}

CellGeometry crust() {
    // A cooled layer plus a wall: several convex parts and a side face.
    CellGeometry geometry;
    geometry.tryAdd(TilePiece::layer(1, 1, LayerThickness::Cm25));
    TilePiece piece;
    piece.id = 2;
    piece.blockId = 1;
    piece.shape = TileShape::make(TileShapeProfile::Wall25);
    geometry.tryAdd(piece);
    return geometry;
}

template <typename Fn>
double timed(int iterations, Fn&& fn) {
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < iterations; ++i) fn();
    return std::chrono::duration<double, std::milli>(
               std::chrono::steady_clock::now() - start)
        .count();
}

}  // namespace

int main() {
    const std::array geometries{slab(), sealedMiddle(), closedCube(), crust()};
    constexpr int Iterations = 50000;
    volatile float sink = 0;

    // Warm caches and let the optimizer see the values.
    for (const auto& geometry : geometries) {
        for (uint8_t face = 0; face < 6; ++face)
            sink += fluid::faceOpening(geometry, Face(face)).area;
    }

    const double profileMs = timed(Iterations, [&] {
        for (const auto& geometry : geometries) {
            const auto profile = fluid::Profile::make(geometry);
            sink += profile.capacity;
        }
    });
    const double facesMs = timed(Iterations, [&] {
        for (const auto& geometry : geometries)
            for (uint8_t face = 0; face < 6; ++face)
                sink += fluid::faceOpening(geometry, Face(face)).area;
    });

    std::cout << "geometries=" << geometries.size()
              << " iterations=" << Iterations << " profile_ms=" << profileMs
              << " face_openings_ms=" << facesMs
              << " speedup=" << (facesMs > 0 ? profileMs / facesMs : 0)
              << " sink=" << sink << '\n';
    return 0;
}
