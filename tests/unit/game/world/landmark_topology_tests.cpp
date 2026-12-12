#include <array>
#include <cmath>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

#include "test.hpp"
#include "world/generation/landmark_topology.hpp"
#include "world/generation/soil_generator.hpp"
#include "world/topology/surface_topology.hpp"

// Seam-safe landmark ownership kernel, docs/handoff/sphere-world-landmarks.md
// step 0. CPU-only: no World, assets, renderer or worker is involved.
namespace {

bool nearly(double a, double b, double tolerance = 1e-12) {
    return std::abs(a - b) <= tolerance;
}

using RegionKey = std::pair<int, int>;

std::set<RegionKey> canonicalKeys(const std::vector<RegionImage>& images) {
    std::set<RegionKey> keys;
    for (const auto& image : images)
        keys.insert({image.canonicalX, image.canonicalZ});
    return keys;
}

std::set<std::pair<int64_t, int64_t>> signedKeys(
    const std::vector<RegionImage>& images) {
    std::set<std::pair<int64_t, int64_t>> keys;
    for (const auto& image : images)
        keys.insert({image.unwrappedX, image.unwrappedZ});
    return keys;
}

}  // namespace

TEST(sphere_landmark_owner_images) {
    constexpr int N = 64;
    const SurfaceTopology topology = SurfaceTopology::forSphere(N);

    // (0, z) is identified with (0, N-z). The adjacent rotated image of the
    // owner reflects both axes, not just the seam axis.
    const landforms::seam::OwnerImage hit =
        landforms::seam::nearestOwnerImage(topology, 0.5, 32.25, -0.5, 31.75);
    EQUAL(hit.image.x, -0.5, "nearest owner image x");
    EQUAL(hit.image.z, 31.75, "nearest owner image z");
    EQUAL(int(hit.image.turn), int(SurfaceTurn::Rotate180),
          "nearest owner image turn");
    EQUAL(hit.dx, 0.0, "owner delta x");
    EQUAL(hit.dz, 0.0, "owner delta z");
    EQUAL(hit.distance, 0.0, "owner distance");
    EQUAL(landforms::seam::ownerDistance(topology, 0.5, 32.25, -0.5, 31.75),
          hit.distance, "owner distance wrapper");

    // A local query must keep both required images of the same canonical
    // point; the nearest-image helper alone is not enough at a side midpoint.
    const auto images = landforms::seam::ownerImagesTouching(
        topology, 0.5, 32.5, -1, 31, 1, 33);
    EQUAL(images.size(), size_t(2), "two local owner images");
    std::set<std::pair<double, double>> signedImages;
    int rotated = 0;
    for (const auto& image : images) {
        signedImages.insert({image.x, image.z});
        if (image.turn == SurfaceTurn::Rotate180) ++rotated;
    }
    EQUAL(signedImages.size(), size_t(2), "owner images keep signed identity");
    CHECK(signedImages.contains({0.5, 32.5}));
    CHECK(signedImages.contains({-0.5, 31.5}));
    EQUAL(rotated, 1, "one rotated owner image");

    // Torus uses the existing nearest wrapped copy.
    const SurfaceTopology torus =
        SurfaceTopology::forTorus(WorldWrap::fromRegions(2, 2));
    EQUAL(landforms::seam::ownerDistance(torus, 10, 10, 250, 10), 16.0,
          "torus owner distance wraps X");
    EQUAL(landforms::seam::ownerDistance(torus, 10, 10, 10, 250), 16.0,
          "torus owner distance wraps Z");
}

TEST(sphere_landmark_region_coverage) {
    constexpr int Regions = 4;
    const SurfaceTopology topology =
        SurfaceTopology::forSphere(Regions * WorldWrap::RegionSize);

    // The half-open rectangle crosses the west seam. Canonicalization reflects
    // both axes through the joint parity rule, so signed region (-1,0) is
    // canonical (0,3), not (3,0).
    const auto images =
        landforms::seam::regionImagesTouching(topology, -10, 1, 10, 127);
    EQUAL(images.size(), size_t(2), "two signed regions touch the west seam");
    EQUAL(signedKeys(images).size(), size_t(2), "signed regions stay distinct");
    const auto canonical =
        landforms::seam::canonicalRegionsTouching(topology, -10, 1, 10, 127);
    const auto keys = canonicalKeys(canonical);
    EQUAL(keys.size(), size_t(2), "two canonical regions");
    CHECK(keys.contains({0, 0}));
    CHECK(keys.contains({0, 3}));
    for (const auto& image : canonical) {
        EQUAL(image.unwrappedX, image.canonicalX,
              "canonical coverage uses identity x");
        EQUAL(image.unwrappedZ, image.canonicalZ,
              "canonical coverage uses identity z");
        EQUAL(int(image.turn), int(SurfaceTurn::Identity),
              "canonical coverage uses identity turn");
    }

    // A corner rectangle sees all four South-Pole sectors.
    const auto corner =
        landforms::seam::canonicalRegionsTouching(topology, -10, -10, 10, 10);
    EQUAL(canonicalKeys(corner).size(), size_t(4),
          "four canonical regions at a South corner");

    // Region-unit bounds use the same canonicalization and are deduplicated
    // by canonical owner, not by signed image.
    const auto bounds =
        landforms::seam::canonicalRegionsInBounds(topology, -1, -1, 1, 1);
    EQUAL(bounds.size(), size_t(4), "four region-unit owners");
    EQUAL(landforms::seam::regionImagesInBounds(topology, 0, 0, 1, 1).size(),
          size_t(1), "one region in a one-cell rectangle");
}

