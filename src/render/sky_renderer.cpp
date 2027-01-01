#include "sky_renderer.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>

#include "core/profiling.hpp"
#include "render/render_views.hpp"
#include "render/renderer_api.hpp"
#include "resource_manager.hpp"

namespace {
// Bake a seamless field of rounded lobes once. The sky samples it at
// several scales so marching a ray only needs filtered texture lookups.
template <typename Channel>
bgfx::TextureHandle bakeCloudNoise(bgfx::TextureFormat::Enum format) {
    constexpr int side = 96;
    constexpr int cells = 8;
    constexpr int pitch = side / cells;
    constexpr int count = side * side * side;
    constexpr float peak = std::numeric_limits<Channel>::max();
    auto memory = bgfx::alloc(count * sizeof(Channel));
    auto* data = reinterpret_cast<Channel*>(memory->data);
    std::fill_n(data, count, Channel{});
    std::mt19937 rng(421);
    const auto random = [&] { return float(rng() >> 8) / 16777216.f; };
    for (int i = 0; i < cells * cells * cells; ++i) {
        const float cx = (i % cells + random()) * pitch;
        const float cy = (i / cells % cells + random()) * pitch;
        const float cz = (i / (cells * cells) + random()) * pitch;
        const float radius = (.65f + .35f * random()) * pitch;
        for (int z = int(cz) - pitch; z <= int(cz) + pitch; ++z)
            for (int y = int(cy) - pitch; y <= int(cy) + pitch; ++y)
                for (int x = int(cx) - pitch; x <= int(cx) + pitch; ++x) {
                    const float dx = x - cx, dy = y - cy, dz = z - cz;
                    const float d2 = dx * dx + dy * dy + dz * dz;
                    if (d2 >= radius * radius) continue;
                    const int index =
                        ((z + side) % side * side + (y + side) % side) * side +
                        (x + side) % side;
                    auto& value = data[index];
                    value = std::max(
                        value, Channel(peak * (1 - d2 / (radius * radius))));
                }
    }
    auto texture =
        bgfx::createTexture3D(side, side, side, false, format, 0, memory);
    if (!bgfx::isValid(texture))
        throw std::runtime_error("Could not create cloud noise texture");
    return texture;
}

bgfx::TextureHandle makeCloudNoise() {
    const auto* caps = bgfx::getCaps();
    // Low precision in the filtered density shows up as a grid when the
    // camera is close enough to see individual texels through the mist.
    if (caps->supported & BGFX_CAPS_TEXTURE_3D) {
        if (caps->formats[bgfx::TextureFormat::R16] &
            BGFX_CAPS_FORMAT_TEXTURE_3D)
            return bakeCloudNoise<uint16_t>(bgfx::TextureFormat::R16);
        if (caps->formats[bgfx::TextureFormat::R8] &
            BGFX_CAPS_FORMAT_TEXTURE_3D)
            return bakeCloudNoise<uint8_t>(bgfx::TextureFormat::R8);
    }
    throw std::runtime_error("Clouds require single-channel 3D textures");
}

const std::array<std::string, 2> TextureKeys{"sky.sun", "sky.moon"};
}  // namespace

SkyRenderer::SkyRenderer(const ResourceManager& resources)
    : resources(resources),
      cloudNoise(makeCloudNoise()),
      cameraUniform(
          bgfx::createUniform("u_sky_camera", bgfx::UniformType::Vec4)),
      sunUniform(bgfx::createUniform("u_sky_sun", bgfx::UniformType::Vec4)),
      localSunUniform(
          bgfx::createUniform("u_sky_local_sun", bgfx::UniformType::Vec4)),
      weatherUniform(
          bgfx::createUniform("u_sky_weather", bgfx::UniformType::Vec4)),
      cloudOffsetUniform(
          bgfx::createUniform("u_sky_cloud_offset", bgfx::UniformType::Vec4)),
      cloudSphereUniform(
          bgfx::createUniform("u_sky_cloud_sphere", bgfx::UniformType::Vec4)),
      seedUniform(bgfx::createUniform("u_sky_seed", bgfx::UniformType::Vec4)),
      cloudGridUniform(
          bgfx::createUniform("u_cloud_grid", bgfx::UniformType::Vec4)),
      gridProjection(
          bgfx::createUniform("u_weather_grid", bgfx::UniformType::Vec4)),
      gridLimits(
          bgfx::createUniform("u_weather_limits", bgfx::UniformType::Vec4)),
      gridAnchor(
          bgfx::createUniform("u_weather_anchor", bgfx::UniformType::Vec4)),
      samplers{
          bgfx::createUniform("u_sky_sun_map", bgfx::UniformType::Sampler),
          bgfx::createUniform("u_sky_moon_map", bgfx::UniformType::Sampler),
          bgfx::createUniform("u_weather_map", bgfx::UniformType::Sampler),
          bgfx::createUniform("u_cloud_noise", bgfx::UniformType::Sampler)} {}

