#pragma once

#include <optional>
#include <vector>

#include "core/geometry.hpp"
#include "world/preview/preview_planet.hpp"

// Spherical world-creation preview for the normalized square-domain
// octahedral atlas. The mesh is built from the eight projected octant
// triangles, never by interpolating one quad across a fold. Picking runs in
// 3D against the same mesh and converts the hit direction back through the
// shared inverse projection, so the preview and generation agree on the
// canonical tile under the pointer.
//
// The object-space sphere has radius Radius. Atlas u runs with the mesh
// texture U, and atlas v with texture V. The four square corners all name the
// South Pole; the north pole is the atlas centre.
namespace preview_sphere {

inline constexpr float Radius = 1.f;

using Vertex = preview_planet::Vertex;
using Mesh = preview_planet::Mesh;

// Shared preview mesh. Vertices are unit directions scaled by Radius and are
// duplicated along octant boundaries so no triangle spans a projection fold.
const Mesh& mesh();

// Object-space point of a continuous atlas tile coordinate. tileX/tileZ name
// the atlas in tiles and atlasTiles is N.
bx::Vec3 surfacePoint(int atlasTiles, double tileX, double tileZ);

// Nearest surface or orbiting body hit. The returned MapPoint is continuous
// canonical region coordinates in [0, width) x [0, height); the upper atlas
// alias N is folded to the last owned region so the result is always a valid
// canonical lookup.
std::optional<preview_planet::MapPoint> pick(
    const preview_planet::Camera& camera, int atlasTiles, Vec2 pixelCenter);

// Orbiting body position in preview object space. turns may be any real;
// one turn is a full circuit.
bx::Vec3 orbitBody(double turns);

}  // namespace preview_sphere