TEST(sphere_landmark_region_steps) {
    constexpr int Regions = 4;
    const SurfaceTopology topology =
        SurfaceTopology::forSphere(Regions * WorldWrap::RegionSize);

    const auto faces = landforms::seam::faceNeighbours(topology, 0, 0);
    const std::array<std::pair<int, int>, 4> steps{
        {{1, 0}, {-1, 0}, {0, 1}, {0, -1}}};
    std::set<std::pair<int64_t, int64_t>> signedFaces;
    for (size_t i = 0; i < faces.size(); ++i) {
        const RegionImage expected =
            topology.canonicalRegion(steps[i].first, steps[i].second);
        EQUAL(faces[i].canonicalX, expected.canonicalX, "face canonical x");
        EQUAL(faces[i].canonicalZ, expected.canonicalZ, "face canonical z");
        EQUAL(faces[i].unwrappedX, expected.unwrappedX, "face signed x");
        EQUAL(faces[i].unwrappedZ, expected.unwrappedZ, "face signed z");
        signedFaces.insert({faces[i].unwrappedX, faces[i].unwrappedZ});
    }
    EQUAL(signedFaces.size(), size_t(4), "four distinct signed face images");

    const auto all = landforms::seam::regionNeighbours(topology, 0, 0);
    const std::array<std::pair<int, int>, 8> allSteps{
        {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {-1, -1}, {1, -1}, {1, 1}, {-1, 1}}};
    std::set<std::pair<int64_t, int64_t>> signedAll;
    for (size_t i = 0; i < all.size(); ++i) {
        const RegionImage expected =
            topology.canonicalRegion(allSteps[i].first, allSteps[i].second);
        EQUAL(all[i].canonicalX, expected.canonicalX, "neighbour canonical x");
        EQUAL(all[i].canonicalZ, expected.canonicalZ, "neighbour canonical z");
        signedAll.insert({all[i].unwrappedX, all[i].unwrappedZ});
    }
    EQUAL(signedAll.size(), size_t(8), "eight distinct signed neighbours");
}

TEST(sphere_landmark_cell_partition) {
    for (const int width : {32, 128}) {
        for (const int size : {3, 4, 6}) {
            std::set<std::pair<int, int>> covered;
            int cells = 0;
            for (int z = 0; z < width; ++z)
                for (int x = 0; x < width; ++x) {
                    if (landforms::seam::cellStart(x, size) !=
                        (x / size) * size)
                        CHECK(false);
                    const auto cell = landforms::seam::canonicalCellAt(
                        x, z, size, size, width, width);
                    CHECK(cell.valid());
                    CHECK(cell.contains(x, z));
                    CHECK(cell.startX == (x / size) * size);
                    CHECK(cell.startZ == (z / size) * size);
                    CHECK(cell.sizeX == std::min(size, width - cell.startX));
                    CHECK(cell.sizeZ == std::min(size, width - cell.startZ));
                    if (x == cell.startX && z == cell.startZ) ++cells;
                }
            // Every region belongs to exactly one cell, so a full sweep over
            // the atlas marks every region once and no partial cell is lost.
            for (int z = 0; z < width; ++z)
                for (int x = 0; x < width; ++x) {
                    const auto cell = landforms::seam::canonicalCellAt(
                        x, z, size, size, width, width);
                    for (int cz = cell.startZ; cz < cell.startZ + cell.sizeZ;
                         ++cz)
                        for (int cx = cell.startX;
                             cx < cell.startX + cell.sizeX; ++cx) {
                            CHECK(cell.contains(cx, cz));
                            covered.insert({cx, cz});
                        }
                }
            EQUAL(covered.size(), size_t(width) * size_t(width),
                  "cell union covers the atlas");
            const int cellsPerAxis = (width + size - 1) / size;
            EQUAL(cells, cellsPerAxis * cellsPerAxis,
                  "cell count includes the clipped final cell");
        }
    }
    CHECK(!landforms::seam::canonicalCellAt(-1, 0, 3, 3, 8, 8).valid());
    CHECK(!landforms::seam::canonicalCellAt(8, 0, 3, 3, 8, 8).valid());
    CHECK(!landforms::seam::canonicalCellAt(0, 0, 0, 3, 8, 8).valid());

    // A production-sized sphere cell still clips only its final partial cell.
    const auto last =
        landforms::seam::canonicalCellAt(127, 127, 3, 3, 128, 128);
    CHECK(last.valid());
    EQUAL(last.startX, 126, "last cell x start");
    EQUAL(last.startZ, 126, "last cell z start");
    EQUAL(last.sizeX, 2, "last cell x size");
    EQUAL(last.sizeZ, 2, "last cell z size");
}

