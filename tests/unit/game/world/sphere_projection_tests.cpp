#include <cmath>
#include <cstdint>
#include <string>

#include "test.hpp"
#include "world/topology/sphere_octahedral.hpp"

// Shared normalized octahedral projection (docs/handoff/sphere-world.md,
// step 1). These cases pin the mathematical convention only; topology and
// image frames live in sphere_topology_tests.cpp.
namespace {

using sphere_octahedral::AtlasPoint;
using sphere_octahedral::AtlasUv;
using sphere_octahedral::SphereDirection;

constexpr double Epsilon = 1e-9;

bool near(double actual, double expected, double epsilon = Epsilon) {
    return std::abs(actual - expected) <= epsilon;
}

void expectDirection(const SphereDirection& actual, double x, double y,
                     double z, const std::string& context) {
    CHECK(near(actual.x, x, 1e-8));
    CHECK(near(actual.y, y, 1e-8));
    CHECK(near(actual.z, z, 1e-8));
    CHECK(near(std::sqrt(actual.x * actual.x + actual.y * actual.y +
                         actual.z * actual.z),
               1.0, 1e-9));
}

// Deterministic LCG so the random-looking samples never depend on a standard
// library distribution implementation.
struct Lcg {
    uint64_t state = 0x9E3779B97F4A7C15ull;
    uint64_t next() {
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        return state;
    }
    double unit() { return double(next() >> 11) * (1.0 / 9007199254740992.0); }
    double signedUnit() { return unit() * 2.0 - 1.0; }
};

}  // namespace

TEST(sphere_projection_cardinal_points) {
    constexpr int N = 64;
    const double half = N * 0.5;
    expectDirection(sphere_octahedral::directionFromAtlas(half, half, N), 0, 1,
                    0, "atlas centre is the North Pole");
    for (const AtlasPoint corner :
         {AtlasPoint{0, 0}, AtlasPoint{double(N), 0}, AtlasPoint{0, double(N)},
          AtlasPoint{double(N), double(N)}}) {
        expectDirection(
            sphere_octahedral::directionFromAtlas(corner.x, corner.z, N), 0, -1,
            0, "every corner is the South Pole");
    }
    expectDirection(sphere_octahedral::directionFromAtlas(N, half, N), 1, 0, 0,
                    "right side midpoint is +X");
    expectDirection(sphere_octahedral::directionFromAtlas(0, half, N), -1, 0, 0,
                    "left side midpoint is -X");
    expectDirection(sphere_octahedral::directionFromAtlas(half, N, N), 0, 0, 1,
                    "top side midpoint is +Z");
    expectDirection(sphere_octahedral::directionFromAtlas(half, 0, N), 0, 0, -1,
                    "bottom side midpoint is -Z");

    // Northern diamond and octant boundaries.
    const auto northEdge = sphere_octahedral::directionFromUv(0.5, 0.0);
    CHECK(near(northEdge.x, std::sqrt(0.5)));
    CHECK(near(northEdge.y, std::sqrt(0.5)));
    CHECK(near(northEdge.z, 0.0));
    const auto equator = sphere_octahedral::directionFromUv(0.5, 0.5);
    CHECK(near(equator.y, 0.0));
    CHECK(near(equator.x, std::sqrt(0.5)));
    CHECK(near(equator.z, std::sqrt(0.5)));
    // A southern outer-triangle point folds both coordinates.
    const auto southEast =
        sphere_octahedral::directionFromAtlas(N, N * 0.25, N);
    CHECK(near(southEast.x, std::sqrt(0.5)));
    CHECK(near(southEast.y, -std::sqrt(0.5)));
    CHECK(near(southEast.z, 0.0));
}

