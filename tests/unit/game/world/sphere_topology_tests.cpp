#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "feature_baseline.hpp"
#include "test.hpp"
#include "utils/stable_hash.hpp"
#include "world/generation/location_generator.hpp"
#include "world/generation/terrain_sampler.hpp"
#include "world/generation/world_generator.hpp"
#include "world/save/chunk_codec.hpp"
#include "world/topology/surface_topology.hpp"
#include "world_fixture.hpp"

// Integer canonicalization, local image frames and the Torus delegation rule
// for docs/handoff/sphere-world.md, step 1.
namespace {

using TileKey = std::pair<int, int>;

TileImage canonicalAt(const SurfaceTopology& topology, int x, int z) {
    return topology.canonicalTile(x, z);
}

void expectTile(const TileImage& image, int x, int z, SurfaceTurn turn,
                const std::string& context) {
    EQUAL(image.canonical.x, x, context + " canonical x");
    EQUAL(image.canonical.z, z, context + " canonical z");
    EQUAL(int(image.turn), int(turn), context + " turn");
}

void expectUnwrapped(const TileImage& image, int x, int z,
                     const std::string& context) {
    EQUAL(image.unwrapped.x, x, context + " unwrapped x");
    EQUAL(image.unwrapped.z, z, context + " unwrapped z");
}

// The eight canonical tiles that touch a side midpoint. They are the only
// tiles whose face-neighbor IDs may repeat.
std::set<TileKey> sideMidpointTiles(int n) {
    const int m = n / 2;
    return {{n - 1, m - 1}, {n - 1, m}, {0, m - 1}, {0, m},
            {m - 1, n - 1}, {m, n - 1}, {m - 1, 0}, {m, 0}};
}

bool isCornerTile(int x, int z, int n) {
    return (x == 0 || x == n - 1) && (z == 0 || z == n - 1);
}

uint64_t mixHash(uint64_t hash, uint64_t value) {
    hash ^= value + 0x9E3779B97F4A7C15ull + (hash << 6) + (hash >> 2);
    return hash;
}

// Semantic Torus fingerprint: every dense region field that generation can
// change, independent of struct padding or optimization level.
uint64_t regionArrayHash(const World& world) {
    uint64_t hash = 14695981039346656037ull;
    for (const Region& region : world.regions) {
        hash = mixHash(hash, region.coord.x);
        hash = mixHash(hash, region.coord.y);
        hash = mixHash(hash, std::bit_cast<uint32_t>(region.height));
        hash = mixHash(hash, std::bit_cast<uint32_t>(region.temperature));
        hash = mixHash(hash, std::bit_cast<uint32_t>(region.temperature_c));
        hash = mixHash(hash, std::bit_cast<uint32_t>(region.humidity));
        hash = mixHash(hash, std::bit_cast<uint32_t>(region.energy));
        hash = mixHash(hash, uint64_t(region.land_height_m));
        hash = mixHash(hash, uint64_t(region.land_height_sea_m));
        hash = mixHash(hash, uint64_t(uint32_t(region.water_distance)));
        hash = mixHash(hash, uint64_t(uint32_t(region.landform_level_m)));
        hash = mixHash(hash, uint64_t(test::baselineBits(world, region)));
        hash = mixHash(hash, uint64_t(region.river.flow));
        hash = mixHash(hash, std::bit_cast<uint32_t>(region.river.strength));
        hash = mixHash(hash, uint64_t(region.biome));
        hash = mixHash(hash, uint64_t(region.land));
        hash = mixHash(hash, uint64_t(region.vegetation));
        hash = mixHash(hash, uint64_t(region.crust));
        hash = mixHash(hash, uint64_t(region.ravine));
    }
    return hash;
}

uint64_t encodedChunkHash(const Chunk& chunk) {
    const Bytes bytes = chunk_codec::encode(chunk);
    return stable_hash::fnv1a64(std::string_view(
        reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

}  // namespace

TEST(sphere_topology_tile_canonicalization) {
    constexpr int N = 64;
    const SurfaceTopology topology = SurfaceTopology::forSphere(N);
    std::map<TileKey, std::array<int, 2>> preimages;
    for (int z = -2 * N; z < 2 * N; ++z)
        for (int x = -2 * N; x < 2 * N; ++x) {
            const TileImage image = canonicalAt(topology, x, z);
            expectUnwrapped(image, x, z, "signed image is preserved");
            CHECK(image.canonical.x >= 0 && image.canonical.x < N);
            CHECK(image.canonical.z >= 0 && image.canonical.z < N);
            ++preimages[{image.canonical.x, image.canonical.z}]
                       [int(image.turn)];
            // Canonical coordinates are already the identity image.
            const TileImage again =
                canonicalAt(topology, image.canonical.x, image.canonical.z);
            expectTile(again, image.canonical.x, image.canonical.z,
                       SurfaceTurn::Identity,
                       "canonicalizing a canonical tile is identity");
        }
    EQUAL(preimages.size(), size_t(N * N), "every canonical tile is reached");
    for (const auto& [tile, counts] : preimages) {
        (void)tile;
        EQUAL(counts[0], 8, "eight identity preimages");
        EQUAL(counts[1], 8, "eight rotated preimages");
    }
    // Representative negative and multi-block coordinates.
    expectTile(canonicalAt(topology, -1, 0), 0, N - 1, SurfaceTurn::Rotate180,
               "negative x folds to the far edge");
    expectTile(canonicalAt(topology, 0, -1), N - 1, 0, SurfaceTurn::Rotate180,
               "negative z folds to the far edge");
    expectTile(canonicalAt(topology, N, 0), N - 1, N - 1,
               SurfaceTurn::Rotate180, "one block east is rotated");
    expectTile(canonicalAt(topology, 2 * N + 3, 0), 3, 0, SurfaceTurn::Identity,
               "two blocks east is identity");
    expectTile(canonicalAt(topology, N + 1, 0), N - 2, N - 1,
               SurfaceTurn::Rotate180, "integer cell below the fold");
}

TEST(sphere_topology_chunk_and_region_canonicalization) {
    constexpr int N = 256;
    const SurfaceTopology topology = SurfaceTopology::forSphere(N);
    const int chunks = topology.chunksX();
    EQUAL(chunks, 16, "chunk period");
    std::map<TileKey, int> chunkPreimages;
    for (int z = -2 * chunks; z < 2 * chunks; ++z)
        for (int x = -2 * chunks; x < 2 * chunks; ++x) {
            const ChunkImage image = topology.canonicalChunk(x, 3, z);
            EQUAL(int(image.unwrapped.y), 3, "chunk row is unchanged");
            CHECK(image.canonical.x < unsigned(chunks));
            CHECK(image.canonical.z < unsigned(chunks));
            ++chunkPreimages[{int(image.canonical.x), int(image.canonical.z)}];
        }
    EQUAL(chunkPreimages.size(), size_t(chunks * chunks),
          "every canonical chunk is reached");
    for (const auto& [chunk, count] : chunkPreimages) {
        (void)chunk;
        EQUAL(count, 16, "sixteen chunk preimages");
    }
    // A rotated chunk's 16x16 tiles all canonicalize into its canonical chunk.
    const ChunkImage rotated = topology.canonicalChunk(chunks, 0, 0);
    EQUAL(int(rotated.turn), int(SurfaceTurn::Rotate180),
          "one chunk east is rotated");
    for (int z = 0; z < 16; ++z)
        for (int x = 0; x < 16; ++x) {
            const TileImage tile = topology.canonicalTile(chunks * 16 + x, z);
            EQUAL(tile.canonical.x / 16, int(rotated.canonical.x),
                  "tile x inside canonical chunk");
            EQUAL(tile.canonical.z / 16, int(rotated.canonical.z),
                  "tile z inside canonical chunk");
        }

    // Regions use the same rule with the region period.
    constexpr int RegionN = 512;
    const SurfaceTopology regions = SurfaceTopology::forSphere(RegionN);
    const int period = regions.regionsX();
    EQUAL(period, 4, "region period");
    std::map<TileKey, int> regionPreimages;
    for (int z = -2 * period; z < 2 * period; ++z)
        for (int x = -2 * period; x < 2 * period; ++x) {
            const RegionImage image = regions.canonicalRegion(x, z);
            CHECK(image.canonicalX >= 0 && image.canonicalX < period);
            CHECK(image.canonicalZ >= 0 && image.canonicalZ < period);
            EQUAL(image.unwrappedX, int64_t(x), "region signed x");
            EQUAL(image.unwrappedZ, int64_t(z), "region signed z");
            ++regionPreimages[{image.canonicalX, image.canonicalZ}];
        }
    EQUAL(regionPreimages.size(), size_t(period * period),
          "every canonical region is reached");
    for (const auto& [region, count] : regionPreimages) {
        (void)region;
        EQUAL(count, 16, "sixteen region preimages");
    }
}

TEST(sphere_topology_face_neighbors) {
    constexpr int N = 64;
    const SurfaceTopology topology = SurfaceTopology::forSphere(N);
    const std::set<TileKey> exceptional = sideMidpointTiles(N);
    const std::array<std::pair<int, int>, 4> steps{
        {{1, 0}, {-1, 0}, {0, 1}, {0, -1}}};
    for (int z = 0; z < N; ++z)
        for (int x = 0; x < N; ++x) {
            const TileImage origin = canonicalAt(topology, x, z);
            std::map<TileKey, int> counts;
            for (const auto [dx, dz] : steps) {
                const TileImage next = topology.stepTile(origin, dx, dz);
                ++counts[{next.canonical.x, next.canonical.z}];
                // A face step followed by its opposite restores the image and
                // its canonical frame.
                const TileImage back = topology.stepTile(next, -dx, -dz);
                CHECK(back == origin);
            }
            bool repeated = false;
            for (const auto& [neighbor, count] : counts) {
                (void)neighbor;
                if (count > 1) repeated = true;
            }
            if (repeated) CHECK((exceptional.contains({x, z})));
        }
    // Midpoint pair from the handoff: A = (N-1, N/2), B = (N-1, N/2-1).
    const int m = N / 2;
    const TileImage a = canonicalAt(topology, N - 1, m);
    expectTile(a, N - 1, m, SurfaceTurn::Identity, "A");
    const TileImage down = topology.stepTile(a, 0, -1);
    expectTile(down, N - 1, m - 1, SurfaceTurn::Identity, "down(A) selects B");
    expectUnwrapped(down, N - 1, m - 1, "down(A) signed");
    const TileImage right = topology.stepTile(a, 1, 0);
    expectTile(right, N - 1, m - 1, SurfaceTurn::Rotate180,
               "right(A) also selects B");
    expectUnwrapped(right, N, m, "right(A) signed");
    // Same canonical tile through two differently oriented faces.
    EQUAL(down.canonical.x, right.canonical.x, "repeated canonical x");
    EQUAL(down.canonical.z, right.canonical.z, "repeated canonical z");
    CHECK(down.turn != right.turn);
}

TEST(sphere_topology_side_midpoint_holonomy) {
    constexpr int N = 64;
    const int m = N / 2;
    const SurfaceTopology topology = SurfaceTopology::forSphere(N);
    // Four signed quadrants around one side midpoint, in circuit order. The
    // first two steps are the minimal circuit; four steps return to the
    // original signed image.
    const std::array<std::array<TileKey, 4>, 4> circuits{{
        // Right midpoint (N, m).
        {{{N - 1, m}, {N - 1, m - 1}, {N, m - 1}, {N, m}}},
        // Left midpoint (0, m).
        {{{0, m}, {0, m - 1}, {-1, m - 1}, {-1, m}}},
        // Top midpoint (m, N).
        {{{m - 1, N - 1}, {m, N - 1}, {m, N}, {m - 1, N}}},
        // Bottom midpoint (m, 0).
        {{{m - 1, 0}, {m, 0}, {m, -1}, {m - 1, -1}}},
    }};
    for (const auto& circuit : circuits) {
        std::array<TileImage, 4> images;
        for (size_t i = 0; i < circuit.size(); ++i)
            images[i] =
                canonicalAt(topology, circuit[i].first, circuit[i].second);
        std::set<TileKey> signedTiles;
        for (const auto& image : images)
            signedTiles.insert({image.unwrapped.x, image.unwrapped.z});
        EQUAL(signedTiles.size(), size_t(4), "four distinct signed images");
        // Two canonical tiles, each appearing in two quadrants. Deduplicating
        // by canonical ID would lose half of the local coverage.
        std::set<TileKey> canonicalTiles;
        for (const auto& image : images)
            canonicalTiles.insert({image.canonical.x, image.canonical.z});
        EQUAL(canonicalTiles.size(), size_t(2),
              "two canonical tiles meet at the midpoint");
        EQUAL(images[0].canonical.x, images[2].canonical.x,
              "minimal circuit keeps the canonical x");
        EQUAL(images[0].canonical.z, images[2].canonical.z,
              "minimal circuit keeps the canonical z");
        EQUAL(int(images[0].turn), int(SurfaceTurn::Identity), "start frame");
        EQUAL(int(images[2].turn), int(SurfaceTurn::Rotate180),
              "minimal circuit has Rotate180 holonomy");
        EQUAL(images[1].canonical.x, images[3].canonical.x,
              "other canonical repeats");
        EQUAL(images[1].canonical.z, images[3].canonical.z,
              "other canonical repeats");
        // Walk the circuit with real face steps so the signed positions are
        // exercised, and confirm the doubled circuit restores the frame.
        TileImage current = images[0];
        for (size_t i = 1; i < images.size(); ++i) {
            const int dx = circuit[i].first - current.unwrapped.x;
            const int dz = circuit[i].second - current.unwrapped.z;
            CHECK(std::abs(dx) + std::abs(dz) == 1);
            current = topology.stepTile(current, dx, dz);
            CHECK(current == images[i]);
        }
        const int backX = circuit[0].first - current.unwrapped.x;
        const int backZ = circuit[0].second - current.unwrapped.z;
        CHECK(std::abs(backX) + std::abs(backZ) == 1);
        const TileImage restored = topology.stepTile(current, backX, backZ);
        CHECK(restored == images[0]);
        EQUAL(int(restored.turn), int(SurfaceTurn::Identity),
              "doubled circuit restores Identity");
    }
}

TEST(sphere_topology_south_sectors_and_corner_circuits) {
    constexpr int N = 64;
    const SurfaceTopology topology = SurfaceTopology::forSphere(N);
    const std::array<TileKey, 4> corners{
        {{0, 0}, {N - 1, 0}, {0, N - 1}, {N - 1, N - 1}}};
    const std::array<TileKey, 4> vertices{{{0, 0}, {N, 0}, {0, N}, {N, N}}};
    for (const auto [vx, vz] : vertices) {
        std::set<TileKey> sectors;
        std::array<TileImage, 4> quadrants;
        int index = 0;
        for (int dz = -1; dz <= 0; ++dz)
            for (int dx = -1; dx <= 0; ++dx) {
                quadrants[index] = canonicalAt(topology, vx + dx, vz + dz);
                sectors.insert({quadrants[index].canonical.x,
                                quadrants[index].canonical.z});
                ++index;
            }
        EQUAL(sectors.size(), size_t(4),
              "four distinct South sectors around a corner");
        for (const auto [cx, cz] : corners) CHECK((sectors.contains({cx, cz})));
        // The circuit around the vertex returns the original signed image and
        // identity frame after four quadrant steps.
        const std::array<TileKey, 4> order{
            {{vx - 1, vz - 1}, {vx - 1, vz}, {vx, vz}, {vx, vz - 1}}};
        TileImage current =
            canonicalAt(topology, order[0].first, order[0].second);
        for (size_t i = 1; i < order.size(); ++i) {
            current =
                topology.stepTile(current, order[i].first - current.unwrapped.x,
                                  order[i].second - current.unwrapped.z);
        }
        const TileImage restored =
            topology.stepTile(current, order[0].first - current.unwrapped.x,
                              order[0].second - current.unwrapped.z);
        CHECK(restored ==
              canonicalAt(topology, order[0].first, order[0].second));
        EQUAL(restored.unwrapped.x, order[0].first, "corner circuit x");
        EQUAL(restored.unwrapped.z, order[0].second, "corner circuit z");
        CHECK(isCornerTile(restored.canonical.x, restored.canonical.z, N));
    }
}

TEST(sphere_topology_local_quadrants_at_side_midpoint) {
    constexpr int N = 64;
    const int m = N / 2;
    const SurfaceTopology topology = SurfaceTopology::forSphere(N);
    const auto images =
        topology.tileImages(N - 0.25, m - 0.25, N + 0.25, m + 0.25);
    EQUAL(images.size(), size_t(4), "four signed quadrant images");
    std::set<TileKey> signedTiles;
    std::map<TileKey, int> canonicalCounts;
    for (const auto& image : images) {
        signedTiles.insert({image.unwrapped.x, image.unwrapped.z});
        ++canonicalCounts[{image.canonical.x, image.canonical.z}];
    }
    EQUAL(signedTiles.size(), size_t(4), "no image deduplicated by signed key");
    EQUAL(canonicalCounts.size(), size_t(2),
          "deduplicating by canonical ID leaves two entries");
    for (const auto& [tile, count] : canonicalCounts) {
        (void)tile;
        EQUAL(count, 2, "each canonical tile owns two required quadrants");
    }
    const TileImage a = canonicalAt(topology, N - 1, m);
    const TileImage b = canonicalAt(topology, N - 1, m - 1);
    int aCount = 0, bCount = 0;
    for (const auto& image : images) {
        if (image.canonical.x == a.canonical.x &&
            image.canonical.z == a.canonical.z)
            ++aCount;
        if (image.canonical.x == b.canonical.x &&
            image.canonical.z == b.canonical.z)
            ++bCount;
    }
    EQUAL(aCount, 2, "A appears in two quadrants");
    EQUAL(bCount, 2, "B appears in two quadrants");
}

TEST(sphere_topology_continuous_transforms) {
    constexpr int N = 64;
    const SurfaceTopology topology = SurfaceTopology::forSphere(N);
    // Cell interiors agree with the integer owner, including negative and
    // multi-block coordinates.
    for (const TileKey tile :
         {TileKey{0, 0}, TileKey{N - 1, N - 1}, TileKey{-1, 0}, TileKey{0, -1},
          TileKey{N, 0}, TileKey{N + 1, 3}, TileKey{-N - 2, 5},
          TileKey{2 * N + 7, N + 9}}) {
        const TileImage owner = canonicalAt(topology, tile.first, tile.second);
        const CanonicalSurfacePoint point =
            topology.canonicalPoint(tile.first + 0.5, tile.second + 0.5);
        EQUAL(int(std::floor(point.x)), owner.canonical.x,
              "continuous point agrees with the cell owner x");
        EQUAL(int(std::floor(point.z)), owner.canonical.z,
              "continuous point agrees with the cell owner z");
    }
    // The documented grid-line distinction: the origin of unwrapped tile
    // N+1 maps to continuous N-1, while that cell's integer rule selects
    // canonical tile N-2. A DDA must use the cell rule, not floor(point).
    const CanonicalSurfacePoint alias = topology.canonicalPoint(N + 1, 0);
    EQUAL(alias.x, double(N - 1), "continuous alias x");
    EQUAL(alias.z, double(N), "closed upper alias z");
    EQUAL(int(alias.turn), int(SurfaceTurn::Rotate180),
          "continuous alias turn");
    EQUAL(canonicalAt(topology, N + 1, 0).canonical.x, N - 2,
          "integer cell rule differs below the exact grid line");
    // Canonicalizing a position again keeps the position at every closed
    // upper-bound alias. The frame comes from the first call; the closed
    // square gives the second call a deterministic identity frame.
    for (const auto& [x, z] :
         {std::pair{double(N), 3.25}, std::pair{3.25, double(N)},
          std::pair{0.0, 0.0}, std::pair{double(N), double(N)}}) {
        const CanonicalSurfacePoint once = topology.canonicalPoint(x, z);
        EQUAL(once.x, x, "upper alias x is kept");
        EQUAL(once.z, z, "upper alias z is kept");
        const CanonicalSurfacePoint twice =
            topology.canonicalPoint(once.x, once.z);
        EQUAL(twice.x, once.x, "continuous canonicalization is idempotent");
        EQUAL(twice.z, once.z, "continuous canonicalization is idempotent");
    }
    // Continuous image-transforms agree with canonicalization round trips.
    const SurfaceTransform block = topology.blockTransform(N + 1, 0);
    EQUAL(int(block.turn), int(SurfaceTurn::Rotate180), "east block turn");
    const UnwrappedSurfacePoint image = block.point(N - 1, 0.25);
    EQUAL(image.x, double(N + 1), "anchor continuous x");
    const UnwrappedVector vector = block.vector(1, 0);
    EQUAL(vector.x, -1.0, "rotated vector x");
    EQUAL(vector.z, 0.0, "rotated vector z");
    const CanonicalSurfacePoint back =
        topology.canonicalPoint(image.x, image.z);
    EQUAL(back.x, double(N - 1), "continuous image round trip x");
    EQUAL(back.z, 0.25, "continuous image round trip z");
}

TEST(sphere_topology_chunk_image_transforms) {
    constexpr int N = 256;
    const SurfaceTopology topology = SurfaceTopology::forSphere(N);
    const int chunks = topology.chunksX();
    // One chunk east of the origin is rendered rotated in place.
    const ChunkImage image = topology.canonicalChunk(chunks, 0, 0);
    const SurfaceTransform transform = image.transform();
    EQUAL(int(image.turn), int(SurfaceTurn::Rotate180), "rotated chunk image");
    EQUAL(transform.translateX, int64_t(chunks * 16 + 16),
          "rotated chunk translation x");
    EQUAL(transform.translateZ, int64_t(16), "rotated chunk translation z");
    // Corners land in the signed chunk's [64,80) x [0,16) tile range.
    const UnwrappedSurfacePoint low = transform.point(0, 0);
    const UnwrappedSurfacePoint high =
        transform.point(WorldWrap::ChunkSize, WorldWrap::ChunkSize);
    EQUAL(low.x, double(chunks * 16 + 16), "local origin x");
    EQUAL(low.z, 16.0, "local origin z");
    EQUAL(high.x, double(chunks * 16), "local far x");
    EQUAL(high.z, 0.0, "local far z");
    CHECK((transform.inverse().point(low.x, low.z) ==
           UnwrappedSurfacePoint{0, 0}));
    // An identity image is a pure translation.
    const ChunkImage identity = topology.canonicalChunk(0, 2, 3);
    EQUAL(int(identity.turn), int(SurfaceTurn::Identity), "identity chunk");
    const UnwrappedSurfacePoint localPoint = identity.transform().point(5, 7);
    EQUAL(localPoint.x, 5.0, "identity chunk x");
    EQUAL(localPoint.z, 3.0 * 16 + 7, "identity chunk z");
    // Tile images use the same origin rule with a one-tile extent.
    const TileImage tile = topology.canonicalTile(N, 0);
    const UnwrappedSurfacePoint tilePoint = tile.transform().point(0, 0);
    EQUAL(tilePoint.x, double(N + 1), "rotated tile origin x");
    EQUAL(tilePoint.z, 1.0, "rotated tile origin z");
    // Chunk enumeration keeps the same four-quadrant multiplicity as tiles.
    const int midpoint = chunks / 2;
    const auto quadrants = topology.chunkImages(chunks - 0.25, midpoint - 0.25,
                                                chunks + 0.25, midpoint + 0.25);
    EQUAL(quadrants.size(), size_t(4), "four signed chunk images");
    std::set<std::pair<unsigned, unsigned>> chunkOwners;
    for (const auto& image : quadrants)
        chunkOwners.insert({image.canonical.x, image.canonical.z});
    EQUAL(chunkOwners.size(), size_t(2), "two canonical chunks meet");
}

TEST(sphere_topology_transform_algebra_and_frames) {
    constexpr int N = 256;
    const SurfaceTopology topology = SurfaceTopology::forSphere(N);
    const SurfaceTransform first{5, -7, SurfaceTurn::Identity};
    const SurfaceTransform second{-3, 11, SurfaceTurn::Rotate180};
    const std::array<std::pair<double, double>, 4> points{
        {{0.0, 0.0}, {3.5, -2.25}, {-8.0, 4.5}, {16.0, 16.0}}};
    for (const auto [x, z] : points) {
        const UnwrappedSurfacePoint inner = first.point(x, z);
        const UnwrappedSurfacePoint expected = second.point(inner.x, inner.z);
        const SurfaceTransform chained =
            SurfaceTransform::compose(first, second);
        const UnwrappedSurfacePoint actual = chained.point(x, z);
        EQUAL(actual.x, expected.x, "composition x");
        EQUAL(actual.z, expected.z, "composition z");
        // A Rotate180 image is its own inverse.
        const SurfaceTransform reversed = chained.inverse();
        const UnwrappedSurfacePoint restored =
            reversed.point(actual.x, actual.z);
        EQUAL(restored.x, x, "inverse composition x");
        EQUAL(restored.z, z, "inverse composition z");
    }
    EQUAL(int(SurfaceTransform::compose(first, first).turn),
          int(SurfaceTurn::Identity), "two identity turns");
    EQUAL(int(SurfaceTransform::compose(second, second).turn),
          int(SurfaceTurn::Identity), "two rotated turns");
    EQUAL(int(SurfaceTransform::compose(first, second).turn),
          int(SurfaceTurn::Rotate180), "mixed turns");
    const UnwrappedVector rotated = second.vector(1, 0);
    EQUAL(rotated.x, -1.0, "rotated vector x");
    EQUAL(rotated.z, 0.0, "rotated vector z");
    // Lattice-point (anchor) transforms use the continuous origin rule.
    const TilePos lattice = second.latticePoint(TilePos{2, 5, 7});
    EQUAL(lattice.x, -5, "rotated anchor x");
    EQUAL(lattice.z, 4, "rotated anchor z");
    EQUAL(lattice.y, 5, "anchor height is unchanged");

    // Chart-relative yaw and snapped-item quarter turns gain half a turn in a
    // Rotate180 image.
    for (const double yaw : {-3.0, -0.4, 0.0, 0.7, 2.9}) {
        const double canonical =
            topology.yawToCanonical(yaw, SurfaceTurn::Rotate180);
        const double back =
            topology.yawFromCanonical(canonical, SurfaceTurn::Rotate180);
        CHECK(std::abs(std::remainder(back - yaw, 2.0 * 3.141592653589793)) <
              1e-12);
    }
    EQUAL(topology.quarterTurnsToCanonical(1, SurfaceTurn::Identity), 1,
          "identity quarter turn");
    EQUAL(topology.quarterTurnsToCanonical(1, SurfaceTurn::Rotate180), 3,
          "rotated quarter turn");

    // Shared spherical directions and the explicit chart/sphere distance
    // split.
    const auto north = topology.directionAt(N * 0.5, N * 0.5);
    EQUAL(north.y, 1.0, "North Pole direction");
    const auto east = topology.directionAt(N, N * 0.5);
    EQUAL(east.x, 1.0, "right side midpoint direction");
    CHECK(std::abs(topology.sphericalDistance(N * 0.5, N * 0.5, N, N * 0.5) -
                   3.141592653589793 * 0.5) < 1e-9);
    EQUAL(topology.sphericalDistance(10, 20, 10, 20), 0.0,
          "same point has no angular distance");
    EQUAL(topology.chartDistance(0, 0, 3, 4), 5.0, "straight chart distance");
}

TEST(sphere_topology_nearest_images) {
    constexpr int N = 64;
    const SurfaceTopology topology = SurfaceTopology::forSphere(N);
    // A focus equidistant from (0,0) and (N,N) picks the smaller signed x
    // then z. Repeated calls are identical.
    const TilePos canonical{0, 0, 0};
    const TileImage tie = topology.nearestTileImage(canonical, N / 2, N / 2);
    EQUAL(tie.unwrapped.x, 0, "tie keeps smaller signed x");
    EQUAL(tie.unwrapped.z, 0, "tie keeps smaller signed z");
    EQUAL(int(tie.turn), int(SurfaceTurn::Identity), "tie turn");
    CHECK(tie == topology.nearestTileImage(canonical, N / 2, N / 2));
    // The nearest image of A depends on which quadrant the focus occupies.
    const TilePos a{N - 1, 0, N / 2};
    const TileImage inside = topology.nearestTileImage(a, 63, 32);
    EQUAL(inside.unwrapped.x, 63, "identity quadrant x");
    EQUAL(inside.unwrapped.z, 32, "identity quadrant z");
    const TileImage folded = topology.nearestTileImage(a, 64, 31);
    EQUAL(folded.unwrapped.x, 64, "rotated quadrant x");
    EQUAL(folded.unwrapped.z, 31, "rotated quadrant z");
    EQUAL(int(folded.turn), int(SurfaceTurn::Rotate180),
          "rotated quadrant turn");
    // Brute-force the nearest squared distance over nearby blocks.
    const auto squared = [](int64_t x, int64_t z, int64_t fx, int64_t fz) {
        const int64_t dx = x - fx, dz = z - fz;
        return dx * dx + dz * dz;
    };
    int64_t expected = squared(a.x, a.z, 64, 31);
    for (int blockZ = -3; blockZ <= 3; ++blockZ)
        for (int blockX = -3; blockX <= 3; ++blockX) {
            const bool rotate = ((blockX + blockZ) % 2 + 2) % 2 != 0;
            const int localX = rotate ? N - 1 - a.x : a.x;
            const int localZ = rotate ? N - 1 - a.z : a.z;
            expected = std::min(expected, squared(blockX * N + localX,
                                                  blockZ * N + localZ, 64, 31));
        }
    EQUAL(squared(folded.unwrapped.x, folded.unwrapped.z, 64, 31), expected,
          "nearest image is the true minimum");
}

TEST(sphere_topology_torus_delegation) {
    const WorldWrap wrap = WorldWrap::fromRegions(3, 2);
    const SurfaceTopology topology = SurfaceTopology::forTorus(wrap);
    CHECK(topology.isTorus());
    CHECK(topology.wrapsZ());
    EQUAL(topology.tilesX(), wrap.tiles, "x period");
    EQUAL(topology.tilesZ(), wrap.depth, "z period");
    for (int z = -500; z <= 500; z += 37)
        for (int x = -500; x <= 500; x += 41) {
            const TileImage image = topology.canonicalTile(x, z);
            EQUAL(image.canonical.x, int(wrap.wrapTile(x)), "tile x");
            EQUAL(image.canonical.z, int(wrap.wrapTileZ(z)), "tile z");
            EQUAL(image.unwrapped.x, x, "signed x");
            EQUAL(image.unwrapped.z, z, "signed z");
            EQUAL(int(image.turn), int(SurfaceTurn::Identity), "torus turn");
            const ChunkImage chunk = topology.canonicalChunk(x, 0, z);
            EQUAL(int(chunk.canonical.x), int(wrap.wrapChunk(x)), "chunk x");
            EQUAL(int(chunk.canonical.z), int(wrap.wrapChunkZ(z)), "chunk z");
            const RegionImage region = topology.canonicalRegion(x, z);
            EQUAL(region.canonicalX, int(wrap.wrapRegion(x)), "region x");
            EQUAL(region.canonicalZ, int(wrap.wrapRegionZ(z)), "region z");
            const CanonicalSurfacePoint point =
                topology.canonicalPoint(x + 0.25, z + 0.75);
            EQUAL(point.x, wrap.wrapX(x + 0.25), "point x");
            EQUAL(point.z, wrap.wrapZ(z + 0.75), "point z");
        }
    const TilePos canonical{1, 0, 2};
    const TileImage nearest =
        topology.nearestTileImage(canonical, 1 - 700, 2 + 900);
    EQUAL(nearest.unwrapped.x, int(1 - 700 + wrap.deltaTile(1, 1 - 700)),
          "nearest x");
    EQUAL(nearest.unwrapped.z, int(2 + 900 + wrap.deltaTileZ(2, 2 + 900)),
          "nearest z");
    EQUAL(int(nearest.turn), int(SurfaceTurn::Identity), "nearest turn");

    // Legacy bounded Z keeps out-of-range coordinates untouched.
    const SurfaceTopology legacy = SurfaceTopology::fromWorld(
        WorldShape::Torus, 0, 3, 2, WorldWrap::ZWrapGeneratorVersion - 1);
    CHECK(!legacy.wrapsZ());
    EQUAL(legacy.tilesZ(), 0, "legacy depth");
    const TileImage bounded = legacy.canonicalTile(5, -10);
    EQUAL(bounded.canonical.z, -10, "bounded z is unchanged");
    EQUAL(bounded.unwrapped.z, -10, "bounded signed z");

    // Map-less fixtures disable both axes.
    const SurfaceTopology none = SurfaceTopology::forTorus({});
    CHECK(!none.enabled());
    const TileImage raw = none.canonicalTile(5, -10);
    EQUAL(raw.canonical.x, 5, "map-less x");
    EQUAL(raw.canonical.z, -10, "map-less z");
}

TEST(sphere_topology_north_south_routes) {
    constexpr int N = 64;
    const int m = N / 2;
    const SurfaceTopology topology = SurfaceTopology::forSphere(N);
    // Off-axis route from the atlas centre toward a corner.
    {
        TileImage current = canonicalAt(topology, m, m);
        std::set<TileKey> visited;
        visited.insert({current.unwrapped.x, current.unwrapped.z});
        int guard = 0;
        while (
            !(current.canonical.x == N - 1 && current.canonical.z == N - 1) &&
            guard++ < 4 * N) {
            // Alternate axes with a slight bias, never a diagonal jump.
            const bool stepX =
                (current.unwrapped.x - m) <= (current.unwrapped.z - m);
            current = topology.stepTile(current, stepX ? 1 : 0, stepX ? 0 : 1);
            CHECK((visited.insert({current.unwrapped.x, current.unwrapped.z})
                       .second));
        }
        CHECK(guard < 4 * N);
        EQUAL(current.canonical.x, N - 1, "route reaches the South corner x");
        EQUAL(current.canonical.z, N - 1, "route reaches the South corner z");
    }
    // Exact grid-line route: first along x = N-1, then along z = N-1.
    {
        TileImage current = canonicalAt(topology, m, m);
        std::set<TileKey> visited;
        visited.insert({current.unwrapped.x, current.unwrapped.z});
        for (int x = m; x < N - 1; ++x) {
            current = topology.stepTile(current, 1, 0);
            CHECK((visited.insert({current.unwrapped.x, current.unwrapped.z})
                       .second));
        }
        for (int z = m; z < N - 1; ++z) {
            current = topology.stepTile(current, 0, 1);
            CHECK((visited.insert({current.unwrapped.x, current.unwrapped.z})
                       .second));
        }
        EQUAL(current.unwrapped.x, N - 1, "grid route signed x");
        EQUAL(current.unwrapped.z, N - 1, "grid route signed z");
        CHECK(isCornerTile(current.canonical.x, current.canonical.z, N));
    }
    // A straight route along the side-midpoint row never repeats a signed
    // image. Canonical repetition across the two quadrants is checked by the
    // side-midpoint cases above.
    {
        TileImage current = canonicalAt(topology, m, m);
        std::set<TileKey> visited;
        visited.insert({current.unwrapped.x, current.unwrapped.z});
        for (int x = m; x < 2 * N; ++x) {
            current = topology.stepTile(current, 1, 0);
            CHECK((visited.insert({current.unwrapped.x, current.unwrapped.z})
                       .second));
        }
    }
}

TEST(torus_baseline_region_and_chunk_hashes) {
    test::Assets assets;
    // Whole-world generation needs a base rock for every crust type.
    auto& rocks = const_cast<DataStorage<Rock>&>(assets.getStorage<Rock>());
    for (const auto category :
         {RockType::IGNEOUS_EXTRUSIVE, RockType::SEDIMENTARY}) {
        Rock rock = rocks.items.front();
        rock.id = rocks.items.size() + 1;
        rock.name = category == RockType::IGNEOUS_EXTRUSIVE
                        ? "test_extrusive"
                        : "test_sedimentary";
        rock.category = category;
        rocks.indexByName[rock.name] = rocks.items.size();
        rocks.items.push_back(rock);
    }
    auto settings = WorldGenSettings::fromSeed(20241128);
    settings.width = 2;
    settings.height = 2;
    const World world =
        WorldGenerator{}.generate(settings, &assets, [] { return false; });

    const uint64_t regions = regionArrayHash(world);

    const std::vector<RegionLayer> layers = {
        {RegionLayerType::Rock, 2, 2, 0, 0, 1},
        {RegionLayerType::Rock, 1, 1024, 2, 0, 1}};
    const auto terrain = TerrainNeighborhood::capture(world, {0, 0}, assets);
    const TerrainSampler sampler(terrain);
    const std::array<std::pair<int, int>, 3> chunks{{{0, 0}, {5, 11}, {7, 7}}};
    std::array<uint64_t, 3> hashes{};
    for (size_t i = 0; i < chunks.size(); ++i) {
        const auto columns = sampler.columns(chunks[i].first, chunks[i].second);
        Chunk chunk;
        LocationGenerator{}.generateChunk(
            chunk, {unsigned(chunks[i].first), 22, unsigned(chunks[i].second)},
            {0, 0, 0}, world.regions[0], layers, {}, &columns, 4, 5);
        hashes[i] = encodedChunkHash(chunk);
    }
    // Recorded before the sphere topology work (docs/handoff/sphere-world.md,
    // step 1), with the chunk hashes refreshed for generator 91 shared rock
    // strata and contacts.
    const uint64_t expectedRegions = 16875050747803177440ull;
    const std::array<uint64_t, 3> expectedChunks{11077190202839674961ull,
                                                 9347702960531755225ull,
                                                 2881953080262710770ull};
    EQUAL(regions, expectedRegions, "recorded Torus region-array hash");
    for (size_t i = 0; i < hashes.size(); ++i)
        EQUAL(hashes[i], expectedChunks[i], "recorded generated chunk hash");
}
