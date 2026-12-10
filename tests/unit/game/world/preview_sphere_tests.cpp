#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "test.hpp"
#include "world/preview/preview_navigation.hpp"
#include "world/preview/preview_planet.hpp"
#include "world/preview/preview_sphere.hpp"
#include "world/preview/preview_transform.hpp"
#include "world/topology/sphere_octahedral.hpp"
#include "world/world_wrap.hpp"

namespace {
using preview_planet::Camera;
using preview_planet::MapPoint;

constexpr Rect Viewport{160, 0, 346, 480};
constexpr float HalfPi = std::numbers::pi_v<float> * .5f;

Vec2 pixelCenter(Vec2 p) {
    return {std::floor(p.x) + .5f, std::floor(p.y) + .5f};
}

bool inside(Vec2 p) {
    return p.x >= Viewport.x && p.y >= Viewport.y &&
           p.x < Viewport.x + Viewport.width &&
           p.y < Viewport.y + Viewport.height;
}

int atlasSize(int regions) { return regions * WorldWrap::RegionSize; }

// Points the preview camera at the centre of a canonical region and picks it.
// The tilt search mirrors the existing torus preview test: any surface point
// can be brought to the front of the virtual ball.
std::optional<MapPoint> aimedPick(int regions, int regionX, int regionZ) {
    const int tiles = atlasSize(regions);
    const auto point = preview_sphere::surfacePoint(
        tiles, (double(regionX) + .5) * WorldWrap::RegionSize,
        (double(regionZ) + .5) * WorldWrap::RegionSize);
    const float yaw = std::atan2(-point.x, point.z);
    std::optional<MapPoint> best;
    double bestDistance = std::numeric_limits<double>::infinity();
    for (int offset = -32; offset <= 32; ++offset) {
        const auto pitch = bx::rotateX(HalfPi * offset / 16);
        const Camera camera{Viewport, bx::mul(pitch, bx::rotateY(yaw))};
        const Vec2 pixel = pixelCenter(camera.project(point));
        if (!inside(pixel)) continue;
        const auto hit = preview_sphere::pick(camera, tiles, pixel);
        if (!hit || int(hit->x) != regionX || int(hit->z) != regionZ) continue;
        const double dx = hit->x - (double(regionX) + .5);
        const double dz = hit->z - (double(regionZ) + .5);
        const double distance = dx * dx + dz * dz;
        if (distance < bestDistance) {
            bestDistance = distance;
            best = hit;
        }
    }
    return best;
}

std::optional<MapPoint> pickDirection(
    bx::Vec3 direction, const std::function<bool(const MapPoint&)>& accept) {
    const auto point =
        bx::mul(bx::normalize(direction), preview_sphere::Radius);
    const float yaw = std::atan2(-point.x, point.z);
    for (int offset = -32; offset <= 32; ++offset) {
        const auto pitch = bx::rotateX(HalfPi * offset / 16);
        const Camera camera{Viewport, bx::mul(pitch, bx::rotateY(yaw))};
        const Vec2 pixel = pixelCenter(camera.project(point));
        if (!inside(pixel)) continue;
        const auto hit = preview_sphere::pick(camera, atlasSize(4), pixel);
        if (hit && accept(*hit)) return hit;
    }
    return std::nullopt;
}

// Returns every vertex whose atlas/texture coordinate matches (u,v) after the
// CPU octahedral mapping's [-1,1] -> [0,1] conversion.
std::vector<const preview_planet::Vertex*> verticesAt(
    const preview_planet::Mesh& mesh, double u, double v) {
    const float tu = float((u + 1.0) * .5);
    const float tv = float((v + 1.0) * .5);
    std::vector<const preview_planet::Vertex*> result;
    for (const auto& vertex : mesh.vertices)
        if (std::abs(vertex.u - tu) < 1e-6f && std::abs(vertex.v - tv) < 1e-6f)
            result.push_back(&vertex);
    return result;
}

bool samePositions(const std::vector<const preview_planet::Vertex*>& vertices,
                   float tolerance) {
    if (vertices.empty()) return false;
    for (const auto* vertex : vertices)
        if (!bx::isEqual(vertices.front()->position, vertex->position,
                         tolerance))
            return false;
    return true;
}
}  // namespace

