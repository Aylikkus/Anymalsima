#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "render/sky_state.hpp"
#include "world/climate/solar.hpp"
#include "world/enums.hpp"

// World days, fractional. 0.5 is global noon.
//
// A sphere uses the shared spin-axis path: day 0 is northern midwinter and the
// seasonal declination produces local time zones and polar day/night. A torus
// keeps the original tilted global great-circle path; its own time-zone model
// (major angle from the 3D preview) is future work.
inline SkyState skyAtTime(double worldDays, uint64_t worldSeed = 0,
                          WorldShape shape = WorldShape::Torus) {
    SkyState sky;
    if (shape == WorldShape::SphereOctahedral) {
        const auto direction = world_solar::direction(worldDays);
        // The global day/night scalar follows the reference meridian's
        // equator. Surface and sky shading use the local sun dot instead, so
        // polar day and polar night do not need a separate branch.
        const auto reference = world_solar::referenceAltitude(worldDays);
        const float t = float(std::clamp((reference + 0.18) / 0.40, 0.0, 1.0));
        const float daylight = t * t * (3.f - 2.f * t);
        sky.sun = {float(direction.x), float(direction.y), float(direction.z),
                   std::lerp(0.16f, 1.f, daylight)};
    } else {
        // Torus keeps one global elevation; position does not create a time
        // zone yet.
        const double timeOfDay = worldDays - std::floor(worldDays);
        const double angle = (timeOfDay - 0.25) * world_solar::Tau;
        const double height = std::sin(angle);
        const double tilt = world_solar::AxialTiltRadians;
        const auto elevation = float(height * std::cos(tilt));
        const float t = std::clamp((elevation + 0.18f) / 0.40f, 0.f, 1.f);
        const float daylight = t * t * (3.f - 2.f * t);
        sky.sun = {float(std::cos(angle)), elevation,
                   float(height * std::sin(tilt)),
                   std::lerp(0.16f, 1.f, daylight)};
    }
    // SplitMix64 samples preserve variation from every bit of the world seed.
    for (float& value : sky.seed) {
        worldSeed += 0x9e3779b97f4a7c15ull;
        uint64_t bits = worldSeed;
        bits = (bits ^ (bits >> 30)) * 0xbf58476d1ce4e5b9ull;
        bits = (bits ^ (bits >> 27)) * 0x94d049bb133111ebull;
        bits ^= bits >> 31;
        value = float(bits >> 40) / 16777216.f;
    }
    return sky;
}

// Shared CPU daylight helper. `sunDirection` and `surfaceDirection` are unit
// vectors in the same frame; the result is 0 at night and 1 in full daylight.
// It mirrors the sky's twilight band so gameplay fields and shader sun
// presentation give the same day/night answer. Overhead sky exposure (voxel
// sunlight) stays a separate quantity and is not derived from this dot.
inline float daylightFactor(const std::array<float, 4>& sunDirection,
                            double surfaceX, double surfaceY, double surfaceZ) {
    const double length = std::sqrt(double(sunDirection[0]) * sunDirection[0] +
                                    double(sunDirection[1]) * sunDirection[1] +
                                    double(sunDirection[2]) * sunDirection[2]);
    if (!(length > 0)) return 0.f;
    const double directional = (double(sunDirection[0]) * surfaceX +
                                double(sunDirection[1]) * surfaceY +
                                double(sunDirection[2]) * surfaceZ) /
                               length;
    const float t = std::clamp((float(directional) + 0.18f) / 0.40f, 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}

inline float daylightFactor(const SkyState& sky, double surfaceX,
                            double surfaceY, double surfaceZ) {
    return daylightFactor(sky.sun, surfaceX, surfaceY, surfaceZ);
}
