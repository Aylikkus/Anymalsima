#include "world/preview/preview_planet.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <mutex>
#include <numbers>

namespace preview_planet {
namespace {

constexpr int Meridians = 128;
constexpr int ProfileSegments = 128;
constexpr float Tau = 2 * std::numbers::pi_v<float>;

constexpr int AspectSteps = 4;
constexpr int ProfileSamples = 512;

bx::Vec3 position(Shape shape, float u, float angle) {
    const float radius =
        shape.majorRadius() - shape.tubeRadius() * std::cos(angle);
    return {-radius * std::sin(u * Tau), shape.halfHeight * std::sin(angle),
            -radius * std::cos(u * Tau)};
}

using Profile = std::array<float, ProfileSamples + 1>;

Profile arcLengths(Shape shape) {
    Profile lengths{};
    auto last = position(shape, 0, 0);
    for (int i = 1; i <= ProfileSamples; ++i) {
        const auto point = position(shape, 0, Tau * i / ProfileSamples);
        lengths[i] = lengths[i - 1] + bx::length(bx::sub(point, last));
        last = point;
    }
    return lengths;
}

// Near-uniform physical distance per Z row all the way from one rim to the
// other. The slight bias keeps the very first and last regions easy to see.
float profileAngle(const Profile& profile, float v) {
    if (v <= 0) return 0;
    if (v >= 1) return Tau;
    const float along = v + .035f * std::sin(Tau * v);
    const float distance = profile.back() * along;
    const int upper =
        int(std::lower_bound(profile.begin(), profile.end(), distance) -
            profile.begin());
    const float fraction =
        (distance - profile[upper - 1]) / (profile[upper] - profile[upper - 1]);
    return Tau * (upper - 1 + fraction) / ProfileSamples;
}

// A fixed grid of small patches bounds pointer work without changing the
// triangles seen by the renderer. Both surfaces near a lip can pass the
// bounds test, so the picker still compares all candidate hit depths.
struct Patch {
    bx::Vec3 min{bx::InitZero};
    bx::Vec3 max{bx::InitZero};
    size_t firstIndex = 0;
    size_t endIndex = 0;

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
    Profile profile;
};

Surface buildSurface(Shape shape) {
    Surface surface;
    surface.profile = arcLengths(shape);
    Mesh& result = surface.mesh;
    for (int row = 0; row <= ProfileSegments; ++row) {
        const float v = float(row % ProfileSegments) / ProfileSegments;
        const float angle = profileAngle(surface.profile, v);
        for (int col = 0; col <= Meridians; ++col) {
            const float u = float(col % Meridians) / Meridians;
            const float radial = -std::cos(angle) / shape.tubeRadius();
            const float vertical = std::sin(angle) / shape.halfHeight;
            const bx::Vec3 normal{-radial * std::sin(u * Tau), vertical,
                                  -radial * std::cos(u * Tau)};
            result.vertices.push_back(
                {position(shape, u, angle), bx::normalize(normal),
                 float(col) / Meridians, float(row) / ProfileSegments});
        }
    }
    constexpr int PatchSize = 8;
    for (int z = 0; z < ProfileSegments; z += PatchSize) {
        for (int x = 0; x < Meridians; x += PatchSize) {
            const auto start = size_t(z * (Meridians + 1) + x);
            const auto p = result.vertices[start].position;
            Patch patch{p, p, result.indices.size(), 0};
            for (int row = z; row <= z + PatchSize; ++row) {
                for (int col = x; col <= x + PatchSize; ++col) {
                    const uint16_t a = uint16_t(row * (Meridians + 1) + col);
                    const auto vertex = result.vertices[a].position;
                    patch.min = bx::min(patch.min, vertex);
                    patch.max = bx::max(patch.max, vertex);
                    if (row == z + PatchSize || col == x + PatchSize) continue;
                    const uint16_t b = a + 1;
                    const uint16_t c = a + Meridians + 1;
                    const uint16_t d = c + 1;
                    result.indices.insert(result.indices.end(),
                                          {a, c, b, b, c, d});
                }
            }
            patch.endIndex = result.indices.size();
            // Pad the slabs for a ray exactly through a shared edge.
            patch.min = bx::sub(patch.min, 1e-6f);
            patch.max = bx::add(patch.max, 1e-6f);
            surface.patches.push_back(patch);
        }
    }
    return surface;
}

const Surface& atlasSurface(WorldWrap wrap) {
    static std::array<Surface, AspectSteps * 2 + 1> surfaces;
    static std::array<std::once_flag, surfaces.size()> built;
    const auto index = size_t(shapeIndex(wrap) + AspectSteps);
    std::call_once(built[index],
                   [&] { surfaces[index] = buildSurface(shape(wrap)); });
    return surfaces[index];
}

bx::Vec3 ball(Rect viewport, Vec2 point) {
    const float radius = .42f * std::min(viewport.width, viewport.height);
    const float x = (point.x - viewport.x - viewport.width * .5f) / radius;
    const float y = (viewport.y + viewport.height * .5f - point.y) / radius;
    const float r2 = x * x + y * y;
    // A hyperbolic continuation lets the user keep turning past the rim.
    const float z = r2 <= .5f ? std::sqrt(1.f - r2) : .5f / std::sqrt(r2);
    return bx::normalize(bx::Vec3{x, y, z});
}

}  // namespace

int shapeIndex(WorldWrap wrap) {
    if (!wrap.enabled() || !wrap.wrapsZ()) return 0;
    const float ratio = float(wrap.tiles) / float(wrap.depth);
    return std::clamp(int(std::lround(std::log2(ratio) * AspectSteps)),
                      -AspectSteps, AspectSteps);
}

Shape shape(WorldWrap wrap) {
    const float aspect = float(shapeIndex(wrap)) / AspectSteps;
    return {.42f + .075f * aspect, .58f - .115f * aspect};
}

const Mesh& mesh(WorldWrap wrap) { return atlasSurface(wrap).mesh; }

bx::Vec3 surfacePoint(WorldWrap wrap, float u, float v) {
    return position(shape(wrap), u,
                    profileAngle(atlasSurface(wrap).profile, v));
}

bx::Vec3 orbitBody(Shape shape, double turns) {
    const float phase = float(turns - std::floor(turns));
    const float angle = Tau * phase;
    // Expand the meridian ellipse around its own centre. This keeps the
    // bodies outside the surface, including on the passage side.
    constexpr float Clearance = .205f;
    const float radial = shape.majorRadius() -
                         (shape.tubeRadius() + Clearance) * std::cos(angle);
    return {-radial * std::sin(angle),
            (shape.halfHeight + Clearance) * std::sin(angle),
            -radial * std::cos(angle)};
}

float zoomBy(float zoom, float wheelSteps) {
    return std::clamp(zoom * std::pow(1.10f, wheelSteps), .78f, 1.24f);
}

Vec2 Camera::projectionScale() const {
    const float side = std::min(viewport.width, viewport.height);
    return {FocalLength * zoom * side / viewport.width,
            FocalLength * zoom * side / viewport.height};
}

Vec2 Camera::project(bx::Vec3 point) const {
    const auto p = bx::mul(point, orientation);
    const auto scale = projectionScale();
    const float depth = Distance - p.z;
    return {viewport.x + viewport.width * .5f * (1.f + scale.x * p.x / depth),
            viewport.y + viewport.height * .5f * (1.f - scale.y * p.y / depth)};
}

std::optional<MapPoint> Camera::pick(Vec2 pixelCenter, WorldWrap wrap) const {
    if (!wrap.enabled() || !wrap.wrapsZ() || viewport.width <= 0 ||
        viewport.height <= 0 || pixelCenter.x < viewport.x ||
        pixelCenter.y < viewport.y ||
        pixelCenter.x >= viewport.x + viewport.width ||
        pixelCenter.y >= viewport.y + viewport.height)
        return std::nullopt;

    const auto scale = projectionScale();
    const float x =
        (2.f * (pixelCenter.x - viewport.x) / viewport.width - 1.f) / scale.x;
    const float y =
        (1.f - 2.f * (pixelCenter.y - viewport.y) / viewport.height) / scale.y;
    const auto inverse = bx::conjugate(orientation);
    const auto origin = bx::mul(bx::Vec3{0, 0, Distance}, inverse);
    const auto ray = bx::mul(bx::Vec3{x, y, -1.f}, inverse);

    const auto& geometry = atlasSurface(wrap);
    const auto& surface = geometry.mesh;
    float closest = std::numeric_limits<float>::infinity();
    const float a = bx::dot(ray, ray);
    for (const auto& body : bodies) {
        if (body.radius <= 0.f) continue;
        const auto offset = bx::sub(origin, body.position);
        const float b = bx::dot(offset, ray);
        const float c = bx::dot(offset, offset) - body.radius * body.radius;
        const float discriminant = b * b - a * c;
        if (b >= 0.f || discriminant < 0.f) continue;
        const float t = (-b - std::sqrt(discriminant)) / a;
        if (t > 0.f) closest = std::min(closest, t);
    }
    std::optional<MapPoint> hit;
    for (const auto& patch : geometry.patches) {
        if (!patch.intersects(origin, ray, closest)) continue;
        for (size_t i = patch.firstIndex; i < patch.endIndex; i += 3) {
            const auto& a = surface.vertices[surface.indices[i]];
            const auto& b = surface.vertices[surface.indices[i + 1]];
            const auto& c = surface.vertices[surface.indices[i + 2]];
            const auto ab = bx::sub(b.position, a.position);
            const auto ac = bx::sub(c.position, a.position);
            const auto p = bx::cross(ray, ac);
            const float det = bx::dot(ab, p);
            if (std::abs(det) < 1e-9f) continue;
            const auto offset = bx::sub(origin, a.position);
            const float s = bx::dot(offset, p) / det;
            if (s < 0.f || s > 1.f) continue;
            const auto q = bx::cross(offset, ab);
            const float t = bx::dot(ray, q) / det;
            if (t < 0.f || s + t > 1.f) continue;
            const float distance = bx::dot(ac, q) / det;
            if (distance <= 0.f || distance >= closest) continue;
            closest = distance;
            const double u =
                a.u + double(s) * (b.u - a.u) + double(t) * (c.u - a.u);
            const double v =
                a.v + double(s) * (b.v - a.v) + double(t) * (c.v - a.v);
            hit =
                MapPoint{WorldWrap::modf(u * wrap.regions(), wrap.regions()),
                         WorldWrap::modf(v * wrap.regionsZ(), wrap.regionsZ())};
        }
    }
    return hit;
}

bx::Quaternion turn(Rect viewport, Vec2 from, Vec2 to,
                    bx::Quaternion orientation) {
    if (!(viewport.width > 0 && viewport.height > 0)) return orientation;
    const auto a = ball(viewport, from);
    const auto b = ball(viewport, to);
    const auto axis = bx::cross(a, b);
    const float w = 1.f + bx::dot(a, b);
    if (w < 1e-6f) return orientation;
    const auto rotation =
        bx::normalize(bx::Quaternion{axis.x, axis.y, axis.z, w});
    return bx::normalize(bx::mul(rotation, orientation));
}

}  // namespace preview_planet
