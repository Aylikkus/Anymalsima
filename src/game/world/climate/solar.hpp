#pragma once

#include <cmath>
#include <numbers>

#include "world/climate/world_calendar.hpp"
#include "world/topology/sphere_octahedral.hpp"

// Shared sun paths. Sphere: the planet spins around +Y; the reference
// meridian points along +Z and the sun's hour angle is zero at global noon.
// The axial tilt gives a seasonal declination from the calendar: day 0 is
// northern midwinter (negative declination), day 180 is northern midsummer.
// A surface at direction n sees local daylight from dot(sun, n). Polar day and
// polar night fall out of that dot; no separate per-latitude rule is needed.
//
// Torus: the legacy tilted great-circle path, shifted around the major circle
// by the local X angle (the 3D preview's major orbit phase). The whole tube at
// one X shares a time zone, so the offset is independent of Z. X = 0 is the
// reference meridian; the existing global torus sky is the local sky there.
namespace world_solar {

inline constexpr double Tau = 2.0 * std::numbers::pi;
// Kept in the same range as the original sky so the look does not jump.
inline constexpr double AxialTiltRadians = 20.0 * std::numbers::pi / 180.0;

// Solar declination from the 360-day calendar in world_calendar.
inline double declination(double worldDays) {
    return -AxialTiltRadians *
           std::cos(Tau * world_calendar::yearFraction(worldDays));
}

// Angle around the spin axis. 0 at global noon, +pi/2 after six hours.
inline double hourAngle(double worldDays) {
    double timeOfDay = std::fmod(worldDays, 1.0);
    if (timeOfDay < 0) timeOfDay += 1.0;
    return Tau * (timeOfDay - 0.5);
}

// Unit direction toward the sun in the planet frame (+Y north, +Z reference
// meridian).
inline sphere_octahedral::SphereDirection direction(double worldDays) {
    const double declinationRadians = declination(worldDays);
    const double angle = hourAngle(worldDays);
    const double horizontal = std::cos(declinationRadians);
    return {horizontal * std::sin(angle), std::sin(declinationRadians),
            horizontal * std::cos(angle)};
}

// Altitude at the reference meridian's equator. Used only as the global
// day/night scalar for weather tint; surface lighting uses the local dot.
inline double referenceAltitude(double worldDays) {
    return std::cos(declination(worldDays)) * std::cos(hourAngle(worldDays));
}

// Torus reference sun direction at X = 0. Matches the original torus sky
// path: midnight at day fraction 0, sunrise at .25, noon at .5, sunset at .75.
inline sphere_octahedral::SphereDirection torusDirection(double worldDays) {
    double timeOfDay = std::fmod(worldDays, 1.0);
    if (timeOfDay < 0) timeOfDay += 1.0;
    const double angle = (timeOfDay - 0.25) * Tau;
    const double height = std::sin(angle);
    const double cosTilt = std::cos(AxialTiltRadians);
    const double sinTilt = std::sin(AxialTiltRadians);
    return {std::cos(angle), height * cosTilt, height * sinTilt};
}

// Shift a torus reference sun to a point at major coordinate x. The local
// angle decreases by x / tilesX turns (local solar time is global minus that
// fraction), matching world_time::offsetHours for torus worlds.
inline sphere_octahedral::SphereDirection torusLocalDirection(
    const sphere_octahedral::SphereDirection& reference, double x,
    double tilesX) {
    if (!(tilesX > 0)) return reference;
    double u = std::fmod(x, tilesX);
    if (u < 0) u += tilesX;
    u /= tilesX;
    const double shift = -Tau * u;
    const double cosTilt = std::cos(AxialTiltRadians);
    const double sinTilt = std::sin(AxialTiltRadians);
    const double cosGlobal = reference.x;
    const double sinGlobal = reference.y * cosTilt + reference.z * sinTilt;
    const double c = std::cos(shift), s = std::sin(shift);
    const double cosLocal = cosGlobal * c - sinGlobal * s;
    const double sinLocal = sinGlobal * c + cosGlobal * s;
    return {cosLocal, sinLocal * cosTilt, sinLocal * sinTilt};
}

}  // namespace world_solar