TEST(preview_sphere_mesh_octants_join_without_folds) {
    const auto& mesh = preview_sphere::mesh();
    CHECK(!mesh.vertices.empty());
    CHECK(mesh.indices.size() % 3 == 0);

    for (const auto& vertex : mesh.vertices) {
        CHECK(std::abs(bx::length(vertex.position) - preview_sphere::Radius) <
              1e-5f);
        CHECK(std::abs(bx::length(vertex.normal) - 1.f) < 1e-5f);
        CHECK(bx::isEqual(vertex.position,
                          bx::mul(vertex.normal, preview_sphere::Radius),
                          1e-5f));
        CHECK(vertex.u >= 0.f && vertex.u <= 1.f);
        CHECK(vertex.v >= 0.f && vertex.v <= 1.f);
    }

    // No triangle may cross an octant fold: every triangle stays in one
    // quadrant and on one side of the inner equator, and its atlas extent is
    // one grid step rather than a quad spanning a fold.
    constexpr float Eps = 1e-5f;
    constexpr float MaxSpan = 2.2f / 32.f;
    for (size_t start = 0; start < mesh.indices.size(); start += 3) {
        const auto& a = mesh.vertices[mesh.indices[start]];
        const auto& b = mesh.vertices[mesh.indices[start + 1]];
        const auto& c = mesh.vertices[mesh.indices[start + 2]];
        const bx::Vec3 au{2.f * a.u - 1.f, 0, 2.f * a.v - 1.f};
        const bx::Vec3 bu{2.f * b.u - 1.f, 0, 2.f * b.v - 1.f};
        const bx::Vec3 cu{2.f * c.u - 1.f, 0, 2.f * c.v - 1.f};
        const auto span = [](bx::Vec3 x, bx::Vec3 y) {
            return std::hypot(x.x - y.x, x.z - y.z);
        };
        CHECK(span(au, bu) < MaxSpan);
        CHECK(span(bu, cu) < MaxSpan);
        CHECK(span(cu, au) < MaxSpan);
        const std::array<bx::Vec3, 3> points{au, bu, cu};
        bool inOctant = false;
        for (int sx : {-1, 1}) {
            for (int sz : {-1, 1}) {
                for (int side : {-1, 1}) {
                    bool same = true;
                    for (const auto& point : points) {
                        const float u = point.x;
                        const float v = point.z;
                        if (float(sx) * u < -Eps || float(sz) * v < -Eps)
                            same = false;
                        if (side < 0) {
                            if (std::abs(u) + std::abs(v) > 1.f + Eps)
                                same = false;
                        } else if (std::abs(u) + std::abs(v) < 1.f - Eps) {
                            same = false;
                        }
                    }
                    inOctant = inOctant || same;
                }
            }
        }
        CHECK(inOctant);
    }

    // North pole: all four northern octants own one shared centre vertex.
    const auto centre = verticesAt(mesh, 0.0, 0.0);
    CHECK(centre.size() == 4);
    CHECK(samePositions(centre, 1e-6f));
    // South pole is four atlas corners and must collapse to one position.
    std::vector<const preview_planet::Vertex*> south;
    for (const auto [u, v] :
         {std::pair{1.0, 1.0}, {-1.0, 1.0}, {-1.0, -1.0}, {1.0, -1.0}}) {
        const auto vertices = verticesAt(mesh, u, v);
        CHECK(vertices.size() == 1);
        south.insert(south.end(), vertices.begin(), vertices.end());
    }
    CHECK(south.size() == 4);
    CHECK(samePositions(south, 1e-6f));
    // Four central tiles meet at the North Pole grid vertex.
    const auto northPole = centre.front()->position;

    // Every shared octant edge owns identical samples from both sides.
    for (int k = 1; k < 64; ++k) {
        const double t = double(k) / 64.0;
        const auto equator = verticesAt(mesh, t, 1.0 - t);
        CHECK(equator.size() == 2);
        CHECK(samePositions(equator, 1e-6f));
        const auto radial = verticesAt(mesh, t, 0.0);
        CHECK(radial.size() == 2);
        CHECK(samePositions(radial, 1e-6f));
    }
    // Side midpoints are repetitions of one physical equatorial vertex on
    // four octant corners.
    for (const auto [u, v] :
         {std::pair{1.0, 0.0}, {-1.0, 0.0}, {0.0, 1.0}, {0.0, -1.0}}) {
        const auto vertices = verticesAt(mesh, u, v);
        CHECK(vertices.size() == 4);
        CHECK(samePositions(vertices, 1e-6f));
    }

    // The square boundary is a folded seam, not a texture repeat: the two
    // halves of each edge must coincide in 3D so no hole appears.
    for (int k = 0; k <= 64; ++k) {
        const double t = double(k) / 64.0;
        const auto left = sphere_octahedral::directionFromUv(1.0, t);
        const auto right = sphere_octahedral::directionFromUv(1.0, -t);
        CHECK(std::abs(left.x - right.x) < 1e-9);
        CHECK(std::abs(left.y - right.y) < 1e-9);
        CHECK(std::abs(left.z - right.z) < 1e-9);
    }
    // The north pole has four distinct neighbouring tiles and no duplicate
    // position that belongs to a second pole copy.
    CHECK(std::abs(northPole.y - preview_sphere::Radius) < 1e-5f);
}

