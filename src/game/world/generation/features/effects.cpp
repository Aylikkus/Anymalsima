#include "effects.hpp"

namespace features {
namespace {
double factor(const std::vector<DensityEffect>& effects,
              const vegetation::Weights& weights, bool woody, double maximum) {
    double result = 1;
    for (const auto& effect : effects) {
        const double weight = weights.channels[effect.channel];
        const double value = woody ? effect.primary : effect.secondary;
        result *= 1 + (value - 1) * weight;
    }
    return std::clamp(result, 0.0, maximum);
}

int blend(int from, int to, double weight) {
    return int(std::lround(from + (to - from) * std::clamp(weight, 0.0, 1.0)));
}
}  // namespace

double treeFactor(const Catalog& catalog, const vegetation::Weights& weights) {
    return factor(catalog.treeEffects, weights, false, 4.0);
}

double floraFactor(const Catalog& catalog, const vegetation::Weights& weights,
                   bool woody) {
    return factor(catalog.floraEffects, weights, woody, 4.0);
}

double coverFactor(const Catalog& catalog, const vegetation::Weights& weights) {
    return factor(catalog.coverEffects, weights, false, 2.0);
}

int applyQuality(const Catalog& catalog, int quality,
                 const vegetation::Weights& weights, double x, double z,
                 uint32_t seed) {
    int q = std::clamp(quality, 0, 100);
    for (const auto& effect : catalog.qualityEffects) {
        const double weight = weights.channels[effect.channel];
        if (!(weight > 0)) continue;
        switch (effect.kind) {
            case QualityKind::Floor: {
                const int target = std::max(
                    q, effect.floor + int(std::lround(q * effect.fraction)));
                q = blend(q, std::min(effect.ceiling, target), weight);
                break;
            }
            case QualityKind::Cap:
                q = blend(q, std::min(q, effect.cap), weight);
                break;
            case QualityKind::Sparse: {
                const double draw = SoilGenerator::unit(int64_t(std::floor(x)),
                                                        int64_t(std::floor(z)),
                                                        seed ^ effect.salt);
                const int target =
                    draw > effect.survivorGt
                        ? std::max(effect.minimum, q / effect.divisor)
                        : 0;
                q = blend(q, target, weight);
                break;
            }
        }
    }
    return std::clamp(q, 0, 100);
}

bool patchActive(const PatchEffect& patch, const vegetation::Weights& weights,
                 double x, double z, uint32_t seed, int periodX, int periodZ,
                 bool sphere) {
    const float weight = weights.channels[patch.channel];
    if (weight <= patch.minWeight) return false;
    const double broad = SoilGenerator::columnField(x, z, patch.broadScale,
                                                    seed ^ patch.broadSalt,
                                                    periodX, periodZ, sphere);
    const double detail =
        SoilGenerator::unit(int64_t(std::floor(x)), int64_t(std::floor(z)),
                            seed ^ patch.detailSalt);
    const double draw = broad * patch.broadWeight + detail * patch.detailWeight;
    const float strength = std::clamp(
        (weight - patch.minWeight) / (1.f - patch.minWeight), 0.f, 1.f);
    const double threshold =
        patch.thresholdBase - patch.thresholdSpan * double(strength);
    return draw > threshold;
}

bool patchBumpActive(const PatchEffect& patch,
                     const vegetation::Weights& weights, double x, double z,
                     uint32_t seed, int periodX, int periodZ) {
    if (!patch.bump) return false;
    if (!patchActive(patch, weights, x, z, seed, periodX, periodZ, false))
        return false;
    return SoilGenerator::field(x, z, patch.bumpScale, seed ^ patch.bumpSalt,
                                periodX, periodZ) > patch.bumpGt;
}
}  // namespace features
