#include "world/preview/preview_sphere.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <vector>

#include "world/climate/solar.hpp"
#include "world/topology/sphere_octahedral.hpp"
#include "world/world_wrap.hpp"

namespace preview_sphere {
namespace {

constexpr float Tau = 2 * std::numbers::pi_v<float>;
// Even subdivisions along every octant edge. A power of two keeps the shared
// edge sample coordinates exact, so the two octants that meet on an edge
// produce bit-identical positions.
constexpr int Segments = 64;
constexpr int PatchGrid = 16;

using preview_planet::Vertex;

struct Patch {
    bx::Vec3 min{bx::InitZero};
    bx::Vec3 max{bx::InitZero};
    std::vector<uint32_t> triangles;

    bool intersects(bx::Vec3 origin, bx::Vec3 ray, float closest) const {
        float near = 0.f;
        const auto slab = [&](float lo, float hi, float at, float delta) {
            if (std::abs(delta) < 1e-8f) return at >= lo && at <= hi;
            const float a = (lo - at) / delta;
            const float b = (hi - at) / delta;
            near = std::max(near, std::min(a, b));
            closest = std::min(closest, std::max(a, b));
            return near <= closest;
        };
        return slab(min.x, max.x, origin.x, ray.x) &&
               slab(min.y, max.y, origin.y, ray.y) &&
               slab(min.z, max.z, origin.z, ray.z);
    }
};

struct Surface {
    Mesh mesh;
    std::vector<Patch> patches;
};

Surface buildSurface() {
    Surface surface;
    Mesh& mesh = surface.mesh;
    // Eight octants of (Segments + 1) * (Segments + 2) / 2 vertices fit in
    // the preview's uint16 index buffer with plenty of room.
    const auto addVertex = [&](double u, double v) -> uint16_t {
        const auto direction = sphere_octahedral::directionFromUv(u, v);
        const float x = float(direction.x);
        const float y = float(direction.y);
        const float z = float(direction.z);
        mesh.vertices.push_back({bx::Vec3{x * Radius, y * Radius, z * Radius},
                                 bx::Vec3{x, y, z}, float((u + 1.0) * .5),
                                 float((v + 1.0) * .5)});
        return uint16_t(mesh.vertices.size() - 1);
    };
    const auto addTriangle = [&](uint16_t a, uint16_t b, uint16_t c) {
        const auto& pa = mesh.vertices[a].position;
        const auto& pb = mesh.vertices[b].position;
        const auto& pc = mesh.vertices[c].position;
        const auto normal = bx::cross(bx::sub(pb, pa), bx::sub(pc, pa));
        const auto centroid = bx::add(bx::add(pa, pb), pc);
        if (bx::dot(normal, centroid) < 0.f) std::swap(b, c);
        mesh.indices.insert(mesh.indices.end(), {a, b, c});
    };

    // Triangulate one octant triangle with a barycentric lattice. The north
    // octants share their radial edges with each other and their equator edge
    // with the matching south octant; the south octants share square boundary
    // meridians with the opposite south octant. All use the same sample
    // coordinates, so shared vertices land on identical positions.
    const auto octant = [&](double ax, double az, double bx, double bz,
                            double cx, double cz) {
        const int stride = Segments + 1;
        std::vector<uint16_t> grid(size_t(stride) * size_t(stride), 0);
        for (int i = 0; i <= Segments; ++i) {
            for (int j = 0; j <= Segments - i; ++j) {
                const double a = double(i) / Segments;
                const double b = double(j) / Segments;
                const double u = (1.0 - a - b) * ax + a * bx + b * cx;
                const double v = (1.0 - a - b) * az + a * bz + b * cz;
                grid[size_t(i) * size_t(stride) + size_t(j)] = addVertex(u, v);
            }
        }
        for (int i = 0; i < Segments; ++i) {
            for (int j = 0; j < Segments - i; ++j) {
                const auto at = [&](int x, int y) {
                    return grid[size_t(x) * size_t(stride) + size_t(y)];
                };
                addTriangle(at(i, j), at(i + 1, j), at(i, j + 1));
                if (i + j + 2 <= Segments)
                    addTriangle(at(i + 1, j), at(i + 1, j + 1), at(i, j + 1));
            }
        }
    };

    for (int sx : {-1, 1}) {
        for (int sz : {-1, 1}) {
            const double u = double(sx);
            const double v = double(sz);
            // Northern inner triangle: north pole, equator side midpoint,
            // equator side midpoint.
            octant(0.0, 0.0, u, 0.0, 0.0, v);
            // Southern outer triangle: the same equator edge plus the atlas
            // corner, which is one representation of the South Pole.
            octant(u, 0.0, 0.0, v, u, v);
        }
    }

    // Bucket triangles into a coarse atlas patch grid for picking. A patch
    // bounds test rejects almost every triangle before the exact test; the
    // asymmetric folded geometry is left to the triangle test itself.
    surface.patches.resize(PatchGrid * PatchGrid);
    std::vector<uint8_t> used(surface.patches.size(), 0);
    const auto& vertices = mesh.vertices;
    for (size_t start = 0; start < mesh.indices.size(); start += 3) {
        const auto& a = vertices[mesh.indices[start]];
        const auto& b = vertices[mesh.indices[start + 1]];
        const auto& c = vertices[mesh.indices[start + 2]];
        const float u = (a.u + b.u + c.u) / 3.f;
        const float v = (a.v + b.v + c.v) / 3.f;
        const int px = std::clamp(int(u * PatchGrid), 0, PatchGrid - 1);
        const int pz = std::clamp(int(v * PatchGrid), 0, PatchGrid - 1);
        Patch& patch = surface.patches[size_t(pz) * PatchGrid + size_t(px)];
        if (!used[size_t(pz) * PatchGrid + size_t(px)]) {
            patch.min = bx::min(bx::min(a.position, b.position), c.position);
            patch.max = bx::max(bx::max(a.position, b.position), c.position);
            used[size_t(pz) * PatchGrid + size_t(px)] = 1;
        } else {
            patch.min =
                bx::min(patch.min,
                        bx::min(bx::min(a.position, b.position), c.position));
            patch.max =
                bx::max(patch.max,
                        bx::max(bx::max(a.position, b.position), c.position));
        }
        patch.triangles.push_back(uint32_t(start));
    }
    for (size_t i = 0; i < surface.patches.size(); ++i) {
        if (!used[i]) continue;
        // Pad the slabs for a ray exactly through a shared edge.
        surface.patches[i].min = bx::sub(surface.patches[i].min, 1e-6f);
        surface.patches[i].max = bx::add(surface.patches[i].max, 1e-6f);
    }
    return surface;
}

const Surface& sphereSurface() {
    static const Surface surface = buildSurface();
    return surface;
}

double regionExtent(int atlasTiles) {
    return std::max(1.0, double(atlasTiles) / double(WorldWrap::RegionSize));
}

}  // namespace

const Mesh& mesh() { return sphereSurface().mesh; }

bx::Vec3 surfacePoint(int atlasTiles, double tileX, double tileZ) {
    if (atlasTiles <= 0) return {0, Radius, 0};
    const auto direction =
        sphere_octahedral::directionFromAtlas(tileX, tileZ, atlasTiles);
    return {float(direction.x * Radius), float(direction.y * Radius),
            float(direction.z * Radius)};
}

std::optional<preview_planet::MapPoint> pick(
    const preview_planet::Camera& camera, int atlasTiles, Vec2 pixelCenter) {
    const Rect viewport = camera.viewport;
    if (atlasTiles <= 0 || viewport.width <= 0 || viewport.height <= 0 ||
        pixelCenter.x < viewport.x || pixelCenter.y < viewport.y ||
        pixelCenter.x >= viewport.x + viewport.width ||
        pixelCenter.y >= viewport.y + viewport.height)
        return std::nullopt;

    const Vec2 scale = camera.projectionScale();
    const float x =
        (2.f * (pixelCenter.x - viewport.x) / viewport.width - 1.f) / scale.x;
    const float y =
        (1.f - 2.f * (pixelCenter.y - viewport.y) / viewport.height) / scale.y;
    const auto inverse = bx::conjugate(camera.orientation);
    const auto origin =
        bx::mul(bx::Vec3{0, 0, preview_planet::Camera::Distance}, inverse);
    const auto ray = bx::mul(bx::Vec3{x, y, -1.f}, inverse);

    float closest = std::numeric_limits<float>::infinity();
    const float a = bx::dot(ray, ray);
    for (const auto& body : camera.bodies) {
        if (body.radius <= 0.f) continue;
        const auto offset = bx::sub(origin, body.position);
        const float b = bx::dot(offset, ray);
        const float c = bx::dot(offset, offset) - body.radius * body.radius;
        const float discriminant = b * b - a * c;
        if (b >= 0.f || discriminant < 0.f) continue;
        const float t = (-b - std::sqrt(discriminant)) / a;
        if (t > 0.f) closest = std::min(closest, t);
    }

    const auto& surface = sphereSurface();
    const auto& vertices = surface.mesh.vertices;
    const auto& indices = surface.mesh.indices;
    bx::Vec3 hitPoint{bx::InitZero};
    bool hitSurface = false;
    for (const auto& patch : surface.patches) {
        if (patch.triangles.empty()) continue;
        if (!patch.intersects(origin, ray, closest)) continue;
        for (const uint32_t start : patch.triangles) {
            const auto& pa = vertices[indices[start]].position;
            const auto& pb = vertices[indices[start + 1]].position;
            const auto& pc = vertices[indices[start + 2]].position;
            const auto ab = bx::sub(pb, pa);
            const auto ac = bx::sub(pc, pa);
            const auto p = bx::cross(ray, ac);
            const float det = bx::dot(ab, p);
            if (std::abs(det) < 1e-9f) continue;
            const auto offset = bx::sub(origin, pa);
            const float s = bx::dot(offset, p) / det;
            if (s < 0.f || s > 1.f) continue;
            const auto q = bx::cross(offset, ab);
            const float t = bx::dot(ray, q) / det;
            if (t < 0.f || s + t > 1.f) continue;
            const float distance = bx::dot(ac, q) / det;
            if (distance <= 0.f || distance >= closest) continue;
            closest = distance;
            hitPoint = bx::add(origin, bx::mul(ray, distance));
            hitSurface = true;
        }
    }
    if (!hitSurface) return std::nullopt;

    const auto direction = sphere_octahedral::SphereDirection{
        double(hitPoint.x), double(hitPoint.y), double(hitPoint.z)};
    const auto atlas =
        sphere_octahedral::atlasFromDirection(direction, atlasTiles);
    const double extent = regionExtent(atlasTiles);
    preview_planet::MapPoint result;
    result.x = std::clamp(atlas.x / double(WorldWrap::RegionSize), 0.0,
                          std::nextafter(extent, 0.0));
    result.z = std::clamp(atlas.z / double(WorldWrap::RegionSize), 0.0,
                          std::nextafter(extent, 0.0));
    return result;
}

bx::Vec3 orbitBody(double turns) {
    constexpr float OrbitRadius = 1.38f;
    const float declination = float(world_solar::AxialTiltRadians);
    const float horizontal = OrbitRadius * std::cos(declination);
    const float phase = float(turns - std::floor(turns));
    const float angle = Tau * phase;
    // The preview shows the gameplay spin model: a small circle at the
    // calendar's declination around +Y, not the old tilted great circle.
    return {horizontal * std::sin(angle), OrbitRadius * std::sin(declination),
            horizontal * std::cos(angle)};
}

}  // namespace preview_sphere
