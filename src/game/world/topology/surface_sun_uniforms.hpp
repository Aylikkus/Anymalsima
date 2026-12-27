#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <unordered_map>

#include "render/renderer_api.hpp"
#include "world/climate/solar.hpp"
#include "world/topology/surface_topology.hpp"

// Per-draw `u_surface_sun` uniforms for position-dependent sun paths.
//
// The sphere atlas is a flat chart: the sun direction used by normal-map
// shading must be the spherical sun expressed in the local atlas tangent
// frame, not one global chart direction. The caller passes the canonical
// position of the draw; this helper computes the frame through
// `SurfaceTopology::sunInAtlasFrame`. A torus uses the major-angle time zone:
// its local direction is the tilted reference sun shifted by canonical X/W.
// Both cache a stable ShaderProperty per quantized direction. Quantizing to
// 1/31 keeps the handle count bounded while the direction varies invisibly.
//
// The direction is canonical-frame: block and terrain shaders keep the
// geometric normal in canonical coordinates (the model turn is not applied to
// a_normal) and only rotate the normal-mapped result back with
// `surfaceTurnNormal`. A Rotate180 image must therefore not rotate the sun a
// second time.
//
// An unbound/disabled topology, an unbound sky, or a zero-strength sky returns
// null: the shaders then fall back to `u_sky_sun`.
class SurfaceSunUniforms {
   public:
    // Queued draw commands keep pointers; reset once per pass.
    void beginFrame() {
        map.clear();
        pool.clear();
    }

    ShaderProperty* get(const SurfaceTopology& topology,
                        const std::array<float, 4>& skySun, double canonicalX,
                        double canonicalZ) {
        if ((!topology.isSphere() && !topology.isTorus()) ||
            topology.tilesX() <= 0 || !(skySun[3] > 0.f))
            return nullptr;
        const auto direction =
            topology.isSphere()
                ? topology.sunInAtlasFrame({skySun[0], skySun[1], skySun[2]},
                                           canonicalX, canonicalZ)
                : world_solar::torusLocalDirection(
                      {skySun[0], skySun[1], skySun[2]}, canonicalX,
                      topology.tilesX());
        const double x = direction.x;
        const double y = direction.y;
        const double z = direction.z;
        const auto bin = [](double value) {
            return uint32_t(std::lround(std::clamp(value, -1.0, 1.0) * 31.0) +
                            31);
        };
        const uint32_t key = (bin(x) << 12) | (bin(z) << 6) | bin(y);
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
