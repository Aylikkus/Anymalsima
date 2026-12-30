#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

#include "catalog.hpp"
#include "world/generation/features/context.hpp"
#include "world/generation/region.hpp"
#include "world/generation/soil_generator.hpp"
#include "world/generation/vegetation_flags.hpp"

namespace features {

// Sample every compiled regional weight channel from the 3x3 region
// neighbourhood around a column. `regionAt(rx, rz)` returns the region in
// the caller's signed chart; periodX/periodZ are tile wrap periods (0 when
// an axis does not wrap). Pure apart from `regionAt`; no allocation.
template <typename RegionAt>
inline vegetation::Weights sampleWeights(const Catalog& catalog,
                                         const Context* context,
                                         const RegionAt& regionAt, double x,
                                         double z, int periodX, int periodZ,
                                         uint32_t seed, bool sphere) {
    vegetation::Weights out;
    const size_t count = catalog.weights.size();
    if (count == 0) return out;
    constexpr double regionSize = 128.0;
    const int cx = int(std::floor(x / regionSize));
    const int cz = int(std::floor(z / regionSize));
    const double offset = sphere ? .5 : 0.;
    const double rx = (x + offset) / regionSize;
    const double rz = (z + offset) / regionSize;
    std::array<bool, MaxWeightChannels> centre{};
    std::array<double, MaxWeightChannels> inside;
    std::array<double, MaxWeightChannels> outside;
    inside.fill(1.0);
    outside.fill(std::numeric_limits<double>::infinity());
    // Visit the 3x3 neighbourhood once and test every channel against the
    // same region. This preserves each channel's distance definition while
    // avoiding repeated region fetches and rectangle distances.
    for (int dz = -1; dz <= 1; ++dz)
        for (int dx = -1; dx <= 1; ++dx) {
            const Region& region = regionAt(cx + dx, cz + dz);
            const double x0 = double(cx + dx), x1 = x0 + 1;
            const double z0 = double(cz + dz), z1 = z0 + 1;
            const double ddx = std::max({x0 - rx, 0.0, rx - x1});
            const double ddz = std::max({z0 - rz, 0.0, rz - z1});
            const double distance = std::hypot(ddx, ddz);
            for (size_t i = 0; i < count; ++i) {
                const bool present = region.hasFeature(
                    catalog.references[catalog.weights[i].feature], context);
                if (dx == 0 && dz == 0 && present) centre[i] = true;
                if (present)
                    outside[i] = std::min(outside[i], distance);
                else
                    inside[i] = std::min(inside[i], distance);
            }
        }
    for (size_t i = 0; i < count; ++i) {
        const auto& weight = catalog.weights[i];
        double signedDistance = 0;
        if (centre[i]) {
            signedDistance = -inside[i];
        } else {
            if (!std::isfinite(outside[i])) continue;
            signedDistance = outside[i];
        }
        signedDistance *= regionSize;
        const double warp =
            (SoilGenerator::columnField(x, z, 51, seed ^ weight.salt, periodX,
                                        periodZ, sphere) -
             .5) *
            2 * weight.warp;
        const double fade = weight.fade;
        const double value = signedDistance + warp;
        double t = (fade * .5 - value) / fade;
        t = std::clamp(t, 0.0, 1.0);
        out.channels[i] = float(t * t * (3.0 - 2.0 * t));
    }
    return out;
}
// Ground-cover, flora, tree and soil effects compiled from feature JSON.
double treeFactor(const Catalog& catalog, const vegetation::Weights& weights);
double floraFactor(const Catalog& catalog, const vegetation::Weights& weights,
                   bool woody);
double coverFactor(const Catalog& catalog, const vegetation::Weights& weights);
int applyQuality(const Catalog& catalog, int quality,
                 const vegetation::Weights& weights, double x, double z,
                 uint32_t seed);

// A matching surface patch reports its resolved block. Bumps evaluate the
// patch with the legacy Torus field and then roll the independent bump field.
bool patchActive(const PatchEffect& patch, const vegetation::Weights& weights,
                 double x, double z, uint32_t seed, int periodX, int periodZ,
                 bool sphere);
bool patchBumpActive(const PatchEffect& patch,
                     const vegetation::Weights& weights, double x, double z,
                     uint32_t seed, int periodX, int periodZ);
}  // namespace features