TEST(sphere_projection_round_trips) {
    constexpr int N = 256;
    const auto roundTripDirection = [&](double u, double v,
                                        const std::string& context) {
        const auto direction = sphere_octahedral::directionFromUv(u, v);
        const auto uv = sphere_octahedral::uvFromDirection(direction);
        const auto again = sphere_octahedral::directionFromUv(uv.u, uv.v);
        CHECK(near(direction.x, again.x, 1e-8));
        CHECK(near(direction.y, again.y, 1e-8));
        CHECK(near(direction.z, again.z, 1e-8));
        const auto atlas = sphere_octahedral::atlasFromDirection(direction, N);
        CHECK(atlas.x >= -1e-6 && atlas.x <= N + 1e-6);
        CHECK(atlas.z >= -1e-6 && atlas.z <= N + 1e-6);
        const auto atlasAgain =
            sphere_octahedral::directionFromAtlas(atlas.x, atlas.z, N);
        CHECK(near(direction.x, atlasAgain.x, 1e-8));
        CHECK(near(direction.y, atlasAgain.y, 1e-8));
        CHECK(near(direction.z, atlasAgain.z, 1e-8));
        (void)context;
    };
    for (const auto [u, v] :
         {std::pair{0.0, 0.0}, std::pair{-1.0, 0.0}, std::pair{1.0, 0.0},
          std::pair{0.0, -1.0}, std::pair{0.0, 1.0}, std::pair{-1.0, -1.0},
          std::pair{1.0, 1.0}, std::pair{-1.0, 1.0}, std::pair{1.0, -1.0},
          std::pair{0.25, 0.25}, std::pair{-0.25, 0.5}, std::pair{0.5, -0.25},
          std::pair{0.7, 0.2}}) {
        roundTripDirection(u, v, "fixed atlas point");
    }
    Lcg random;
    for (int i = 0; i < 512; ++i) {
        roundTripDirection(random.signedUnit(), random.signedUnit(),
                           "deterministic random atlas point");
    }
    // Every octant edge and the inner equator, each sampled exactly and just
    // to either side. Keep both coordinates inside the closed square.
    for (const double along : {0.0, 0.1, 0.25, 0.5, 0.75, 0.9, 1.0}) {
        for (const double offset : {-1e-6, 0.0, 1e-6}) {
            roundTripDirection(along, offset, "u = 0 octant edge");
            roundTripDirection(offset, along, "v = 0 octant edge");
        }
    }
    for (const double along : {0.1, 0.25, 0.5, 0.75, 0.9}) {
        for (const double offset : {-1e-6, 0.0, 1e-6})
            roundTripDirection(along, 1.0 - along + offset, "inner equator");
    }
    // Northern diamond points recover their exact atlas coordinate.
    for (int i = 0; i < 256; ++i) {
        const double u = random.signedUnit();
        const double v = random.signedUnit();
        if (std::abs(u) + std::abs(v) >= 1.0 - 1e-6) continue;
        const auto uv = sphere_octahedral::uvFromDirection(
            sphere_octahedral::directionFromUv(u, v));
        CHECK(near(uv.u, u, 1e-8));
        CHECK(near(uv.v, v, 1e-8));
    }
    // Values immediately to either side of the inner equator round trip and
    // stay C0 continuous. The projection is only C0 there, not C1.
    for (const double offset : {-1e-6, 1e-6}) {
        const double u = 0.5;
        const double v = 0.5 + offset;
        const auto direction = sphere_octahedral::directionFromUv(u, v);
        const auto uv = sphere_octahedral::uvFromDirection(direction);
        const auto again = sphere_octahedral::directionFromUv(uv.u, uv.v);
        CHECK(near(direction.x, again.x, 1e-8));
        CHECK(near(direction.y, again.y, 1e-8));
        CHECK(near(direction.z, again.z, 1e-8));
    }
}

TEST(sphere_projection_continuity_across_equator_and_octants) {
    const auto distance = [](const SphereDirection& a,
                             const SphereDirection& b) {
        const double dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    };
    constexpr double Step = 1e-5;
    // Across the inner equator |u|+|v| = 1 the direction must be continuous.
    for (const double along : {0.1, 0.3, 0.5, 0.8, 0.9}) {
        const double u = along;
        const double v = 1.0 - along;
        const auto below = sphere_octahedral::directionFromUv(u, v - Step);
        const auto above = sphere_octahedral::directionFromUv(u, v + Step);
        // Continuous, but only C0: the difference is O(Step), not O(Step^2).
        CHECK(distance(below, above) < 1e-4);
    }
    // Across the u = 0 and v = 0 octant lines of the northern diamond.
    for (const double along : {0.1, 0.4, 0.8}) {
        CHECK(distance(sphere_octahedral::directionFromUv(-Step, along),
                       sphere_octahedral::directionFromUv(Step, along)) < 1e-4);
        CHECK(distance(sphere_octahedral::directionFromUv(along, -Step),
                       sphere_octahedral::directionFromUv(along, Step)) < 1e-4);
    }
}

TEST(sphere_projection_south_pole_representatives) {
    constexpr int N = 32;
    const auto south = sphere_octahedral::directionFromAtlas(0, 0, N);
    CHECK(near(south.x, 0.0));
    CHECK(near(south.y, -1.0));
    CHECK(near(south.z, 0.0));
    // The inverse chooses (N,N) deterministically, but the other three
    // corners decode to the same direction.
    const AtlasPoint canonical =
        sphere_octahedral::atlasFromDirection(south, N);
    CHECK(near(canonical.x, N));
    CHECK(near(canonical.z, N));
    for (const AtlasPoint corner :
         {AtlasPoint{0, 0}, AtlasPoint{double(N), 0}, AtlasPoint{0, double(N)},
          AtlasPoint{double(N), double(N)}}) {
        const auto direction =
            sphere_octahedral::directionFromAtlas(corner.x, corner.z, N);
        CHECK(near(direction.x, south.x, 1e-8));
        CHECK(near(direction.y, south.y, 1e-8));
        CHECK(near(direction.z, south.z, 1e-8));
    }
    // Nominal radius makes the nominal area equal N^2 tiles.
    const double radius = sphere_octahedral::nominalRadius(N);
    CHECK(near(4.0 * 3.14159265358979323846 * radius * radius,
               double(N) * double(N), 1e-6));
    EQUAL(sphere_octahedral::nominalRadius(0), 0.0, "empty atlas");
}