TEST(preview_sphere_every_region_is_pickable) {
    for (const int regions : {2, 4}) {
        std::string missed;
        for (int z = 0; z < regions; ++z) {
            for (int x = 0; x < regions; ++x) {
                if (!aimedPick(regions, x, z)) {
                    missed +=
                        "(" + std::to_string(x) + "," + std::to_string(z) + ")";
                }
            }
        }
        if (!missed.empty())
            throw std::runtime_error("Unreachable sphere regions in " +
                                     std::to_string(regions) + "x" +
                                     std::to_string(regions) + ": " + missed);
    }
}

TEST(preview_sphere_poles_have_no_pickable_hole) {
    // Exact north pole is the atlas centre. It is a grid vertex shared by
    // four central regions, all of which are valid canonical answers.
    const auto north = pickDirection({0, 1, 0}, [](const MapPoint& hit) {
        return (int(hit.x) == 1 || int(hit.x) == 2) &&
               (int(hit.z) == 1 || int(hit.z) == 2);
    });
    CHECK(north);

    // The South Pole has four atlas corner representatives. The inverse
    // projection chooses (N,N) deterministically for the exact direction, but
    // a pixel near it can legally land in any corner region. The picker must
    // never leave a hole.
    const auto south = pickDirection({0, -1, 0}, [](const MapPoint& hit) {
        const int x = int(hit.x);
        const int z = int(hit.z);
        return (x == 0 || x == 3) && (z == 0 || z == 3);
    });
    CHECK(south);

    // Off-axis paths around both poles: the four central regions meet at the
    // North Pole and the four corner regions meet at the South Pole.
    for (const int z : {1, 2})
        for (const int x : {1, 2}) CHECK(aimedPick(4, x, z));
    for (const int z : {0, 3})
        for (const int x : {0, 3}) CHECK(aimedPick(4, x, z));
}

TEST(preview_sphere_landing_matches_flat_map_region) {
    constexpr int Regions = 4;
    const auto wrap = WorldWrap::fromRegions(Regions, Regions);
    const auto flat =
        PreviewTransform::fitWorld(Viewport, 12.f, Regions, Regions);
    for (const auto [x, z] : {std::pair{0, 0},
                              {Regions - 1, 0},
                              {0, Regions - 1},
                              {Regions - 1, Regions - 1},
                              {1, 1},
                              {2, 2},
                              {1, 2},
                              {2, 1}}) {
        const auto sphere = aimedPick(Regions, x, z);
        CHECK(sphere);
        const auto pixel =
            pixelCenter(flat.toScreen(double(x) + .5, double(z) + .5));
        const auto region = flat.canonicalRegionAt(pixel.x, pixel.y, wrap);
        CHECK(region);
        CHECK(region->x == x && region->y == z);
        CHECK(int(sphere->x) == x && int(sphere->z) == z);

        PreviewNavigation flatNav;
        flatNav.reset(Regions, Regions, wrap);
        flatNav.setViewport(Viewport, 1.f);
        flatNav.setInteractive(true);
        CHECK(flatNav.pointerDown(pixel.x, pixel.y,
                                  PreviewNavigation::LeftButton));
        CHECK(
            flatNav.pointerUp(pixel.x, pixel.y, PreviewNavigation::LeftButton));
        CHECK(flatNav.view() == PreviewView::Regional);

        PreviewNavigation sphereNav;
        sphereNav.reset(Regions, Regions, wrap);
        sphereNav.setViewport(Viewport, 1.f);
        sphereNav.setInteractive(true);
        CHECK(sphereNav.openRegional(sphere->x, sphere->z) ==
              PreviewAction::EnteredRegional);
        CHECK(std::abs(flatNav.regionalCenterX() -
                       sphereNav.regionalCenterX()) < .05);
        CHECK(std::abs(flatNav.regionalCenterZ() -
                       sphereNav.regionalCenterZ()) < .05);
    }
}

TEST(preview_sphere_orbit_bodies_stay_clear) {
    for (int sample = 0; sample < 128; ++sample) {
        const double turn = double(sample) / 128.0;
        const auto sun = preview_sphere::orbitBody(turn);
        const auto moon = preview_sphere::orbitBody(turn + .5);
        CHECK(bx::isEqual(sun, preview_sphere::orbitBody(turn + 1.0), 1e-5f));
        CHECK(bx::length(sun) >
              preview_sphere::Radius + preview_planet::SunRadius);
        CHECK(bx::length(moon) >
              preview_sphere::Radius + preview_planet::MoonRadius);
        CHECK(bx::length(bx::sub(sun, moon)) >
              preview_planet::SunRadius + preview_planet::MoonRadius);
    }
}
