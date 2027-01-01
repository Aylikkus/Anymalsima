#pragma once

#include <algorithm>
#include <cmath>

#include "world/consts.hpp"

// Maps the normalized world-map height (0..1, sea at 0.5) to a world Y.
// Plains stay close to the sea; above MountainStart the profile rises
// exponentially so mountains tower over the lowlands.
namespace HeightProfile {
inline constexpr float SeaHeight = .5f;
inline constexpr float MountainStart = .6f;
// The world-map noise practically never exceeds ~0.85 (measured p99.9 is
// ~0.76-0.78 across seeds), so the curve reaches PeakY there and clamps.
inline constexpr float MountainTop = .85f;
inline constexpr int OceanFloorY = 64;
inline constexpr int PlainsTopY = 460;
inline constexpr int SkySpace = 128;
inline constexpr int PeakY = WORLD_HEIGHT_Y - SkySpace;
inline constexpr float MountainCurve = 1.8f;
// The map noise rarely approaches zero, so a linear submerged curve leaves
// the deepest basins far above the floor. Preserve the old 128-tile shallow
// shelf profile down to OceanShelfHeight, then steepen the continental slope
// until deep basins reach OceanFloorY at OceanDeepHeight and clamp below it.
inline constexpr float OceanShelfHeight = .42f;
inline constexpr float OceanDeepHeight = .25f;
inline constexpr double OceanShallowDepthScale = 128.0;

inline double submergedHeight(double h) {
    const double u = 1.0 - h / double(SeaHeight);
    const double shelf = 1.0 - double(OceanShelfHeight) / double(SeaHeight);
    const double deep = 1.0 - double(OceanDeepHeight) / double(SeaHeight);
    if (u <= shelf) return double(SEA_LEVEL_Y) - OceanShallowDepthScale * u;
    if (u >= deep) return double(OceanFloorY);
    const double x = (u - shelf) / (deep - shelf);
    const double shallow = OceanShallowDepthScale * shelf;
    return double(SEA_LEVEL_Y) -
           (shallow + (double(SEA_LEVEL_Y - OceanFloorY) - shallow) * x * x);
}

inline int heightToY(float h) {
    h = std::clamp(h, 0.f, 1.f);
    float y;
    if (h < SeaHeight) {
        return std::clamp(int(submergedHeight(double(h))), 0, PeakY);
    } else if (h < MountainStart) {
        y = SEA_LEVEL_Y + (PlainsTopY - SEA_LEVEL_Y) * (h - SeaHeight) /
                              (MountainStart - SeaHeight);
    } else {
        const float t =
            std::min(1.f, (h - MountainStart) / (MountainTop - MountainStart));
        y = PlainsTopY + (PeakY - PlainsTopY) *
                             (std::exp(MountainCurve * t) - 1) /
                             (std::exp(MountainCurve) - 1);
    }
    return std::clamp(int(y), 0, PeakY);
}

// Continuous version of the same curve. Region heights round it to whole
// metres, but terrain sampling must keep the fraction: a rounded base is a
// one-metre staircase whose slope is 1.0 at every step, which strips soil from
// every plain. Chunk surfaces add their own relief to this value.
inline double heightToYContinuous(float h) {
    h = std::clamp(h, 0.f, 1.f);
    double y;
    if (h < SeaHeight) {
        return std::clamp(submergedHeight(double(h)), 0.0, double(PeakY));
    } else if (h < MountainStart) {
        y = SEA_LEVEL_Y + (PlainsTopY - SEA_LEVEL_Y) * (h - SeaHeight) /
                              (MountainStart - SeaHeight);
    } else {
        const float t =
            std::min(1.f, (h - MountainStart) / (MountainTop - MountainStart));
        y = PlainsTopY + (PeakY - PlainsTopY) *
                             (std::exp(MountainCurve * t) - 1) /
                             (std::exp(MountainCurve) - 1);
    }
    return std::clamp(y, 0.0, double(PeakY));
}
}  // namespace HeightProfile
