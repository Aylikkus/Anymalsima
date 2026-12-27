#pragma once

#include <algorithm>
#include <cmath>

#include "world/topology/surface_topology.hpp"
#include "world/world_wrap.hpp"

// Derived local solar time. The global WorldClock stays the only saved time
// authority; a local offset is a pure function of position and the world
// topology, so reload never stores or restores it.
//
// Sphere: longitude around +Y, with +Z as the reference meridian. The sun's
// hour angle is zero at global noon over +Z, so a point at longitude L is
// offset by -L/(2*pi) days. Time zones are longitude bands and fall out of the
// same spin model as polar day and night. Longitude is meaningless at the
// poles, so the offset fades to zero above the polar cap.
//
// Torus: major angle around the axis, matching the 3D preview's major orbit
// phase. X runs once around the major circle and X=0 is the reference
// meridian, so the whole tube (inner rim, outer rim and everything between)
// shares one zone and the offset is independent of the tube angle / Z. The
// offset is -X/W turns, wrapped to [-12, 12) hours like a sphere's longitude.
namespace world_time {

struct LocalSolarTime {
    // Local world days (global days plus the offset) and its day fraction.
    double days = 0;
    double timeOfDay = 0;
    // Local time minus global time, wrapped to [-12, 12) hours.
    double offsetHours = 0;
};

inline double longitudeRadians(const SurfaceTopology& topology, double x,
                               double z) {
    if (topology.isSphere()) {
        const auto direction = topology.directionAt(x, z);
        if (!(std::hypot(direction.x, direction.z) > 1e-12)) return 0;
        return std::atan2(direction.x, direction.z);
    }
    if (topology.isTorus()) {
        const double period = double(topology.tilesX());
        if (!(period > 0)) return 0;
        double u = std::fmod(x, period);
        if (u < 0) u += period;
        constexpr double tau = 6.28318530717958647692;
        return std::remainder(tau * u / period, tau);
    }
    return 0;
}

// Longitude is meaningless at a pole, and a tiny step beside it swings the
// angle through all values. Fade the offset out above roughly 78 degrees of
// latitude so local time becomes global time at the cap instead of a
// discontinuity.
inline double polarFade(const SurfaceTopology& topology, double x, double z) {
    if (!topology.isSphere()) return 1;
    const auto direction = topology.directionAt(x, z);
    const double horizontal = std::hypot(direction.x, direction.z);
    const double t = std::clamp((horizontal - .03) / (.20 - .03), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// Local minus global, in hours. `topology` must be the live topology of the
// world being sampled.
inline double offsetHours(const SurfaceTopology& topology, double x, double z) {
    if (!topology.isSphere() && !topology.isTorus()) return 0;
    constexpr double tau = 6.28318530717958647692;
    const double hours = -longitudeRadians(topology, x, z) / tau * 24.0;
    return std::remainder(hours * polarFade(topology, x, z), 24.0);
}

// Convenience for map labels and per-region data. The player's clock uses the
// continuous position form above, so walking never steps at a region border.
inline double regionOffsetHours(const SurfaceTopology& topology, int regionX,
                                int regionZ) {
    const double size = double(WorldWrap::RegionSize);
    return offsetHours(topology, (double(regionX) + .5) * size,
                       (double(regionZ) + .5) * size);
}

inline LocalSolarTime at(const SurfaceTopology& topology, double worldDays,
                         double x, double z) {
    LocalSolarTime local;
    local.offsetHours = offsetHours(topology, x, z);
    local.days = worldDays + local.offsetHours / 24.0;
    local.timeOfDay = local.days - std::floor(local.days);
    return local;
}

inline double localDays(const SurfaceTopology& topology, double worldDays,
                        double x, double z) {
    return worldDays + offsetHours(topology, x, z) / 24.0;
}

}  // namespace world_time
