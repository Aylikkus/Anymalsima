#pragma once

#include <cstdint>
#include <vector>

#include "world/chunk/chunk_coord.hpp"
#include "world/enums.hpp"
#include "world/tile_pos.hpp"
#include "world/topology/sphere_octahedral.hpp"
#include "world/world_wrap.hpp"

// Horizontal world topology for both supported world shapes. This value object
// owns the integer and continuous canonicalization rules and the local image
// frames used by drawing, physics, lighting and generation. It does not own
// storage, jobs, renderer state or assets.
//
// Canonical data (chunks, regions, edit keys, saved poses) is addressed in
// [0,period). Runtime chart coordinates are signed and unwrapped. A signed
// point is never independently modulo-wrapped on X and Z: the sphere uses the
// joint (blockX + blockZ) parity, and mismatching it selects the wrong corner.
//
// Closed upper-bound aliases: for a sphere, continuous canonicalization keeps
// a point already in the closed square [0,N]^2 unchanged with an identity
// turn. A rotated image may therefore canonicalize to x == N or z == N. Those
// are valid boundary aliases, not a request to wrap the value to zero. They
// are positions only: cell ownership (DDA, tile lookup) still uses the integer
// rule of the original unwrapped cell, which may select a different tile.
enum class SurfaceTurn : uint8_t {
    Identity,
    Rotate180,
};

inline constexpr SurfaceTurn flipped(SurfaceTurn turn) {
    return turn == SurfaceTurn::Identity ? SurfaceTurn::Rotate180
                                         : SurfaceTurn::Identity;
}

// Continuous point in the caller's signed, unwrapped atlas chart.
struct UnwrappedSurfacePoint {
    double x = 0;
    double z = 0;
    bool operator==(const UnwrappedSurfacePoint&) const = default;
};

// Continuous point in the canonical atlas. The turn keeps the image frame
// that produced the position: at a side midpoint the same canonical position
// can have either turn. The position is in the closed atlas square, including
// upper-bound aliases N.
struct CanonicalSurfacePoint {
    double x = 0;
    double z = 0;
    SurfaceTurn turn = SurfaceTurn::Identity;
    bool operator==(const CanonicalSurfacePoint&) const = default;
};

// Horizontal vector in the caller's unwrapped chart.
struct UnwrappedVector {
    double x = 0;
    double z = 0;
    bool operator==(const UnwrappedVector&) const = default;
};

// Integer translation plus an optional 180-degree turn about the origin:
// apply(p) = R_turn(p) + translation. Y is never rotated.
struct SurfaceTransform {
    int64_t translateX = 0;
    int64_t translateZ = 0;
    SurfaceTurn turn = SurfaceTurn::Identity;

    static constexpr SurfaceTransform identity() { return {}; }

    UnwrappedSurfacePoint point(double x, double z) const;
    UnwrappedVector vector(double dx, double dz) const;
    // Maps an integer lattice point (an object anchor), not a cell owner.
    TilePos latticePoint(const TilePos& point) const;

    SurfaceTransform inverse() const;
    // Applies `inner` first, then `outer`.
    static SurfaceTransform compose(const SurfaceTransform& inner,
                                    const SurfaceTransform& outer);
};

// One visible signed image of a canonical tile. `unwrapped` is the signed tile
// coordinate in the caller's chart and is unchanged by canonicalization.
struct TileImage {
    TilePos canonical;
    TilePos unwrapped;
    SurfaceTurn turn = SurfaceTurn::Identity;
    bool operator==(const TileImage&) const = default;
    // Maps tile-local coordinates [0,1) into the signed chart.
    SurfaceTransform transform() const;
};

// One visible signed image of a canonical chunk. `unwrapped` stores signed
// chunk coordinates in x/z; y remains the chunk row.
struct ChunkImage {
    ChunkCoord canonical;
    TilePos unwrapped;
    SurfaceTurn turn = SurfaceTurn::Identity;
    bool operator==(const ChunkImage&) const = default;
    // Maps chunk-local coordinates [0,16) in tiles into the signed chart.
    SurfaceTransform transform() const;
};

struct RegionImage {
    int canonicalX = 0;
    int canonicalZ = 0;
    int64_t unwrappedX = 0;
    int64_t unwrappedZ = 0;
    SurfaceTurn turn = SurfaceTurn::Identity;
    bool operator==(const RegionImage&) const = default;
};

// One visible signed image of a continuous canonical point (an object centre
// or other free anchor). `x/z` is the signed continuous chart position; a
// Rotate180 image reflects the local offset inside the owning tile.
struct PointImage {
    double x = 0;
    double z = 0;
    SurfaceTurn turn = SurfaceTurn::Identity;
    bool operator==(const PointImage&) const = default;
};

