#include "world/generation/soil_quality.hpp"

#include <algorithm>
#include <cmath>

#include "world/generation/soil_generator.hpp"
#include "world/save/world_meta.hpp"

namespace soil_quality {
namespace {
// Two periodic value-noise scales and a mirror-image tail cutoff. The
// weights sum to one, so the blended field keeps its 0..1 domain. A tail
// distance of 0.30 puts about 2.5% of columns at each endpoint against the
// shipped multi-seed histogram while the remaining ~95% lie between them.
constexpr int BroadScale = 43;
constexpr int FineScale = 109;
constexpr double BroadWeight = .62;
constexpr double FineWeight = 1 - BroadWeight;
constexpr double TailDistance = .30;
// Quality-specific salts, independent of soil type, cover species, Y and the
// current block.
constexpr uint32_t BroadSalt = 0x9d3b1c47u;
constexpr uint32_t FineSalt = 0x6f2a15d3u;

double smooth(double value) {
    value = std::clamp(value, 0.0, 1.0);
    return value * value * (3 - 2 * value);
}
}  // namespace

int baseline(uint64_t worldSeed, int generatorVersion, int64_t x, int64_t z,
             int periodX, int periodZ, bool sphere) {
    if (generatorVersion < WorldMeta::SoilQualityVersion) return 50;
    const uint32_t seed =
        uint32_t(worldSeed) ^ uint32_t(worldSeed >> 32) ^ 0x51ed270bu;
    const double broad = SoilGenerator::columnField(
        x, z, BroadScale, seed ^ BroadSalt, periodX, periodZ, sphere);
    const double fine = SoilGenerator::columnField(
        x, z, FineScale, seed ^ FineSalt, periodX, periodZ, sphere);
    const double value =
        .5 + BroadWeight * (broad - .5) + FineWeight * (fine - .5);
    return percentFromValue(value);
}

int percentFromValue(double value) {
    // Mirror the distance from the midpoint so paired inputs on opposite
    // sides map to q and 100 - q, including rounding ties. The tails are
    // equal by construction.
    const double distance = std::abs(value - .5);
    const double half =
        distance >= TailDistance
            ? 50.0
            : std::lround(50.0 * smooth(distance / TailDistance));
    const int q = value < .5 ? 50 - int(half) : 50 + int(half);
    return std::clamp(q, 0, 100);
}

int coverDensity(int quality) {
    const int q = std::clamp(quality, 0, 100);
    return int(std::lround(15.0 * std::min(q, 50) / 50.0));
}

double growthRate(int quality) {
    const int q = std::clamp(quality, 0, 100);
    if (q <= 50) return 1.0;
    return 1.0 + .5 * double(q - 50) / 50.0;
}

}  // namespace soil_quality
