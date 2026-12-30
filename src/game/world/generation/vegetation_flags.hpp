#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

#include "world/enums.hpp"
#include "world/generation/features/definition.hpp"
#include "world/generation/region.hpp"
#include "world/generation/soil_generator.hpp"
#include "world/save/world_meta.hpp"
#include "world/world_wrap.hpp"

// Local vegetation modifiers for the four density flags. A flag is a region
// label, but its effect must not stop on a region border: the status is a
// continuous, noise-warped field around the flagged regions, just like the
// Ice Grave. The same weights feed generated cover, tree/flora candidate
// density, germination, growth and the effective soil-quality lookup.
//
// Worlds older than WorldMeta::VegetationFlagsVersion return empty weights
// so their generated cover, candidates and growth remain reproducible.
namespace vegetation {

inline constexpr const char* AshBlockName = "blocks.ash";

// Strength 0..1 for every density flag at a point.
struct Weights {
    // Legacy native channels used when a context-free probe runs.
    float dense = 0;
    float clearing = 0;
    float burned = 0;
    float dead = 0;
    // Compiled data-driven channels, indexed from the catalog.
    std::array<float, features::MaxWeightChannels> channels{};

    bool any() const {
        if (dense > 0 || clearing > 0 || burned > 0 || dead > 0) return true;
        return std::ranges::any_of(channels,
                                   [](float value) { return value > 0; });
    }
};

namespace detail {
inline double smooth(double value) {
    value = std::clamp(value, 0.0, 1.0);
    return value * value * (3 - 2 * value);
}

inline int blend(int from, int to, double weight) {
    return int(std::lround(from + (to - from) * std::clamp(weight, 0.0, 1.0)));
}

struct FlagTuning {
    float fade;
    float warp;
    uint32_t salt;
};

// Border blend half-widths in tiles and the noise amplitude that makes the
// interior edge irregular. Clearing and burned areas fade slightly wider so
// a stand thins into the neighbouring forest instead of stopping at a line.
inline constexpr std::array<FlagTuning, 4> Tuning{{
    {40.f, 11.f, 0x56b31a71u},  // dense
    {38.f, 10.f, 0x2c9e4f13u},  // clearing
    {34.f, 9.f, 0x71d5a83bu},   // burned
    {46.f, 12.f, 0x3a8c62d7u},  // dead
}};

inline constexpr uint32_t DeadSalt = 0x5f1c2e93u;
inline constexpr uint32_t AshSalt = 0x18b7c45du;
inline constexpr uint32_t AshDetailSalt = 0x6e29a3f1u;
inline constexpr uint32_t BumpSalt = 0x42d97b0fu;

// Dense forest raises the quality floor and favours trees and understory.
inline constexpr int DenseQualityFloor = 75;
inline constexpr double DenseTreeBoost = 1.7;
inline constexpr double DenseUnderstoryBoost = 1.25;
inline constexpr double DenseCoverBoost = 1.1;
// Clearing keeps grass and low plants but strongly suppresses woody growth.
inline constexpr double ClearingTreeFactor = .10;
inline constexpr double ClearingWoodyFlora = .18;
inline constexpr double ClearingUnderstory = 1.0;
// Burned areas stay permanently sparse; the few survivors grow normally.
inline constexpr double BurnedTreeFactor = .08;
inline constexpr double BurnedFloraFactor = .10;
inline constexpr double BurnedCoverFactor = .10;
// Dead cores establish nothing. The quality baseline survives underneath.
inline constexpr double DeadFactor = 0.0;
}  // namespace detail

// One pass over the 3x3 region neighbourhood. `regionAt` must return the
// region for the supplied wrapped/clamped region coordinate. x/z are in the
// caller's canonical tile frame; periodX/periodZ are the wrapping periods.
template <typename RegionAt>
inline Weights weightsAt(const RegionAt& regionAt, double x, double z,
                         int periodX, int periodZ, uint32_t seed,
                         int generatorVersion, bool sphere = false) {
    Weights out;
    if (generatorVersion < WorldMeta::VegetationFlagsVersion) return out;
    constexpr double regionSize = WorldWrap::RegionSize;
    constexpr std::array<FeatureMask, 4> flags{
        FeatureMask::DENSE_FOREST, FeatureMask::CLEARING,
        FeatureMask::BURNED_AREA, FeatureMask::DEAD_ZONE};
    const int cx = int(std::floor(x / regionSize));
    const int cz = int(std::floor(z / regionSize));
    const double offset = sphere ? .5 : 0.;
    const double rx = (x + offset) / regionSize, rz = (z + offset) / regionSize;
    std::array<bool, 4> centre{};
    std::array<double, 4> inside, outside;
    inside.fill(1.0);
    outside.fill(std::numeric_limits<double>::infinity());
    for (int dz = -1; dz <= 1; ++dz)
        for (int dx = -1; dx <= 1; ++dx) {
            const Region& region = regionAt(cx + dx, cz + dz);
            const double x0 = double(cx + dx), x1 = x0 + 1;
            const double z0 = double(cz + dz), z1 = z0 + 1;
            const double ddx = std::max({x0 - rx, 0.0, rx - x1});
            const double ddz = std::max({z0 - rz, 0.0, rz - z1});
            const double distance = std::hypot(ddx, ddz);
            for (size_t i = 0; i < flags.size(); ++i) {
                if (dx == 0 && dz == 0 && region.hasFeature(flags[i]))
                    centre[i] = true;
                if (region.hasFeature(flags[i]))
                    outside[i] = std::min(outside[i], distance);
                else
                    inside[i] = std::min(inside[i], distance);
            }
        }
    float* strengths[4] = {&out.dense, &out.clearing, &out.burned, &out.dead};
    for (size_t i = 0; i < flags.size(); ++i) {
        // Signed distance to the flagged set: negative inside, positive
        // outside. At the border the weight is one half on both sides, so a
        // flagged area blends into its neighbour instead of ending at a
        // rectangle.
        double signedDistance = 0;
        if (centre[i]) {
            signedDistance = -inside[i];
        } else {
            if (!std::isfinite(outside[i])) continue;
            signedDistance = outside[i];
        }
        // The loop measured region rectangles; the tuning below is in tiles.
        signedDistance *= regionSize;
        const auto& tuning = detail::Tuning[i];
        const double warp =
            (SoilGenerator::columnField(x, z, 51, seed ^ tuning.salt, periodX,
                                        periodZ, sphere) -
             .5) *
            2 * tuning.warp;
        const double fade = tuning.fade;
        *strengths[i] =
            float(detail::smooth((fade * .5 - (signedDistance + warp)) / fade));
    }
    return out;
}

// Effective column quality after the flag rules. Dense forest raises the
// quality floor toward 100, clearing caps it at 50, and a dead core collapses
// almost every column to zero with sparse survivors. Burned areas keep their
// natural quality: ash is a surface change, not a fertility change.
inline int applyQuality(int quality, const Weights& weights, double x, double z,
                        uint32_t seed, int periodX, int periodZ) {
    // x/z are already canonical (wrapped), so the sparse draw needs no
    // separate period.
    (void)periodX;
    (void)periodZ;
    int q = std::clamp(quality, 0, 100);
    if (weights.dense > 0) {
        const int dense =
            std::max(q, detail::DenseQualityFloor + int(std::lround(q * .25)));
        q = detail::blend(q, std::min(100, dense), weights.dense);
    }
    if (weights.clearing > 0)
        q = detail::blend(q, std::min(q, 50), weights.clearing);
    if (weights.dead > 0) {
        // Almost every dead-core column is bare. A sparse, high-frequency
        // draw leaves a little of the baseline in isolated pockets; plants
        // are still suppressed there by the dead-zone density factor.
        const double draw =
            SoilGenerator::unit(int64_t(std::floor(x)), int64_t(std::floor(z)),
                                seed ^ detail::DeadSalt);
        const int target = draw > .93 ? std::max(1, q / 2) : 0;
        q = detail::blend(q, target, weights.dead);
    }
    return std::clamp(q, 0, 100);
}

inline double treeFactor(const Weights& weights) {
    double factor = 1;
    factor *= 1 + (detail::DenseTreeBoost - 1) * weights.dense;
    factor *= 1 - (1 - detail::ClearingTreeFactor) * weights.clearing;
    factor *= 1 - (1 - detail::BurnedTreeFactor) * weights.burned;
    factor *= 1 - (1 - detail::DeadFactor) * weights.dead;
    return std::clamp(factor, 0.0, 4.0);
}

inline double floraFactor(const Weights& weights, bool woody) {
    double factor = 1;
    factor *= 1 + (detail::DenseUnderstoryBoost - 1) * weights.dense;
    const double clearing =
        woody ? detail::ClearingWoodyFlora : detail::ClearingUnderstory;
    factor *= 1 - (1 - clearing) * weights.clearing;
    factor *= 1 - (1 - detail::BurnedFloraFactor) * weights.burned;
    factor *= 1 - (1 - detail::DeadFactor) * weights.dead;
    return std::clamp(factor, 0.0, 4.0);
}

inline double coverFactor(const Weights& weights) {
    double factor = 1;
    factor *= 1 + (detail::DenseCoverBoost - 1) * weights.dense;
    factor *= 1 - (1 - detail::BurnedCoverFactor) * weights.burned;
    factor *= 1 - (1 - detail::DeadFactor) * weights.dead;
    return std::clamp(factor, 0.0, 2.0);
}

// Sparse ash patches inside a burned area. The patches are coherent at a
// small scale and still cover only a fraction of the burned ground.
inline bool ashAt(const Weights& weights, double x, double z, uint32_t seed,
                  int periodX, int periodZ, bool sphere = false) {
    if (weights.burned <= .45f) return false;
    const double broad = SoilGenerator::columnField(
        x, z, 7, seed ^ detail::AshSalt, periodX, periodZ, sphere);
    const double detail =
        SoilGenerator::unit(int64_t(std::floor(x)), int64_t(std::floor(z)),
                            seed ^ detail::AshDetailSalt);
    const double draw = broad * .68 + detail * .32;
    const double strength =
        std::clamp((weights.burned - .45f) / .55f, 0.f, 1.f);
    const double threshold = .66 - .16 * strength;
    return draw > threshold;
}

// A subset of ash patches gains a one-block raised pile. The bump is applied
// by the terrain height field, so chunks, distant LOD, collision and saved
// edit baselines all see the same ground.
inline bool ashBumpAt(const Weights& weights, double x, double z, uint32_t seed,
                      int periodX, int periodZ) {
    if (!ashAt(weights, x, z, seed, periodX, periodZ)) return false;
    return SoilGenerator::field(x, z, 13, seed ^ detail::BumpSalt, periodX,
                                periodZ) > .57;
}

}  // namespace vegetation
