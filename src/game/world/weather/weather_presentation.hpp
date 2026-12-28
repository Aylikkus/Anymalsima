#pragma once

#include <array>
#include <optional>

#include "world/weather/weather_history.hpp"

namespace weather_presentation {

inline constexpr int RegionSize = WorldWrap::RegionSize;
inline constexpr float NearFadeStart = 18.f;
inline constexpr float NearRadius = 26.f;
inline constexpr float RegionFeather = 8.f;
inline constexpr int MaxRangeRegions = 16;
// Fade the tops of distant precipitation inside the cloud bank.
inline constexpr float CloudBase =
    1376.f;  // WEATHER_CLOUD_BASE in weather_map.sh
inline constexpr float CurtainOverlap = 125.f;

// Integrated displacement in the current camera chart. Both horizontal
// axes reverse when the camera rebases through a sphere fold.
struct CloudDrift {
    std::array<double, 2> offset{};

    void advance(double windX, double windZ, double hours) {
        offset[0] += windX * hours * .20;
        offset[1] += windZ * hours * .20;
    }

    void turn180() {
        offset[0] = -offset[0];
        offset[1] = -offset[1];
    }

    static std::array<float, 4> sphereOrigin(
        const SurfaceTopology& topology, const Vec3d& eye,
        const std::array<double, 2>& drift) {
        if (!topology.isSphere() || topology.tilesX() <= 0) return {};
        return {float(eye.x - 6.0 * drift[0]), float(eye.z - 6.0 * drift[1]),
                float(topology.tilesX()), 1.f};
    }
};

inline int regionAt(double tile) { return int(std::floor(tile / RegionSize)); }

inline float nearWeight(float distance) {
    return 1.f - world_weather::detail::smooth((distance - NearFadeStart) /
                                               (NearRadius - NearFadeStart));
}

inline float regionWeight(double x, double z, int rx, int rz) {
    const double u = x - double(rx) * RegionSize;
    const double v = z - double(rz) * RegionSize;
    return world_weather::detail::smooth(
        float(std::min({u, v, RegionSize - u, RegionSize - v})) /
        RegionFeather);
}

// Cloud rays reach 9.4 km even on Low. Sample the broad weather systems
// on a coarser lattice than the rain particles. Whole periods and nodes
// on the atlas edges keep the same grid through wraps and sphere turns.
class CloudWindow {
   public:
    static constexpr int Side = 53;
    using Pixel = std::array<uint8_t, 4>;
    using Pixels = std::array<Pixel, Side * Side>;

    bool update(const World& world, const Vec3d& eye, double days, int force,
                int64_t firstCurrent) {
        const auto spacing = [](int regions) {
            return regions < 3 ? 384.
                               : double(regions * RegionSize) / (regions / 3);
        };
        const double sx = spacing(world.width), sz = spacing(world.height);
        const double x = eye.x / sx, z = eye.z / sz;
        const int left = int(std::floor(x)) - Side / 2;
        const int top = int(std::floor(z)) - Side / 2;
        grid = {float((x - left + .5) / Side), float((z - top + .5) / Side),
                float(1. / (Side * sx)), float(1. / (Side * sz))};
        const double date =
            std::max(0., days * weather_history::IntervalsPerDay - .5);
        const int64_t bin = int64_t(std::floor(date));
        fraction = float(date - bin);
        const bool reuse = force == lastForce && firstCurrent == lastFirst;
        if (reuse && left == x0 && top == z0 && bin == interval) return false;

        Pixels next;
        for (int j = 0; j < Side; ++j)
            for (int i = 0; i < Side; ++i) {
                const int u = left + i - x0, v = top + j - z0;
                auto& pixel = next[j * Side + i];
                const bool overlap =
                    reuse && u >= 0 && u < Side && v >= 0 && v < Side;
                if (overlap && bin == interval) {
                    pixel = pixels[v * Side + u];
                    continue;
                }
                // RG and BA hold cover and precipitation at consecutive
                // half-hour midpoints. Interpolate in the sky shader.
                for (int k = 0; k < 2; ++k) {
                    if (k == 0 && overlap && bin == interval + 1) {
                        pixel[0] = pixels[v * Side + u][2];
                        pixel[1] = pixels[v * Side + u][3];
                        continue;
                    }
                    world_weather::Sample sample;
                    if (force) {
                        weather_history::applyOverride(sample, force, false);
                    } else {
                        sample = world_weather::at(
                            world, (left + i) * sx, (top + j) * sz,
                            (bin + k + .5) / weather_history::IntervalsPerDay,
                            std::nullopt,
                            bin + k < firstCurrent
                                ? world_weather::LegacyModelVersion
                                : world_weather::ModelVersion);
                    }
                    pixel[2 * k] =
                        uint8_t(std::lround(255 * sample.cloudCover));
                    pixel[2 * k + 1] =
                        uint8_t(std::lround(255 * sample.visualDensity));
                }
            }
        pixels = next;
        x0 = left;
        z0 = top;
        lastForce = force;
        lastFirst = firstCurrent;
        interval = bin;
        return true;
    }