SkyRenderer::~SkyRenderer() {
    bgfx::destroy(cloudNoise);
    for (const auto uniform : samplers)
        if (bgfx::isValid(uniform)) bgfx::destroy(uniform);
    for (const auto uniform :
         {cameraUniform, sunUniform, localSunUniform, weatherUniform,
          cloudOffsetUniform, cloudSphereUniform, seedUniform, cloudGridUniform,
          gridProjection, gridLimits, gridAnchor})
        if (bgfx::isValid(uniform)) bgfx::destroy(uniform);
}

void SkyRenderer::draw(const Camera& camera, float aspect,
                       const StaticMesh& quad) const {
    ANYM_PROFILE_ZONE_NAMED("Render/Sky");
    const std::array cameraData{camera.yaw, camera.pitch, aspect,
                                camera.waterline};
    const auto& map = camera.weatherMap;
    const bool wide = bgfx::isValid(map.clouds);
    const auto weather = wide ? map.clouds : map.texture;
    for (const auto view : {RenderViews::Sky, RenderViews::Clouds}) {
        const bool clouds = view == RenderViews::Clouds;
        if (clouds &&
            (camera.waterline >= 4.f ||
             (!bgfx::isValid(weather) && camera.sky.weather[0] < .1f)))
            break;
        // xy are the map-less fallback. Negative z selects the regional
        // fixture texture. w is negative near distance for sky, positive for
        // clouds.
        const std::array skyWeather{
            camera.sky.weather[0],
            camera.sky.weather[1] *
                (clouds ? 1.f : 1.f - camera.sky.weather[2]),
            wide ? map.cloudFraction : -1.f, clouds ? 1.f : -camera.nearPlane};
        bgfx::setUniform(cameraUniform, cameraData.data());
        bgfx::setUniform(sunUniform, camera.sky.sun.data());
        bgfx::setUniform(localSunUniform, camera.sky.localSun.data());
        bgfx::setUniform(weatherUniform, skyWeather.data());
        bgfx::setUniform(cloudOffsetUniform, camera.sky.cloudOffset.data());
        bgfx::setUniform(cloudSphereUniform, camera.sky.cloudSphere.data());
        bgfx::setUniform(seedUniform, camera.sky.seed.data());
        bgfx::setUniform(gridProjection, camera.weatherMap.grid.data());
        bgfx::setUniform(gridLimits, camera.weatherMap.limits.data());
        bgfx::setUniform(gridAnchor, camera.weatherMap.anchor.data());
        constexpr uint32_t flags = BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP;
        for (uint8_t stage = 0; stage < TextureKeys.size(); ++stage) {
            bgfx::setTexture(stage, samplers[stage],
                             resources.getTexture(TextureKeys[stage]), flags);
        }
        bgfx::setTexture(2, samplers[2],
                         bgfx::isValid(weather)
                             ? weather
                             : resources.getTexture(TextureKeys[0]),
                         flags);
        bgfx::setTexture(3, samplers[3], cloudNoise);
        bgfx::setVertexBuffer(0, quad.vbh);
        bgfx::setIndexBuffer(quad.ibh);
        // Partially transparent edges must never punch holes in rain or
        // glare. Only test the depth of the terrain already drawn.
        const auto state = clouds ? BGFX_STATE_WRITE_RGB |
                                        BGFX_STATE_DEPTH_TEST_LEQUAL |
                                        BGFX_STATE_BLEND_ALPHA
                                  : BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A;
        bgfx::setState(state);
        bgfx::setUniform(cloudGridUniform, map.cloudGrid.data());
        bgfx::submit(view, resources.getProgram("terrain_sky"));
    }
}