// One visible signed image of an axis-aligned square atlas patch (a terrain
// LOD patch or any other size-aligned square). `unwrappedX/Z` is the signed
// minimum corner in the caller's chart, not the canonical minimum. A
// Rotate180 image occupies the same signed square but maps its local
// coordinate (lx,lz) to (unwrappedX + size - lx, unwrappedZ + size - lz);
// draw callers must rotate the mesh about the square's vertical centre.
struct PatchImage {
    int canonicalX = 0;
    int canonicalZ = 0;
    int size = 0;
    int64_t unwrappedX = 0;
    int64_t unwrappedZ = 0;
    SurfaceTurn turn = SurfaceTurn::Identity;
    bool operator==(const PatchImage&) const = default;
    // Maps [0,size) patch-local coordinates into the signed chart.
    SurfaceTransform transform() const {
        const bool rotate = turn == SurfaceTurn::Rotate180;
        return {unwrappedX + (rotate ? size : 0),
                unwrappedZ + (rotate ? size : 0), turn};
    }
};

class SurfaceTopology {
   public:
    SurfaceTopology() = default;

    // Torus delegation keeps the existing WorldWrap behavior, including the
    // legacy bounded-Z case (depth == 0).
    static SurfaceTopology forTorus(const WorldWrap& wrap);

    // Test/tool atlas with an arbitrary tile side. atlasTiles must be positive
    // and a multiple of WorldWrap::ChunkSize; region helpers additionally
    // require WorldWrap::RegionSize alignment. Invalid sizes leave the
    // topology disabled instead of creating a subtly wrong period. Real
    // worlds are constructed through fromWorld.
    static SurfaceTopology forSphere(int atlasTiles);

    // Shape-aware construction for a world. A sphere uses width regions and
    // ignores a mismatched height for its atlas; valid() reports the mismatch.
    // A torus selects Z wrapping from the generator version exactly like
    // World::wrap().
    static SurfaceTopology fromWorld(WorldShape shape, int projectionVersion,
                                     int widthRegions, int heightRegions,
                                     int generatorVersion);

    WorldShape shape() const { return shape_; }
    int projectionVersion() const { return projectionVersion_; }
    bool isSphere() const { return shape_ == WorldShape::SphereOctahedral; }
    bool isTorus() const { return shape_ == WorldShape::Torus; }
    bool enabled() const { return wrap_.tiles > 0; }
    bool wrapsZ() const;

    // A real sphere must be square and at least one region per side. A torus
    // fixture (including a map-less one) is always valid.
    bool valid() const;

    const WorldWrap& wrap() const { return wrap_; }

    int tilesX() const { return wrap_.tiles; }
    int tilesZ() const { return wrap_.depth; }
    int chunksX() const { return wrap_.chunks(); }
    int chunksZ() const { return wrap_.chunksZ(); }
    int regionsX() const { return wrap_.regions(); }
    int regionsZ() const { return wrap_.regionsZ(); }

    // Integer canonicalization, the authoritative discrete seam rule. For a
    // signed coordinate the result is exact integer arithmetic: floor-divide
    // into blocks, keep the remainder, and rotate the whole block 180 degrees
    // when the block parity (blockX + blockZ) is odd.
    TileImage canonicalTile(int64_t x, int64_t z, int y = 0) const;
    ChunkImage canonicalChunk(int64_t cx, int64_t cy, int64_t cz) const;
    RegionImage canonicalRegion(int64_t rx, int64_t rz) const;

    // Continuous canonicalization. For a sphere, a point already in the
    // closed square [0,N]^2 keeps its position and an identity turn. Other
    // points use the same block parity. A rotated result may sit on the upper
    // alias N; never modulo-wrap it to zero. Canonicalizing the position
    // again is idempotent.
    CanonicalSurfacePoint canonicalPoint(double x, double z) const;

    // Continuous image transform of the infinite-tiling block containing the
    // signed coordinate (x,z). This is the origin transform for object
    // anchors, not a cell owner: a canonical point p maps to the signed chart
    // as R(p) + translation, so the integer cell rule can select the next
    // tile below an exact grid line. Torus returns the identity transform.
    SurfaceTransform blockTransform(int64_t x, int64_t z) const;

    // Signed unwrapped face steps. The caller's chart stays continuous; the
    // new signed image and its canonical owner are both returned.
    TileImage stepTile(const TileImage& from, int dx, int dz) const;
    ChunkImage stepChunk(const ChunkImage& from, int dx, int dz) const;
    RegionImage stepRegion(const RegionImage& from, int dx, int dz) const;

