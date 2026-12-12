#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "world/topology/surface_topology.hpp"

// Seam-safe helpers shared by the landmark fields. Landmark owners are stored
// as canonical points and regions, but chunk halos sample them in a signed
// unwrapped chart. These helpers keep that conversion in one place so a
// footprint, a ravine strip or a cliff cell cannot accidentally wrap X and Z
// independently on a sphere.
//
// The Torus branches delegate to the existing WorldWrap behavior. The sphere
// branches use SurfaceTopology and therefore the joint (blockX + blockZ)
// parity rule. A rotated image is a real local image here: functions that
// return RegionImage keep both the signed image and its canonical owner.
namespace landforms::seam {

// One owner image as seen from a signed sample point. `dx`/`dz` point from the
// sample to the image of the owner centre. The distance is the straight
// unwrapped chart distance, not a geodesic distance.
struct OwnerImage {
    PointImage image{};
    double dx = 0;
    double dz = 0;
    double distance = 0;
};

// Deterministic nearest image of a canonical continuous owner centre. Ties use
// SurfaceTopology's total ordering.
OwnerImage nearestOwnerImage(const SurfaceTopology& topology, double ownerX,
                             double ownerZ, double sampleX, double sampleZ);

// The same nearest-image distance, for callers that do not need the image.
double ownerDistance(const SurfaceTopology& topology, double ownerX,
                     double ownerZ, double sampleX, double sampleZ);

// Every signed image of a canonical continuous point inside the half-open
// chart rectangle [minX,maxX) x [minZ,maxZ). Use this for local coverage at a
// side midpoint; nearestOwnerImage alone would lose the required second image.
std::vector<PointImage> ownerImagesTouching(const SurfaceTopology& topology,
                                            double ownerX, double ownerZ,
                                            double minX, double minZ,
                                            double maxX, double maxZ);

// Signed region images whose square touches the half-open tile rectangle
// [minX,maxX) x [minZ,maxZ). A region crossing a seam can therefore appear
// through more than one signed image; deduplicating by canonical ID is the
// caller's decision.
std::vector<RegionImage> regionImagesTouching(const SurfaceTopology& topology,
                                              double minX, double minZ,
                                              double maxX, double maxZ);

// Canonical owners touched by the same tile rectangle, sorted by canonical
// (x,z) and deduplicated by canonical identity. The returned image fields are
// the identity image; use regionImagesTouching when the signed frame matters.
std::vector<RegionImage> canonicalRegionsTouching(
    const SurfaceTopology& topology, double minX, double minZ, double maxX,
    double maxZ);

// Signed region images in the half-open region rectangle [minX,maxX) x
// [minZ,maxZ). Coordinates are signed; canonicalization happens once per cell.
std::vector<RegionImage> regionImagesInBounds(const SurfaceTopology& topology,
                                              int64_t minX, int64_t minZ,
                                              int64_t maxX, int64_t maxZ);

// Canonical owners in the same half-open region rectangle, deduplicated by
// canonical identity.
std::vector<RegionImage> canonicalRegionsInBounds(
    const SurfaceTopology& topology, int64_t minX, int64_t minZ, int64_t maxX,
    int64_t maxZ);

// Regional landmark cells are anchored at canonical multiples of their size.
// The final cell on each axis is clipped to the atlas, so every canonical
// region belongs to exactly one cell and no region is owned twice. A cell can
// still contain a footprint that crosses the seam; cell bounds and footprint
// bounds are separate concepts.
struct RegionCell {
    int startX = 0;
    int startZ = 0;
    int sizeX = 0;
    int sizeZ = 0;

    bool valid() const { return sizeX > 0 && sizeZ > 0; }
    bool contains(int64_t regionX, int64_t regionZ) const {
        return valid() && regionX >= startX && regionX < startX + sizeX &&
               regionZ >= startZ && regionZ < startZ + sizeZ;
    }
};

// Floor-division cell anchor for one canonical region coordinate.
int64_t cellStart(int64_t region, int cellSize);

// The canonical cell owning a region. `width` and `height` are canonical
// region dimensions. An invalid region or a non-positive cell size returns an
// invalid cell. Square cells use the same size on both axes.
RegionCell canonicalCellAt(int64_t regionX, int64_t regionZ, int cellSizeX,
                           int cellSizeZ, int width, int height);

// The four face neighbours of a canonical region, ordered +X, -X, +Z, -Z.
std::array<RegionImage, 4> faceNeighbours(const SurfaceTopology& topology,
                                          int64_t regionX, int64_t regionZ);

// The eight neighbours of a canonical region, ordered +X, -X, +Z, -Z and then
// the four diagonals (-X,-Z), (+X,-Z), (+X,+Z), (-X,+Z).
std::array<RegionImage, 8> regionNeighbours(const SurfaceTopology& topology,
                                            int64_t regionX, int64_t regionZ);

// A continuous small-scale field. Torus delegates to the original periodic
// SoilGenerator::field path with the topology's own periods. Sphere evaluates
// seeded 3D noise from the shared unit direction and uses the same
// N / (2*pi*scale) frequency convention as SurfaceField. The result is C0
// across every seam and both poles; the octahedral projection can still leave
// derivative creases at the inner equator and octant lines.
double fieldAt(const SurfaceTopology& topology, double x, double z,
               int scaleTiles, uint32_t seed);

// Per-cell random value in [0,1). Sphere hashes the canonical tile, so every
// signed image of a cell agrees. Torus keeps the original coordinate hash.
double unitAt(const SurfaceTopology& topology, int64_t x, int64_t z,
              uint32_t seed);

}  // namespace landforms::seam
