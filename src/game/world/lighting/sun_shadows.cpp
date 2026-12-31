#include "world/lighting/sun_shadows.hpp"

#include <bx/math.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "render/render_views.hpp"

namespace {
constexpr float Radii[] = {32, 128, 512};
constexpr const char* Names[] = {"u_sun_near", "u_sun_middle", "u_sun_far"};
constexpr auto FirstView = RenderViews::MaxShadowViews - std::size(Radii);
static_assert(std::all_of(std::begin(LightShadows::Budgets),
                          std::end(LightShadows::Budgets), [](auto b) {
                              return b.facesPerFrame <= int(FirstView);
                          }));
}  // namespace

SunShadows::Cascade::~Cascade() {
    if (bgfx::isValid(buffer)) bgfx::destroy(buffer);
}

SunShadows::SunShadows(int quality)
    : resolution(1024 + 512 * std::clamp(quality, 0, 2)) {
    const auto flags = BGFX_TEXTURE_RT | BGFX_SAMPLER_COMPARE_LEQUAL |
                       BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP;
    if (!(bgfx::getCaps()->supported & BGFX_CAPS_TEXTURE_COMPARE_LEQUAL) ||
        !bgfx::isTextureValid(0, false, 1, bgfx::TextureFormat::D32F, flags))
        throw std::runtime_error(
            "Sun shadows require depth comparison textures");
    for (size_t i = 0; i < maps.size(); ++i) {
        auto& map = maps[i];
        map.buffer = bgfx::createFrameBuffer(resolution, resolution,
                                             bgfx::TextureFormat::D32F, flags);
        if (!bgfx::isValid(map.buffer))
            throw std::runtime_error("Cannot create sun depth map");
        map.sampler.initTexture(Names[i], uint8_t(11 + i),
                                bgfx::getTexture(map.buffer));
    }
    rows.initVec4Array("u_sun_rows", 9);
    info.initVec4("u_sun_info", {0, 0, 0, 0});
    chunk.initVec4("u_shadow_caster", {0, 0, 1, 0});
    lod.initVec4("u_shadow_caster", {0, 1, 1, 0});
    phase.initVec4("u_shadow_light", {0, 0, 0, 0});
}

SunShadows::~SunShadows() = default;

void SunShadows::appendUniforms(std::vector<ShaderProperty*>& uniforms) {
    for (auto& map : maps) uniforms.push_back(&map.sampler);
    uniforms.push_back(&rows);
    uniforms.push_back(&info);
}

void SunShadows::render(RenderTarget& target,
                        const LightShadows::Casters& casters,
                        const SkyState& sky, const std::array<double, 3>& eye) {
    faces.clear();
    faces.reserve(maps.size());
    const auto& s = sky.localSun[3] > .5f ? sky.localSun : sky.sun;
    const float cloud =
        std::clamp(std::max(sky.weather[0], sky.weather[1]), 0.f, 1.f);
    // Keep casting until the last visible part of the disc sets. The
    // centre can already be below the horizon (terrain_sky.frag).
    constexpr float disc = .04f;
    info.setVec4({1.f / resolution, s[1], cloud, disc});
    if (s[1] <= -disc) return;

    // Follow the upper part of the disc at grazing angles so the rays
    // still reach the ground. Blend back to its centre above the horizon.
    const float t = std::clamp(s[1] / (2 * disc), 0.f, 1.f);
    const float elevation = s[1] + disc * (1.f - t) * (1.f - t);
    const auto light = bx::normalize(bx::Vec3{s[0], elevation, s[2]});
    float view[16];
    // Rotate +Z along the shortest arc taking +Y to the sun. This
    // tangent is continuous across the entire daylight hemisphere,
    // including the zenith where a fixed world-up vector degenerates.
    const float k = light.z / (1.f + light.y);
    const bx::Vec3 up{-light.x * k, -light.z, 1.f - light.z * k};
    bx::mtxLookAt(view, {0, 0, 0}, {-light.x, -light.y, -light.z}, up);
    grid.advance(eye, view, 2.0 * Radii[maps.size() - 1] / resolution);
    const auto* caps = bgfx::getCaps();
    float data[36];
    for (size_t i = 0; i < maps.size(); ++i) {
        const float r = Radii[i], texel = 2 * r / resolution;
        // Allow high, off-camera casters to reach the near field.
        const float depth = r + 384;
        view[12] = grid.offset(0, texel);
        view[13] = grid.offset(1, texel);
        float proj[16], vp[16];
        bx::mtxOrtho(proj, -r, r, -r, r, -depth, depth, 0,
                     caps->homogeneousDepth);
        bx::mtxMul(vp, view, proj);
        // The shader consumes three affine rows mapping directly to UVZ.
        for (int j = 0; j < 3; ++j) {
            float scale = j == 1 && !caps->originBottomLeft ? -.5f : .5f;
            if (j == 2 && !caps->homogeneousDepth) scale = 1;
            for (int k = 0; k < 4; ++k)
                data[i * 12 + j * 4 + k] = vp[j + 4 * k] * scale;
            if (scale != 1) data[i * 12 + j * 4 + 3] += .5f;
        }
        auto& face = faces.emplace_back();
        face.view = uint16_t(RenderViews::ShadowBase + FirstView + i);
        face.light = eye;
        face.radius = std::sqrt(2 * r * r + depth * depth);
        face.sunTexel = texel;
        face.frustum = Frustum::fromViewProj(vp);
        face.shader = &shader;
        face.chunkUniforms = {&chunk, &phase};
        face.lodUniforms = {&lod, &phase};
        bgfx::setViewFrameBuffer(face.view, maps[i].buffer);
        bgfx::setViewRect(face.view, 0, 0, resolution, resolution);
        bgfx::setViewClear(face.view, BGFX_CLEAR_DEPTH, 0u, 1.f);
        bgfx::setViewTransform(face.view, view, proj);
        bgfx::touch(face.view);
        casters(target, face);
    }
    rows.setVec4Array(data, 9);
}
