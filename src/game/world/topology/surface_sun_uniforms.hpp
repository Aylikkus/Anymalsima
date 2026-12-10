#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <unordered_map>

#include "render/renderer_api.hpp"
#include "world/topology/surface_topology.hpp"

// Per-draw `u_surface_sun` uniforms for spherical worlds (step 6).
//
// The atlas is a flat chart of a sphere: the sun direction used by
// normal-map shading must be the spherical sun expressed in the local atlas
// tangent frame, not one global chart direction. The caller passes the
// canonical position of the draw; this helper computes the frame through
// `SurfaceTopology::sunInAtlasFrame`, optionally turns it 180 degrees for a
// Rotate180 image (the mesh is drawn mirrored), and caches a stable
// ShaderProperty per quantized direction. Quantizing to 1/31 keeps the
// handle count bounded while the direction varies invisibly.
//
// A torus, an unbound sky, or a zero-strength sky returns null: the shaders
// then fall back to `u_sky_sun`.
class SurfaceSunUniforms {
   public:
    // Queued draw commands keep pointers; reset once per pass.
    void beginFrame() {
        map.clear();
        pool.clear();
    }

    ShaderProperty* get(const SurfaceTopology& topology,
                        const std::array<float, 4>& skySun, double canonicalX,
                        double canonicalZ, bool rotate180) {
        if (!topology.isSphere() || topology.tilesX() <= 0 ||
            !(skySun[3] > 0.f))
            return nullptr;
        const auto direction = topology.sunInAtlasFrame(
            {skySun[0], skySun[1], skySun[2]}, canonicalX, canonicalZ);
        const double x = rotate180 ? -direction.x : direction.x;
        const double y = direction.y;
        const double z = rotate180 ? -direction.z : direction.z;
        const auto bin = [](double value) {
            return uint32_t(std::lround(std::clamp(value, -1.0, 1.0) * 31.0) +
                            31);
        };
        const uint32_t key = ((bin(x) << 12) | (bin(z) << 6) | bin(y)) * 2 +
                             (rotate180 ? 1u : 0u);
        if (const auto found = map.find(key); found != map.end())
            return found->second;
        auto* property = &pool.emplace_back();
        property->initVec4("u_surface_sun",
                           {float(x), float(y), float(z), 1.f});
        map.emplace(key, property);
        return property;
    }

   private:
    std::deque<ShaderProperty> pool;
    std::unordered_map<uint32_t, ShaderProperty*> map;
};
