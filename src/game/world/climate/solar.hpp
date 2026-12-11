#pragma once

#include <cmath>
#include <numbers>

#include "world/climate/world_calendar.hpp"
#include "world/topology/sphere_octahedral.hpp"

// Shared spherical sun path. The planet spins around +Y; the reference
// meridian points along +Z and the sun's hour angle is zero at global noon.
// The axial tilt gives a seasonal declination from the calendar: day 0 is
// northern midwinter (negative declination), day 180 is northern midsummer.
//
// A surface at direction n sees local daylight from dot(sun, n). Polar day and
// polar night fall out of that dot; no separate per-latitude rule is needed.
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

}  // namespace world_solar
