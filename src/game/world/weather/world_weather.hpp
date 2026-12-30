#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

#include "generation/noise_3d.hpp"
#include "world/climate/world_climate.hpp"
#include "world/generation/features/ice_profile.hpp"
#include "world/generation/region.hpp"
#include "world/sky/day_night.hpp"
#include "world/topology/surface_topology.hpp"
#include "world/world.hpp"
#include "world/world_wrap.hpp"

// Regional weather for presentation and later exposure
// (docs/handoff/weather.md, step 09). The field is deterministic from the world
// seed, the model version, the world position and world time. Storm systems
// drift over the map and wrap in X. Wind and temperature use the original
// continuous wave fields blended across region centres.
//
// Precipitation rate is a physical rain-equivalent rate in millimetres per
// hour. Visual particle density is a separate 0..1 presentation value; snow is
// more visible per millimetre than rain, and dry cloud never creates particles.
namespace world_weather {

inline constexpr int LegacyModelVersion = 1;
inline constexpr int ModelVersion = 2;
inline constexpr float FreezingPointC = 0.0f;
// Total width of the reproducible rain/snow transition around freezing.
inline constexpr float FreezingBandC = 1.0f;
inline constexpr float MaxPrecipitationRate = 16.0f;  // mm/h
inline constexpr float DryPrecipitationRate = 0.15f;  // mm/h
inline constexpr float ClearCloudCover = 0.35f;
inline constexpr float MaxTemperatureOffsetC = 8.0f;
// Guaranteed light drift through the seeded direction field.
inline constexpr float MaxWindSpeed = 14.0f;
inline constexpr float MinWindSpeed = 0.7f;

enum class Condition : uint8_t { Clear, Cloudy, Rain, Snow };

inline const char* conditionName(Condition condition) {
    switch (condition) {
        case Condition::Clear:
            return "Clear";
        case Condition::Cloudy:
            return "Cloudy";
        case Condition::Rain:
            return "Rain";
        case Condition::Snow:
            return "Snow";
    }
    return "Clear";
}

struct Sample {
    // Regional weather. The temperature offset is added to the climate
    // baseline to produce the local outdoor temperature.
    float cloudCover = 0;
    float precipitationRate = 0;  // physical rain equivalent, mm/h
    float visualDensity = 0;      // presentation only, 0..1
    float temperatureOffsetC = 0;
    // Climate baseline from world_climate::at and the resulting outdoor °C.
    float baselineC = world_climate::FallbackMeanC;
    float temperatureC = world_climate::FallbackMeanC;
    // Surface wind in m/s: components and magnitude. Presentation uses the
    // direction for cloud drift and both for near particles.
    float windX = 0;
    float windZ = 0;
    float windSpeed = 0;
    // 1 = snow, 0 = rain; halfway through the freezing band.
    float snowFraction = 0;
    Condition condition = Condition::Clear;
    // Local CPU daylight from the shared sun/surface dot. A sphere pass uses
    // the surface direction; a torus uses its local major-angle sky. Weather
    // presentation uses this instead of a chart-global sun.
    float daylight = 0;
};

namespace detail {

inline uint64_t mix64(uint64_t value) {
    uint64_t z = value + 0x9e3779b97f4a7c15ull;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

inline double phaseOf(uint64_t bits) {
    // 53 significant bits keep the phase uniform without losing precision.
    return double(bits >> 11) / 9007199254740992.0;
}

// One unit-rank field in [0, 1]. Every component wraps in X over periodX.
inline float fieldRank(uint64_t seed, int field, double x, double z,
                       double worldDays, double periodX, double periodZ = 0) {
    constexpr double tau = 6.28318530717958647692;
    constexpr float amplitude[] = {.55f, .30f, .15f};
    periodX = std::max(1.0, periodX);
    double sum = 0;
    for (int i = 0; i < 3; ++i) {
        uint64_t bits =
            mix64(seed ^ (uint64_t(field) << 56 | uint64_t(i) << 48) ^
                  uint64_t(LegacyModelVersion) * 0x9e3779b97f4a7c15ull);
        // 20 to 119 cycles per world width: roughly 4 to 26 regions per wave
        // at the original 512-region reference width.
        const double kx = tau * double(20 + bits % 100) / periodX;
        bits >>= 8;
        const double kz = periodZ > 0 ? tau * double(20 + bits % 100) / periodZ
                                      : tau / (420.0 + double(bits % 2600));
        bits >>= 16;
        const double days = .55 + double(bits % 260) / 100.0;
        bits >>= 8;
        const double phase = tau * phaseOf(bits);
        sum += double(amplitude[i]) *
               std::sin(kx * x + kz * z + tau * worldDays / days + phase);
    }
    return float(.5 + .5 * sum);
}

inline float smooth(float value) {
    value = std::clamp(value, 0.f, 1.f);
    return value * value * (3.f - 2.f * value);
}

inline float cloudCoverFrom(float rank) { return smooth((rank - .18f) / .70f); }

inline float wetnessFrom(float rank) { return smooth((rank - .30f) / .60f); }

inline float stormNoise(uint64_t seed, double x, double z, double periodX,
                        double periodZ, double spacing) {
    const auto columnsX = std::max<int64_t>(2, std::llround(periodX / spacing));
    x = WorldWrap::modf(x, periodX) / periodX * columnsX;
    const auto columnsZ =
        periodZ > 0 ? std::max<int64_t>(2, std::llround(periodZ / spacing)) : 0;
    if (columnsZ > 0)
        z = WorldWrap::modf(z, periodZ) / periodZ * columnsZ;
    else
        z /= spacing;
    const int64_t left = int64_t(std::floor(x)), north = int64_t(std::floor(z));
    const float u = smooth(float(x - left)), v = smooth(float(z - north));
    const auto rank = [&](int64_t dx, int64_t dz) {
        const auto col = WorldWrap::mod(left + dx, columnsX);
        const auto row =
            columnsZ > 0 ? WorldWrap::mod(north + dz, columnsZ) : north + dz;
        return float(phaseOf(mix64(seed ^ mix64(uint64_t(col)) ^
                                   (uint64_t(row) * 0x94d049bb133111ebull))));
    };
    return std::lerp(std::lerp(rank(0, 0), rank(1, 0), u),
                     std::lerp(rank(0, 1), rank(1, 1), u), v);
}

inline float stormRank(uint64_t seed, double x, double z, double days,
                       double periodX, double periodZ) {
    constexpr double tau = 6.28318530717958647692;
    const double heading = tau * phaseOf(mix64(seed ^ 0x1edf72fb));
    x -= days * 810. * std::cos(heading);
    z -= days * 810. * std::sin(heading);
    return .84f * stormNoise(seed ^ 0x7cf814fb, x, z, periodX, periodZ, 3600.) +
           .16f * stormNoise(seed ^ 0x35bf24c1, x, z, periodX, periodZ, 1450.);
}

// --- Sphere fields -------------------------------------------------------
// A sphere world samples the same weather components from the shared unit
// direction instead of a periodic X/Z lattice. Value noise on the unit sphere
// is continuous over every outer edge and both poles, so no axis wrap or
// hemisphere blend is involved. Storm systems advect along a seeded
// great circle, which keeps their drift seamless as they cross a seam.

inline sphere_octahedral::SphereDirection unitDirection(double x, double y,
                                                        double z) {
    const double length = std::sqrt(x * x + y * y + z * z);
    if (!(length > 0)) return {0, 1, 0};
    return {x / length, y / length, z / length};
}

inline sphere_octahedral::SphereDirection seededAxis(uint64_t seed) {
    const double a = 2.0 * phaseOf(mix64(seed ^ 0xa0761d6478bd642full)) - 1.0;
    const double b = 2.0 * phaseOf(mix64(seed ^ 0xe7037ed1a0b428dbull)) - 1.0;
    const double c = 2.0 * phaseOf(mix64(seed ^ 0x8ebc6af09c88c6e3ull)) - 1.0;
    return unitDirection(a + .17, b + .31, c + .53);
}

inline sphere_octahedral::SphereDirection rotateAboutAxis(
    const sphere_octahedral::SphereDirection& direction,
    const sphere_octahedral::SphereDirection& axis, double angle) {
    const double c = std::cos(angle), s = std::sin(angle);
    const double dot =
        direction.x * axis.x + direction.y * axis.y + direction.z * axis.z;
    const double crossX = axis.y * direction.z - axis.z * direction.y;
    const double crossY = axis.z * direction.x - axis.x * direction.z;
    const double crossZ = axis.x * direction.y - axis.y * direction.x;
    return unitDirection(direction.x * c + crossX * s + axis.x * dot * (1 - c),
                         direction.y * c + crossY * s + axis.y * dot * (1 - c),
                         direction.z * c + crossZ * s + axis.z * dot * (1 - c));
}

// One smooth scalar weather field on the sphere. `field` selects an
// independent noise seed and frequency; time shifts the lattice so a
// sample evolves without any seam. The result is in [0,1].
inline float sphereRank(uint64_t seed, int field,
                        const sphere_octahedral::SphereDirection& direction,
                        double worldDays) {
    generation::Noise3D noise(
        uint32_t(seed ^ (uint64_t(field + 1) * 0x9e3779b97f4a7c15ull)));
    const double frequency = 1.6 + .55 * double(field + 1);
    const double drift = worldDays * (.018 + .006 * double(field + 1));
    const Vec3d point{direction.x + drift + double(field) * 13.7,
                      direction.y - drift * .5 + double(field) * 9.1,
                      direction.z + drift * .8 + double(field) * 6.3};
    return float(noise.fbm(point, frequency, 4));
}

inline float sphereStormRank(
    uint64_t seed, const sphere_octahedral::SphereDirection& direction,
    double worldDays) {
    const auto axis = seededAxis(seed ^ 0x1edf72fb);
    const double angularSpeed = .009 + .010 * phaseOf(mix64(seed ^ 0x7cf814fb));
    const auto moved =
        rotateAboutAxis(direction, axis, worldDays * angularSpeed);
    generation::Noise3D broad(uint32_t(seed ^ 0x7cf814fb));
    generation::Noise3D fine(uint32_t(seed ^ 0x35bf24c1));
    const Vec3d point{moved.x, moved.y, moved.z};
    return .84f * float(broad.fbm(point, 3.2, 4)) +
           .16f * float(fine.fbm(point, 10.5, 4));
}

// A unit tangent vector at a sphere direction. `angle` rotates in the local
// tangent plane; the pole uses +X as the deterministic fallback east.
inline sphere_octahedral::SphereDirection sphereWindTangent(
    const sphere_octahedral::SphereDirection& direction, double angle) {
    sphere_octahedral::SphereDirection east =
        unitDirection(direction.z, 0, -direction.x);
    if (std::abs(east.x) + std::abs(east.z) < 1e-9)
        east = unitDirection(1, 0, 0);
    const auto north =
        unitDirection(direction.y * east.z - direction.z * east.y,
                      direction.z * east.x - direction.x * east.z,
                      direction.x * east.y - direction.y * east.x);
    const double c = std::cos(angle), s = std::sin(angle);
    return unitDirection(east.x * c + north.x * s, east.y * c + north.y * s,
                         east.z * c + north.z * s);
}

}  // namespace detail

inline float snowFractionAt(float temperatureC) {
    const float half = FreezingBandC * .5f;
    return detail::smooth((FreezingPointC + half - temperatureC) /
                          FreezingBandC);
}

inline float visualDensityFor(float rate, Condition condition) {
    if (rate < DryPrecipitationRate) return 0.f;
    // Snowflakes are visible at lower water-equivalent rates than rain.
    const float scale =
        condition == Condition::Snow ? 9.f : MaxPrecipitationRate;
    return std::pow(std::clamp(rate / scale, 0.f, 1.f), .65f);
}

// Fills derived fields from the raw weather values. Tests feed it directly to
// exercise the condition thresholds without depending on a particular sample.
inline Sample derive(Sample sample) {
    sample.cloudCover = std::clamp(sample.cloudCover, 0.f, 1.f);
    sample.precipitationRate =
        std::clamp(sample.precipitationRate, 0.f, MaxPrecipitationRate);
    sample.temperatureOffsetC =
        std::clamp(sample.temperatureOffsetC, -MaxTemperatureOffsetC,
                   MaxTemperatureOffsetC);
    sample.temperatureC = sample.baselineC + sample.temperatureOffsetC;
    sample.snowFraction = snowFractionAt(sample.temperatureC);
    if (sample.precipitationRate < DryPrecipitationRate) {
        sample.precipitationRate = 0;
        sample.visualDensity = 0;
        sample.condition = sample.cloudCover < ClearCloudCover
                               ? Condition::Clear
                               : Condition::Cloudy;
    } else {
        sample.condition =
            sample.snowFraction >= .5f ? Condition::Snow : Condition::Rain;
        sample.visualDensity =
            visualDensityFor(sample.precipitationRate, sample.condition);
    }
    return sample;
}

// Regional weather at a world tile. X wraps and Z clamps through the climate
// sampler. A world without a map still samples the seeded field directly and
// keeps the mild climate fallback.
inline Sample at(const World& world, double x, double z, double worldDays,
                 std::optional<double> localY = std::nullopt,
                 int model = ModelVersion) {
    const auto climate =
        world_climate::at(world, x, z, worldDays, localY, false);
    Sample sample;
    sample.baselineC = climate.temperatureC;
    if (world.isSphere()) {
        // Spherical weather: every continuous component is sampled from the
        // shared unit direction, so an outer edge, a South corner and both
        // poles are ordinary positions rather than seams.
        const SurfaceTopology topology = world.topology();
        const auto direction = topology.directionAt(x, z);
        const uint64_t seed = world.genSettings.seed;
        const float storm = detail::sphereStormRank(seed, direction, worldDays);
        sample.cloudCover = detail::smooth((storm - .20f) / .46f);
        sample.precipitationRate =
            MaxPrecipitationRate * detail::smooth((storm - .43f) / .39f);
        const float temperatureRank =
            detail::sphereRank(seed, 2, direction, worldDays);
        sample.temperatureOffsetC =
            (2.f * temperatureRank - 1.f) * MaxTemperatureOffsetC;
        const float windRank =
            detail::sphereRank(seed, 3, direction, worldDays);
        const float speedRank =
            detail::sphereRank(seed, 4, direction, worldDays);
        const float windAngle = 6.28318530717958647692f * windRank;
        sample.windSpeed =
            MinWindSpeed + (MaxWindSpeed - MinWindSpeed) *
                               std::pow(std::clamp(speedRank, 0.f, 1.f), 1.4f);
        const auto tangent = detail::sphereWindTangent(direction, windAngle);
        const auto chart = topology.directionToChart(tangent, x, z);
        sample.windX = float(chart.x) * sample.windSpeed;
        sample.windZ = float(chart.z) * sample.windSpeed;
        sample = derive(sample);
        const float polarWeight = features::polarWeight(world, x, z);
        if (polarWeight > 0) {
            sample.temperatureC = features::polarCap(world).temperature(
                sample.temperatureC, world.min_temp_c, polarWeight);
            sample.snowFraction = snowFractionAt(sample.temperatureC);
            if (sample.precipitationRate >= DryPrecipitationRate)
                sample.condition = sample.snowFraction >= .5f ? Condition::Snow
                                                              : Condition::Rain;
        }
        const SkyState sky = skyAtTime(worldDays, seed, world.shape);
        sample.daylight =
            daylightFactor(sky, direction.x, direction.y, direction.z);
        return sample;
    }
    const WorldWrap wrap = world.wrap();
    const double periodX = world.width > 0
                               ? double(world.width) * WorldWrap::RegionSize
                               : 512.0 * WorldWrap::RegionSize;
    const double periodZ =
        world.height > 0 ? double(world.height) * WorldWrap::RegionSize : 0;
    float ranks[5] = {};
    const bool legacy = model == LegacyModelVersion;
    const int firstField = legacy ? 0 : 2;
    if (world.regions.empty() || world.width <= 0 || world.height <= 0) {
        for (int field = firstField; field < 5; ++field)
            ranks[field] = detail::fieldRank(world.genSettings.seed, field, x,
                                             z, worldDays, periodX, periodZ);
    } else {
        constexpr double size = WorldWrap::RegionSize;
        const double fx = x / size - .5, fz = z / size - .5;
        const auto gx = int64_t(std::floor(fx)), gz = int64_t(std::floor(fz));
        const double tx = fx - double(gx), tz = fz - double(gz);
        for (int dz = 0; dz < 2; ++dz)
            for (int dx = 0; dx < 2; ++dx) {
                const auto rx = wrap.wrapRegion(gx + dx);
                const auto rz =
                    wrap.wrapsZ()
                        ? wrap.wrapRegionZ(gz + dz)
                        : std::clamp<int64_t>(gz + dz, 0, world.height - 1);
                const double w = (dx ? tx : 1 - tx) * (dz ? tz : 1 - tz);
                const double cx = (double(rx) + .5) * size;
                const double cz = (double(rz) + .5) * size;
                for (int field = firstField; field < 5; ++field)
                    ranks[field] += float(
                        w * detail::fieldRank(world.genSettings.seed, field, cx,
                                              cz, worldDays, periodX,
                                              wrap.wrapsZ() ? periodZ : 0));
            }
    }
    if (legacy) {
        sample.cloudCover = detail::cloudCoverFrom(ranks[0]);
        const float wetness = detail::wetnessFrom(ranks[1]);
        const float rainGate = detail::smooth((ranks[0] - .32f) / .34f);
        sample.precipitationRate = MaxPrecipitationRate *
                                   std::pow(sample.cloudCover, 1.7f) * wetness *
                                   wetness * rainGate;
    } else {
        const double stormZ =
            world.height > 0
                ? (wrap.wrapsZ()
                       ? WorldWrap::modf(
                             z, double(world.height * WorldWrap::RegionSize))
                       : std::clamp(
                             z, 0.,
                             double(world.height * WorldWrap::RegionSize)))
                : z;
        const float storm =
            detail::stormRank(world.genSettings.seed, x, stormZ, worldDays,
                              periodX, wrap.wrapsZ() ? periodZ : 0);
        // A single broad system controls rain and its overlying cloud deck.
        // The dry skirt of the system has clouds before there is rainfall.
        sample.cloudCover = detail::smooth((storm - .20f) / .46f);
        sample.precipitationRate =
            MaxPrecipitationRate * detail::smooth((storm - .43f) / .39f);
    }
    sample.temperatureOffsetC = (2.f * ranks[2] - 1.f) * MaxTemperatureOffsetC;
    constexpr float tau = 6.28318530717958647692f;
    const float windAngle = tau * ranks[3];
    sample.windSpeed =
        MinWindSpeed + (MaxWindSpeed - MinWindSpeed) *
                           std::pow(std::clamp(ranks[4], 0.f, 1.f), 1.4f);
    sample.windX = std::cos(windAngle) * sample.windSpeed;
    sample.windZ = std::sin(windAngle) * sample.windSpeed;
    sample = derive(sample);
    // The Ice Grave cools the final outdoor temperature, after the seasonal,
    // daily and weather offsets, toward the configured world minimum.
    const float polarWeight = features::polarWeight(world, x, z);
    if (polarWeight > 0) {
        sample.temperatureC = features::polarCap(world).temperature(
            sample.temperatureC, world.min_temp_c, polarWeight);
        sample.snowFraction = snowFractionAt(sample.temperatureC);
        if (sample.precipitationRate >= DryPrecipitationRate)
            sample.condition =
                sample.snowFraction >= .5f ? Condition::Snow : Condition::Rain;
    }
    const double localDays =
        world_time::localDays(world.topology(), worldDays, x, z);
    const SkyState sky =
        skyAtTime(localDays, world.genSettings.seed, world.shape);
    sample.daylight = daylightFactor(sky, 0, 1, 0);
    return sample;
}

}  // namespace world_weather
