#pragma once

#include <cstdint>

#include "world/enums.hpp"

// Shared CPU-only normalized square-domain octahedral projection. The sphere
// preview, generation fields and gameplay topology all call this one
// implementation; never duplicate the formulas at a call site.
//
// Atlas convention (docs/handoff/sphere-world.md):
// - The atlas is the closed square [0,N]^2 and tile (tx,tz) owns the
//   half-open cell [tx,tx+1) x [tz,tz+1). Sample a cell at its centre.
// - u = 2*x/N - 1 and v = 2*z/N - 1.
// - The atlas centre is the North Pole (+Y), the four corners are the South
//   Pole, the side midpoints are the four equatorial octahedral vertices and
//   |u|+|v| = 1 is the equator.
// - N is even in real worlds, so poles and side midpoints are grid vertices,
//   never tile centres.
//
// The sphere direction uses (x,y,z) with +Y north. It is not a voxel position:
// voxel Y stays local radial height.
namespace sphere_octahedral {

// Projection convention recorded in world save data. A changed projection is
// a different version, never a silent reinterpretation of old worlds.
inline constexpr int ProjectionVersion = SphereOctahedralProjectionVersion;

// Normalized atlas coordinate in [-1,1]^2.
struct AtlasUv {
    double u = 0;
    double v = 0;
};

// Continuous atlas tile coordinate. (0,0) is the lower-left corner of tile
// (0,0); (N,N) is the upper-right corner and a South Pole alias.
struct AtlasPoint {
    double x = 0;
    double z = 0;
};

// Unit sphere direction with +Y north.
struct SphereDirection {
    double x = 0;
    double y = 0;
    double z = 0;
};

// Continuous normalized atlas coordinate -> unit sphere direction. Values
// outside [-1,1]^2 are accepted, but callers normally canonicalize first.
SphereDirection directionFromUv(double u, double v);

// Continuous atlas tile point -> unit sphere direction. atlasSize is N.
SphereDirection directionFromAtlas(double x, double z, int atlasSize);

// Unit direction -> canonical normalized atlas coordinate. The South Pole
// deterministically chooses (1,1); use a topology helper to understand the
// other equivalent corner representations.
AtlasUv uvFromDirection(const SphereDirection& direction);

// Unit direction -> continuous atlas point. The South Pole chooses (N,N).
AtlasPoint atlasFromDirection(const SphereDirection& direction, int atlasSize);

// Express a spherical sun direction in the atlas tangent frame at an atlas
// point: x is the +atlas-X tangent, y the local radial (up), z the +atlas-Z
// tangent. The forward projection Jacobian orthonormalized by Gram-Schmidt
// removes the non-conformal shear. Renderers use this for local daylight and
// normal-map shading on the sphere; a torus has no spherical embedding.
SphereDirection sunInAtlasFrame(const SphereDirection& sun, double atlasX,
                                double atlasZ, int atlasSize);

// A horizontal vector in the continuous atlas chart (tile units).
struct AtlasVector {
    double x = 0;
    double z = 0;
};

// Express a unit sphere tangent vector (for example wind or an emitter
// direction) in the atlas chart at an atlas point. The local radial component
// is dropped and the remainder is projected onto the same orthonormalized
// Jacobian frame used by sunInAtlasFrame. A non-conformal projection leaves a
// direction-dependent stretch; callers treat this as a chart-space direction
// and keep its magnitude separate. Use the caller's unwrapped sector when the
// point is an octant singularity; do not average two incompatible frames.
AtlasVector atlasVectorFromSphere(const SphereDirection& tangent, double atlasX,
                                  double atlasZ, int atlasSize);

// N / sqrt(4*pi), which makes the nominal sphere area equal N^2 tiles. This
// is for preview and global calculations only; it never changes gameplay
// collision sizes.
double nominalRadius(int atlasSize);

}  // namespace sphere_octahedral
