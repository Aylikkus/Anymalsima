#pragma once

#include "render/sky_state.hpp"
#include "world/lighting/light_shadows.hpp"
#include "world/lighting/sun_shadow_grid.hpp"

// Eye-relative orthographic depth maps. The ordinary caster callback draws
// terrain and items. Instanced trees add their draws later in the same views.
class SunShadows {
   public:
    explicit SunShadows(int quality);
    ~SunShadows();
    SunShadows(const SunShadows&) = delete;
    SunShadows& operator=(const SunShadows&) = delete;
    void render(RenderTarget&, const LightShadows::Casters&, const SkyState&,
                const std::array<double, 3>& eye);
    void appendUniforms(std::vector<ShaderProperty*>& uniforms);
    std::vector<LightShadows::Face> faces;

   private:
    struct Cascade {
        bgfx::FrameBufferHandle buffer = BGFX_INVALID_HANDLE;
        ShaderProperty sampler;
        ~Cascade();
    };
    std::array<Cascade, 3> maps;
    SunShadowGrid grid;
    int resolution;
    ShaderProperty rows, info, chunk, lod, phase;
    const std::string shader = "light_shadow";
};
