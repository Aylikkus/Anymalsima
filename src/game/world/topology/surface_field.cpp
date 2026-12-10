#include "world/topology/surface_field.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "generation/noise_3d.hpp"
#include "world/consts.hpp"
#include "world/generation/height_profile.hpp"
#include "world/generation/soil_generator.hpp"

namespace {

constexpr double Pi = 3.14159265358979323846;
constexpr double TwoPi = 2.0 * Pi;

// Latitude heat: 1 on the equator, 0 at either pole. The exponent keeps the
// equatorial band broad and the polar fall-off smooth.
double latitudeHeat(double y) {
    const double latitude = std::asin(std::clamp(std::abs(y), 0.0, 1.0));
    return std::pow(std::clamp(1.0 - latitude / (Pi / 2), 0.0, 1.0), 1.15);
}
}  // namespace

SurfaceField::SurfaceField(const SurfaceTopology& topology, uint32_t seed,
                           uint32_t heightSeed, uint32_t humiditySeed,
                           uint32_t temperatureSeed, uint32_t featureSeed,
                           float minTemperatureC, float maxTemperatureC)
    : topology_(topology),
      seed_(seed),
      heightSeed_(heightSeed),
      humiditySeed_(humiditySeed),
      temperatureSeed_(temperatureSeed),
      featureSeed_(featureSeed),
      minTemperatureC_(minTemperatureC),
      maxTemperatureC_(maxTemperatureC) {
    const WorldWrap& wrap = topology_.wrap();
    periodX_ = wrap.tiles > 0 ? wrap.tiles : 0;
    if (topology_.isSphere())
        periodZ_ = wrap.depth > 0 ? wrap.depth : 0;
    else
        periodZ_ = wrap.wrapsZ() && wrap.depth > 0 ? wrap.depth : 0;
}

SurfaceField SurfaceField::fromWorld(const World& world) {
    return SurfaceField(world.topology(), uint32_t(world.genSettings.seed),
                        uint32_t(world.genSettings.height_seed),
                        uint32_t(world.genSettings.humidity_seed),
                        uint32_t(world.genSettings.temperature_seed),
                        uint32_t(world.genSettings.feature_seed),
                        world.min_temp_c, world.max_temp_c);
}

sphere_octahedral::SphereDirection SurfaceField::directionAt(double x,
                                                             double z) const {
    if (!topology_.isSphere() || topology_.tilesX() <= 0) return {};
    return topology_.directionAt(x, z);
}

double SurfaceField::signedLatitudeAt(double x, double z) const {
    if (!topology_.isSphere()) return 0;
    return directionAt(x, z).y;
}

double SurfaceField::value(double x, double z, int scaleTiles,
                           uint32_t seed) const {
    if (isSphere()) {
        const int n = atlasTiles();
        if (n <= 0 || scaleTiles <= 0) return 0.5;
        const double frequency = double(n) / (TwoPi * double(scaleTiles));
        return sphereValue(directionAt(x, z), frequency, seed);
    }
    return SoilGenerator::field(x, z, scaleTiles, seed, periodX_, periodZ_);
}

double SurfaceField::sphereValue(
    const sphere_octahedral::SphereDirection& direction, double frequency,
    uint32_t seed) const {
    const generation::Noise3D noise(seed);
    return noise.fbm(Vec3d{direction.x, direction.y, direction.z}, frequency,
                     5);
}

double SurfaceField::unit(int64_t x, int64_t z, uint32_t seed) const {
    if (isSphere()) {
        const TileImage image = topology_.canonicalTile(x, z);
        return SoilGenerator::unit(image.canonical.x, image.canonical.z, seed);
    }
    return SoilGenerator::unit(x, z, seed);
}

double SurfaceField::elevation(
    const sphere_octahedral::SphereDirection& direction) const {
    const Vec3d point{direction.x, direction.y, direction.z};
    const generation::Noise3D noise(heightSeed_);
    const double continents = noise.fbm(point, 2.3, 5);
    const double uplands = noise.fbm(point, 9.1, 4);
    const double detail = noise.fbm(point, 29.3, 3);
    // A small land bias keeps continents large enough for inland drainage
    // basins; without it a small atlas is almost all coast and never grows a
    // reach. Sea level stays HeightProfile::SeaHeight.
    return std::clamp(.56 + (continents - .5) * 1.25 + (uplands - .5) * .50 +
                          (detail - .5) * .13,
                      0.0, 1.0);
}

double SurfaceField::elevationAt(double x, double z) const {
    if (!isSphere()) return 0.5;
    return elevation(directionAt(x, z));
}

double SurfaceField::temperatureNorm(
    const sphere_octahedral::SphereDirection& direction) const {
    const Vec3d point{direction.x, direction.y, direction.z};
    const generation::Noise3D noise(temperatureSeed_);
    const double heat = latitudeHeat(direction.y);
    const double altitude = std::max(0.0, elevation(direction) - .55);
    const double variation = noise.fbm(point, 3.4, 4);
    return std::clamp(heat - altitude * .65 + (variation - .5) * .20, 0.0, 1.0);
}

double SurfaceField::temperatureC(
    const sphere_octahedral::SphereDirection& direction) const {
    return minTemperatureC_ +
           (maxTemperatureC_ - minTemperatureC_) * temperatureNorm(direction);
}

double SurfaceField::humidity(
    const sphere_octahedral::SphereDirection& direction) const {
    const Vec3d point{direction.x, direction.y, direction.z};
    const generation::Noise3D noise(humiditySeed_);
    const double rain = noise.fbm(point, 4.1, 4);
    const double heat = latitudeHeat(direction.y);
    return std::clamp(.52 + (rain - .5) * 2.1 + (heat - .5) * .16, 0.0, 1.0);
}

double SurfaceField::surfaceY(
    const sphere_octahedral::SphereDirection& direction) const {
    const double elevationValue = elevation(direction);
    const int n = std::max(atlasTiles(), 1);
    const double frequency = double(n) / (TwoPi * 16.0);
    const double detail =
        sphereValue(direction, frequency, heightSeed_ ^ 0x43a1u) - .5;
    const double amplitude = elevationValue < .5 ? 2.5 : 8.0;
    const double y = double(HeightProfile::heightToY(float(elevationValue))) +
                     detail * amplitude;
    return std::clamp(y, 1.0, double(WORLD_HEIGHT_Y - 2));
}

double SurfaceField::surfaceYAt(double x, double z) const {
    if (!isSphere()) return double(SEA_LEVEL_Y);
    return surfaceY(directionAt(x, z));
}

double SurfaceField::radialOffsetAt(double x, double z) const {
    if (!isSphere()) return 0;
    return surfaceYAt(x, z) - double(SEA_LEVEL_Y);
}
