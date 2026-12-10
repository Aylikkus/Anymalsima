#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "world/voxels/tile_piece.hpp"
#include "world/voxels/tile_shape.hpp"

// Water occupying a cell that also contains a partial solid. A cell profile
// describes the free volume below a horizontal head, the sealed ceiling of the
// lowest free run, and the open area on each cell face. It is derived from the
// same CellGeometry used by meshing, picking and collision, so liquid,
// rendering and barriers share one occupancy rule.
namespace fluid {

// A 1 m cell is sampled at this resolution to find a full-width horizontal
// solid (a sealed ceiling). Free volume between samples is interpolated.
inline constexpr int Buckets = 64;

struct Profile {
    bool uniform = true;   // empty cell or full cube: volume == height
    float ceiling = 1.f;   // lowest full-width solid above the bottom run
    float capacity = 1.f;  // free volume below the ceiling, m3 per 1 m2
    std::array<float, Buckets + 1> volume{};  // cumulative free volume
    // Lowest point of any opening on each Face (PosX..NegZ), NaN if closed.
    std::array<float, 6> openingLowest{};
    std::array<float, 6> openingArea{};  // fraction of the face (0..1)

    static Profile open();
    static Profile closed();
    static Profile make(const tile_geometry::CellGeometry& geometry);

    // A 180-degree image about the cell's vertical axis. The free-volume
    // curve and ceiling are unchanged; face openings swap +X/-X and +Z/-Z so
    // a rotated canonical cell meets its chart neighbour on the correct
    // oriented face.
    Profile rotated180() const;

    bool closed(Face face) const;
    bool hasOpening(Face face) const;
    // Free volume (m3) below a height in [0, 1] measured from the cell floor.
    float volumeAt(float level) const;
    // Height whose cumulative free volume is the requested amount.
    float levelFor(float volume) const;
    // Water units (0..255) for a local water level; 255 means the bottom run
    // is full to its ceiling.
    int unitsAt(float level) const;
    float levelForUnits(int units) const;
};

// Fraction of the shared face that both cells leave open. Both profiles
// describe their own cell; `face` is the side of A that touches B. Returns
// zero when the shared face is fully blocked.
float sharedOpeningArea(const Profile& a, const Profile& b, Face face);

// The lowest height at which the two cells share open area. Both profiles
// describe their own cell; `face` is the side of A that touches B. Returns
// nullopt when the shared face is fully blocked.
std::optional<float> sharedOpening(const Profile& a, const Profile& b,
                                   Face face);

// One cell face's opening. Lava only needs the lateral opening and sill, not
// the water-ledger volume curve, so this avoids `Profile::make`'s 65 bucket
// samples when a fluid sweeps a crust full of partial pieces.
struct FaceOpening {
    float area = 1.f;  // fraction of the face, 0..1
    float lowest = 0.f;
};

constexpr Face oppositeFace(Face face) { return Face(uint8_t(face) ^ 1); }
FaceOpening openFace();
FaceOpening faceOpening(const tile_geometry::CellGeometry& geometry, Face face);
float sharedOpeningArea(const FaceOpening& a, const FaceOpening& b);
std::optional<float> sharedOpening(const FaceOpening& a, const FaceOpening& b);

}  // namespace fluid
