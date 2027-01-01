#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>

#include "render/render_target.hpp"
#include "render/renderer_api.hpp"
#include "world/hydrology/precipitation.hpp"
#include "world/weather/weather_presentation.hpp"

namespace snow {
class SnowSettlement;
class SnowTerrain;
}  // namespace snow

// Dated regional curtains and exposed, world-space near particles share the
// weather field and depth-test against the world.
class WeatherRenderer {
   public:
    // Particle counts at full visual density. Actual counts scale with
    // weather.visualDensity and split between rain and snow.
    static constexpr uint32_t MaxRainParticles = 1800;
    static constexpr uint32_t MaxSnowParticles = 1200;
    static constexpr uint32_t InstanceStride = 32;  // two vec4 per particle

    explicit WeatherRenderer(IRenderer& renderer);
    ~WeatherRenderer();
    WeatherRenderer(const WeatherRenderer&) = delete;
    WeatherRenderer& operator=(const WeatherRenderer&) = delete;

    struct Frame {
        double modelDays, visualDays;
        double windTravelX, windTravelZ;
        float distance, aspect;
        int force = 0;
        std::optional<weather_presentation::Fixture> fixture;
        bool drawPrecipitation = true;
        int64_t firstCurrentWeatherInterval = 0;
    };

    void render(RenderTarget& target, Camera& camera, const World& world,
                const world_weather::Sample& localWeather, const Frame& frame,
                const snow::SnowTerrain& terrain,
                const snow::SnowSettlement& snow);

    Camera::WeatherMap surfaceMap(const Camera& camera) const {
        auto map = camera.weatherMap;
        map.texture = surfaceTexture;
        if (!bgfx::isValid(surfaceTexture)) map.limits[2] = 0;
        return map;
    }

    uint32_t particleCount() const { return drawn; }
    uint32_t regionCount() const { return farDrawn ? wetRegions : 0; }
    unsigned summaryRebuilds() const { return field.rebuilds(); }

   private:
    void updateWeatherMap(Camera& camera, const World& world,
                          const Frame& frame);
    void uploadWetness();
    void renderDistant(RenderTarget& target, const Camera& camera,
                       const Frame& frame);
    Vec2 particleDensity(const Camera& camera, float x, float z) const;

    MeshHandle quad;
    ShaderProperty right;
    ShaderProperty up;
    ShaderProperty sun;
    ShaderProperty skyWeather;
    ShaderProperty curtainFade;
    ShaderProperty curtainTime;
    ShaderProperty gridTexture;
    ShaderProperty gridProjection;
    ShaderProperty gridLimits;
    ShaderProperty gridAnchor;
    ShaderProperty gridPhase;
    bgfx::TextureHandle weatherTexture = BGFX_INVALID_HANDLE;
    bgfx::InstanceDataBuffer instances{};
    bgfx::InstanceDataBuffer farInstances{};
    std::string shader = "weather_particles";
    std::string curtainShader = "weather_curtains";
    weather_presentation::CloudWindow cloudWindow;
    bgfx::TextureHandle cloudTexture = BGFX_INVALID_HANDLE;
    weather_presentation::Field field;
    using WeatherPixel = std::array<uint8_t, 4>;
    std::array<WeatherPixel, weather_presentation::Field::Capacity> pixels{};
    // The surface map shares the precipitation window and sampler layout.
    // Only its rain channel is instantaneous. R and B retain film and pools.
    bgfx::TextureHandle surfaceTexture = BGFX_INVALID_HANDLE;
    std::array<WeatherPixel, weather_presentation::Field::Capacity>
        surfacePixels{};
    struct SurfaceRegion {
        size_t region = 0;
        weather_presentation::SurfaceWetness water;
        float daylight = 0;
        bool fullHistory = false;
    };
    std::array<SurfaceRegion, weather_presentation::Field::Capacity> surfaces{};
    double wetnessTime = 0;
    uint32_t wetRegions = 0;
    bool uploaded = false;
    uint32_t drawn = 0;
    uint32_t farDrawn = 0;
    // The dated weather map only changes when its interval bucket, camera
    // region or view range changes. Rebuilding the whole texel field every
    // frame used to dominate the weather draw.
    int mapX0 = 0, mapZ0 = 0;
    float mapRange = -1.f;
    int64_t mapInterval = INT64_MIN;
    int mapForce = 0;
    bool mapFixture = false;
    int64_t mapFirstInterval = 0;
    // Column surfaces are stable between frames. One fall trace per half
    // metre column is reused for all drops that share it.
    std::unordered_map<uint64_t, std::optional<precipitation::Surface>>
        surfaceCache;
    uint32_t surfaceCacheAge = 0;
};
