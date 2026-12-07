#pragma once

#include <bx/math.h>

#include <array>
#include <optional>
#include <vector>

#include "core/geometry.hpp"
#include "world/world_wrap.hpp"

namespace preview_planet {

struct Vertex {
    bx::Vec3 position;
    bx::Vec3 normal;
    float u, v;
};

struct Mesh {
    std::vector<Vertex> vertices;
    std::vector<uint16_t> indices;
};

// The aspect bins share a unit outer radius. A wider map gets a larger
// opening and a shorter cross-section.
struct Shape {
    float waistRadius;
    float halfHeight;
    float majorRadius() const { return (1.f + waistRadius) * .5f; }
    float tubeRadius() const { return (1.f - waistRadius) * .5f; }
};

int shapeIndex(WorldWrap wrap);
Shape shape(WorldWrap wrap);
const Mesh& mesh(WorldWrap wrap);
bx::Vec3 surfacePoint(WorldWrap wrap, float u, float v);

inline constexpr float SunRadius = .062f;
inline constexpr float MoonRadius = .046f;
bx::Vec3 orbitBody(Shape shape, double turns);

float zoomBy(float zoom, float wheelSteps);

struct MapPoint {
    double x, z;  // continuous canonical region coordinates
};

struct OrbitBody {
    bx::Vec3 position{bx::InitZero};
    float radius = 0.f;
};

struct Camera {
    static constexpr float Distance = 3.4f;
    static constexpr float FocalLength = 2.55f;

    Rect viewport;
    bx::Quaternion orientation{bx::InitIdentity};
    float zoom = 1.f;
    std::array<OrbitBody, 2> bodies{};

    Vec2 projectionScale() const;
    Vec2 project(bx::Vec3 point) const;
    std::optional<MapPoint> pick(Vec2 pixelCenter, WorldWrap wrap) const;
};

// Rotates the virtual ball in camera space. There is no privileged up axis.
bx::Quaternion turn(Rect viewport, Vec2 from, Vec2 to,
                    bx::Quaternion orientation);

}  // namespace preview_planet