    Pixels pixels{};
    std::array<float, 4> grid{};
    float fraction = 0;

   private:
    int x0 = 0, z0 = 0, lastForce = -1;
    int64_t interval = -1, lastFirst = 0;
};

// Clear at the anchor, rain to its west, snow to its south, and cloudy/dry
// between the wet neighbours. All other regions are clear during the fixture.
struct Fixture {
    int x, z;

    int force(WorldWrap wrap, int rx, int rz) const {
        const int west = int(wrap.wrapRegion(x - 1));
        if (rz == z) return rx == west ? 3 : 1;
        if (rz == z + 1 && rx == x) return 4;
        if (rz == z + 1 && rx == west) return 2;
        return 1;
    }

    void apply(world_weather::Sample& weather, WorldWrap wrap, int rx,
               int rz) const {
        const int mode = force(wrap, rx, rz);
        weather_history::applyOverride(weather, mode, false);
        if (mode == 3) {
            weather.precipitationRate = 13.f;
            weather.visualDensity = world_weather::visualDensityFor(
                weather.precipitationRate, weather.condition);
        }
    }
};

struct Summary {
    world_weather::Sample weather;
};

// One world and one pair of dated samples per region. Slots roll with the
// view window, retaining lookups across adjacent regions and the X seam.
class Field {
   public:
    struct Window {
        int x0, x1, z0, z1;  // unwrapped X, exclusive upper bounds
    };

    void begin(const World& world, double eyeX, double eyeZ, double days,
               float distance, int64_t firstCurrentWeatherInterval = 0) {
        rebuildCount = 0;
        const int canonical = int(world.wrap().wrapRegion(regionAt(eyeX)));
        centreX += int(world.wrap().deltaRegion(canonical, centreX));
        centreZ = regionAt(eyeZ);
        radius = std::clamp(int(std::ceil(distance / RegionSize)) + 1, 1,
                            MaxRangeRegions + 1);
        // Step 11 samples are dated at the midpoint of each half hour.
        // Interpolate between those dates so fronts do not jump at the bin.
        const double date =
            std::max(0., days * weather_history::IntervalsPerDay - .5);
        interval = int64_t(std::floor(date));
        fraction = float(date - double(interval));
        firstCurrentInterval = firstCurrentWeatherInterval;
    }

    Window window(const World& world) const {
        if (world.wrap().wrapsZ())
            return {
                std::max(centreX - radius, centreX - world.width / 2),
                std::min(centreX + radius + 1, centreX + (world.width + 1) / 2),
                centreZ - radius, centreZ + radius + 1};
        return {std::max(centreX - radius, centreX - world.width / 2),
                std::min(centreX + radius + 1, centreX + (world.width + 1) / 2),
                std::clamp(centreZ - radius, 0, world.height),
                std::clamp(centreZ + radius + 1, 0, world.height)};
    }