    // Enumerate every signed image whose cell intersects the given chart
    // rectangle. Deduplicate by the full signed image, never only by canonical
    // ID: at a side midpoint the same canonical tile legitimately contributes
    // two quadrants. Keep the queried rectangle bounded. `tileImages` takes
    // tile units; `chunkImages` takes chunk units.
    std::vector<TileImage> tileImages(double minX, double minZ, double maxX,
                                      double maxZ) const;
    std::vector<ChunkImage> chunkImages(double minX, double minZ, double maxX,
                                        double maxZ) const;
    // Region-unit rectangle enumeration. Used by streaming rings. Bounded
    // inputs; deduplicate by signed region image, never only by canonical ID.
    std::vector<RegionImage> regionImages(int64_t minX, int64_t minZ,
                                          int64_t maxX, int64_t maxZ) const;

    // Deterministic nearest signed image for ordinary consumers. Ties are
    // ordered by squared distance, then signed x, signed z and finally turn
    // (Identity before Rotate180). The focus is in tiles for tiles and in
    // chunks for chunks. Correctness-critical local coverage must use the
    // enumeration APIs instead of this single answer.
    TileImage nearestTileImage(const TilePos& canonical, int64_t focusX,
                               int64_t focusZ) const;
    // Deterministic nearest signed image of a continuous canonical point.
    // The fractional offset inside the owning tile is reflected for a
    // Rotate180 image, so this is the origin transform for a free object
    // anchor (not a cell owner). Ties use the same ordering as the integer
    // helpers.
    PointImage nearestPointImage(double canonicalX, double canonicalZ,
                                 double focusX, double focusZ) const;
    // Every signed image of a canonical point inside the given chart
    // rectangle. Bounded inputs; results are deduplicated by signed image.
    std::vector<PointImage> pointImages(double canonicalX, double canonicalZ,
                                        double minX, double minZ, double maxX,
                                        double maxZ) const;
    ChunkImage nearestChunkImage(const ChunkCoord& canonical, int64_t focusX,
                                 int64_t focusZ) const;
    RegionImage nearestRegionImage(const RegionImage& canonical, int64_t focusX,
                                   int64_t focusZ) const;

    // Deterministic nearest signed image of a square canonical patch of
    // `size` tiles whose minimum corner is (canonicalX, canonicalZ). `size`
    // must divide the atlas period so an image never straddles a seam. This
    // is a drawing/culling helper: it returns one image, while required local
    // coverage at a side midpoint must still be enumerated separately.
    PatchImage nearestPatchImage(int canonicalX, int canonicalZ, int size,
                                 int64_t focusX, int64_t focusZ) const;

    // Every signed image of one canonical square patch whose square intersects
    // the chart rectangle. Use this for required local coverage: at a side
    // midpoint the same canonical patch contributes two distinct signed
    // images. Results are deduplicated by signed image, never canonical ID.
    std::vector<PatchImage> patchImages(int canonicalX, int canonicalZ,
                                        int size, double minX, double minZ,
                                        double maxX, double maxZ) const;

    // Shared unit-sphere direction of a canonical or unwrapped chart point.
    // Torus returns a zero direction: it has no spherical embedding.
    sphere_octahedral::SphereDirection directionAt(
        const CanonicalSurfacePoint& point) const;
    sphere_octahedral::SphereDirection directionAt(double x, double z) const;

    // Sun direction expressed in the atlas tangent frame at a canonical
    // point (see sphere_octahedral::sunInAtlasFrame). Torus returns a zero
    // direction; callers branch on isSphere().
    sphere_octahedral::SphereDirection sunInAtlasFrame(
        const sphere_octahedral::SphereDirection& sun, double canonicalX,
        double canonicalZ) const;

    // Express a unit sphere tangent (wind, an emitter axis or another global
    // vector field) in the caller's unwrapped atlas chart. The canonical
    // tangent frame is built at the canonical image of (x,z) and the result is
    // turned back into the caller's chart, so a point on either side of a seam
    // sees the same physical direction. Never average two octant frames at a
    // singular vertex. Torus returns a zero vector: callers branch on
    // isSphere().
    UnwrappedVector directionToChart(
        const sphere_octahedral::SphereDirection& tangent, double x,
        double z) const;

    // Straight unwrapped chart distance. This is not the geodesic distance and
    // deliberately does not search for a nearer image.
    double chartDistance(double ax, double az, double bx, double bz) const;
    // Central angle in radians between the two chart points' sphere
    // directions. A torus has no spherical embedding, so it returns 0; branch
    // on isSphere() before treating that as a distance.
    double sphericalDistance(double ax, double az, double bx, double bz) const;

    // Convert a chart-relative yaw or snapped-item quarter turn into the
    // canonical frame. A Rotate180 image adds pi radians or two quarter turns.
    double yawToCanonical(double unwrappedYaw, SurfaceTurn turn) const;
    double yawFromCanonical(double canonicalYaw, SurfaceTurn turn) const;
    int quarterTurnsToCanonical(int turns, SurfaceTurn turn) const;

   private:
    WorldShape shape_ = WorldShape::Torus;
    int projectionVersion_ = 0;
    int widthRegions_ = 0;
    int heightRegions_ = 0;
    WorldWrap wrap_{};
};