TEST(sphere_landmark_field_noise) {
    const SurfaceTopology sphere =
        SurfaceTopology::forSphere(2 * WorldWrap::RegionSize);
    constexpr uint32_t Seed = 0x51a7u;
    const double n = double(sphere.tilesX());
    for (const double t : {0.0, 7.25, n * .25, n * .5, n - 7.25}) {
        CHECK(nearly(landforms::seam::fieldAt(sphere, 0, t, 64, Seed),
                     landforms::seam::fieldAt(sphere, 0, n - t, 64, Seed)));
        CHECK(nearly(landforms::seam::fieldAt(sphere, n, t, 64, Seed),
                     landforms::seam::fieldAt(sphere, n, n - t, 64, Seed)));
        CHECK(nearly(landforms::seam::fieldAt(sphere, t, 0, 64, Seed),
                     landforms::seam::fieldAt(sphere, n - t, 0, 64, Seed)));
        CHECK(nearly(landforms::seam::fieldAt(sphere, t, n, 64, Seed),
                     landforms::seam::fieldAt(sphere, n - t, n, 64, Seed)));
    }
    CHECK(nearly(landforms::seam::fieldAt(sphere, 0, 0, 64, Seed),
                 landforms::seam::fieldAt(sphere, n, n, 64, Seed)));
    EQUAL(landforms::seam::fieldAt(sphere, 10, 10, 0, Seed), .5,
          "non-positive scale has a neutral sphere field");

    // Per-cell randomness hashes the canonical tile.
    const auto canonical = sphere.canonicalTile(5, 7);
    EQUAL(landforms::seam::unitAt(sphere, 5, 7, Seed),
          landforms::seam::unitAt(sphere, canonical.canonical.x,
                                  canonical.canonical.z, Seed),
          "sphere unit uses the canonical tile");
    const auto shifted = sphere.canonicalTile(5 + sphere.tilesX(), 7);
    EQUAL(landforms::seam::unitAt(sphere, 5 + sphere.tilesX(), 7, Seed),
          SoilGenerator::unit(shifted.canonical.x, shifted.canonical.z, Seed),
          "shifted sphere unit uses its canonical tile");

    // Torus delegates exactly to the existing periodic paths.
    const SurfaceTopology torus =
        SurfaceTopology::forTorus(WorldWrap::fromRegions(2, 2));
    for (const auto [x, z] : {std::pair{10.5, 30.25}, std::pair{260.5, -10.25},
                              std::pair{-5.0, 300.0}}) {
        EQUAL(landforms::seam::fieldAt(torus, x, z, 64, Seed),
              SoilGenerator::field(x, z, 64, Seed, torus.tilesX(),
                                   torus.tilesZ()),
              "torus field delegates");
    }
    EQUAL(landforms::seam::unitAt(torus, 11, -13, Seed),
          SoilGenerator::unit(11, -13, Seed), "torus unit delegates");
}

TEST(sphere_landmark_torus_delegation) {
    const SurfaceTopology topology =
        SurfaceTopology::forTorus(WorldWrap::fromRegions(2, 2));

    const auto images =
        landforms::seam::regionImagesTouching(topology, 250, 1, 270, 127);
    EQUAL(images.size(), size_t(2), "torus signed regions across the seam");
    EQUAL(canonicalKeys(images).size(), size_t(2),
          "torus canonical regions across the seam");
    const auto canonical =
        landforms::seam::canonicalRegionsTouching(topology, 250, 1, 270, 127);
    const auto keys = canonicalKeys(canonical);
    CHECK(keys.contains({0, 0}));
    CHECK(keys.contains({1, 0}));

    const auto cell = landforms::seam::canonicalCellAt(1, 1, 3, 3, 2, 2);
    CHECK(cell.valid());
    EQUAL(cell.startX, 0, "torus cell x start");
    EQUAL(cell.sizeX, 2, "torus cell x size");

    const auto faces = landforms::seam::faceNeighbours(topology, 0, 0);
    EQUAL(int(faces[1].turn), int(SurfaceTurn::Identity),
          "torus neighbours stay identity");
}