    int imageRegion(const World& world, int rx) const {
        return centreX + int(world.wrap().deltaRegion(rx, centreX));
    }

    std::optional<Summary> at(const World& world, int rx, int rz,
                              std::optional<Fixture> fixture = {},
                              int force = 0) {
        if (world.width <= 0 || world.regions.empty()) return std::nullopt;
        int canonical = 0, canonicalZ = 0;
        if (world.isSphere()) {
            // Joint parity, not independent X/Z period: a region just across
            // a seam is the Rotate180 image of its canonical partner.
            const auto image = world.topology().canonicalRegion(rx, rz);
            canonical = image.canonicalX;
            canonicalZ = image.canonicalZ;
        } else {
            if (world.wrap().wrapsZ())
                rz = int(WorldWrap::mod(rz, world.height));
            else if (rz < 0 || rz >= world.height)
                return std::nullopt;
            rx = imageRegion(world, rx);
            canonical = int(world.wrap().wrapRegion(rx));
            canonicalZ = rz;
        }
        const int canonicalX = canonical;
        auto& entry = cache[size_t(WorldWrap::mod(canonicalZ, Side) * Side +
                                   WorldWrap::mod(rx, Side))];
        const float ground =
            float(world.regions[size_t(canonicalZ) * world.width + canonicalX]
                      .land_height_m);
        const bool newDate = entry.x != canonicalX || entry.z != canonicalZ ||
                             entry.interval != interval;
        if (newDate) {
            constexpr int cells = RegionSize / weather_history::CellSize;
            const auto sample = [&](int64_t bin) {
                return weather_history::sampleCell(
                    world, canonicalX * cells + cells / 2,
                    canonicalZ * cells + cells / 2, bin,
                    bin < firstCurrentInterval
                        ? world_weather::LegacyModelVersion
                        : world_weather::ModelVersion);
            };
            const bool reuse = entry.x == canonicalX && entry.z == canonicalZ &&
                               entry.interval + 1 == interval;
            entry.first = reuse ? entry.next : sample(interval);
            entry.next = sample(interval + 1);
            entry.x = canonicalX;
            entry.z = canonicalZ;
            entry.interval = interval;
            ++rebuildCount;
        }
        if (newDate || fraction != entry.fraction) {
            const auto& a = entry.first;
            const auto& b = entry.next;
            world_weather::Sample weather;
            weather.cloudCover =
                std::lerp(a.cloudCover, b.cloudCover, fraction);
            weather.precipitationRate =
                std::lerp(a.precipitationRate, b.precipitationRate, fraction);
            weather.baselineC = std::lerp(a.baselineC, b.baselineC, fraction) +
                                world_climate::elevationOffsetC(ground, 0);
            weather.temperatureOffsetC =
                std::lerp(a.temperatureOffsetC, b.temperatureOffsetC, fraction);
            weather.windX = std::lerp(a.windX, b.windX, fraction);
            weather.windZ = std::lerp(a.windZ, b.windZ, fraction);
            weather.windSpeed = std::hypot(weather.windX, weather.windZ);
            entry.presentation = world_weather::derive(weather);
            entry.fraction = fraction;
        }
        auto weather = entry.presentation;
        if (fixture)
            fixture->apply(weather, world.wrap(), canonical, rz);
        else
            weather_history::applyOverride(weather, force, false);
        return Summary{weather};
    }

    unsigned rebuilds() const { return rebuildCount; }
    static constexpr int Side = 2 * (MaxRangeRegions + 1) + 1;
    static constexpr size_t Capacity = Side * Side;

   private:
    struct Entry {
        int x = -1, z = -1;
        int64_t interval = -2;
        float fraction = 0;
        world_weather::Sample first, next, presentation;
    };

    std::array<Entry, Capacity> cache{};
    int centreX = 0, centreZ = 0, radius = 1;
    int64_t interval = 0;
    int64_t firstCurrentInterval = 0;
    float fraction = 0;
    unsigned rebuildCount = 0;
};

}  // namespace weather_presentation
