#pragma once

#include <array>
#include <memory>
#include <string>
#include <vector>

#include "render/render_target.hpp"
#include "render/renderer_api.hpp"
#include "world/lighting/light_shadows.hpp"
#include "world/lighting/light_sources.hpp"
#include "world/lighting/lod_light_map.hpp"
#include "world/sky/sky_diffuse_map.hpp"
#include "world/sky/sky_occlusion_map.hpp"
#include "world/topology/surface_topology.hpp"
#include "world/world_wrap.hpp"

class SunShadows;

// Main-thread GPU side of lights beyond the voxel near field:
//   - far lights (LightEmission::isFar): the u_lights / u_light_info
//     uniforms read by world_surface.sh, with cube shadow maps for the most
//     important ones (LightShadows);
//   - small lights on distant terrain: the LodLightMap glow texture;
//   - sky light under structures on surfaces without voxel light: the
//     SkyOcclusionMap texture;
//   - glare sprites for every light that is not walled in, so lighthouses
//     and towns read as bright points from far away. The sprites are
//     depth-tested, so terrain in front hides them.
class LightRenderer {
   public:
    enum class Program { Block, Lod };
    // Keep in sync with SURFACE_MAX_FAR_LIGHTS in shaders/world_surface.sh.
    static constexpr int MaxLights = 32;
    static constexpr int MaxGlares = 4096;

    // quality: TerrainLod quality index; sets the shadow budget.
    LightRenderer(IRenderer& renderer, int quality);
    ~LightRenderer();
    LightRenderer(const LightRenderer&) = delete;
    LightRenderer& operator=(const LightRenderer&) = delete;

    // Bind the current regional field before submitting queued world draws.
    void setRain(const Camera::WeatherMap& map);

    // Presentation only. Each viewer can supply an ability strength.
    void setNightVision(float strength) {
        vision.setVec4({std::clamp(strength, 0.f, 1.f), 0, 0, 0});
    }
    void setSky(const SkyState& sky) {
        sun.setVec4(sky.sun);
        localSun.setVec4(sky.localSun);
        skyState = sky;
    }

    // Selects far lights and shadow slots, and refreshes the distant glow.
    // Call once per frame before any world draw. now: monotonic seconds.
    // A sphere enumerates required oriented light images; shadow slots stay
    // per canonical source.
    void update(const LightSourceRegistry& registry, const Camera& camera,
                const SurfaceTopology& topology, double now);
    // Renders due shadow faces (casters draw them) and finalizes this
    // frame's light uniforms. Call after update(), before world draws.
    void renderShadows(RenderTarget& target,
                       const LightShadows::Casters& casters, double now);
    LightShadows& shadows() { return *shadowMaps; }
    // The coarse heightmap from SkyHeightMap, uploaded when it changes.
    void setSkyOcclusion(std::shared_ptr<const SkyOcclusionMap> map);
    // Coarse diffuse sky visibility from SkyHeightMap, sharing the occlusion
    // window origin/scale.
    void setSkyDiffuse(std::shared_ptr<const SkyDiffuseMap> map);
    // Appends the light uniforms for a program including world_surface.sh.
    void appendUniforms(std::vector<ShaderProperty*>& uniforms,
                        Program program);
    SunShadows& sunlight() { return *sunMaps; }
    ShaderProperty* sunTopology() { return &sphereSun; }
    void drawGlare(RenderTarget& target, const Camera& camera, Vec2 viewport);

    int lightCount() const { return activeLights; }
    int glareCount() const { return activeGlares; }
    int shadowedCount() const { return shadowMaps->shadowedCount(); }
    size_t glowLights() const { return glow.lightCount(); }

   private:
    void fillLightUniforms();
    void uploadGlow();
    void bindOcclusionOrigin();

    std::unique_ptr<LightShadows> shadowMaps;
    std::unique_ptr<SunShadows> sunMaps;
    SkyState skyState;
    LodLightMap glow;
    bgfx::TextureHandle glowTexture = BGFX_INVALID_HANDLE;
    // Persistent RGBA16F copy: only texels with a light contribution are
    // reconverted and uploaded. The old full-map half conversion touched
    // 4.2M floats on every rebuild and showed up as a ~600 ms hitch.
    std::vector<uint16_t> glowHalf;
    std::vector<uint32_t> glowUploadedLit;
    double lastGlowBuild = -1e9;
    bgfx::TextureHandle rainSource = BGFX_INVALID_HANDLE;  // borrowed
    ShaderProperty rainMap, rainGrid, rainLimits, rainPhase;
    ShaderProperty lights;
    ShaderProperty info;
    ShaderProperty sun, vision;
    ShaderProperty localSun;
    // x = world width in tiles, y = 1 sphere / 2 torus / 0 unbound.
    // Programs that compute the local sun per vertex (foliage, items) use it
    // to canonicalize a sphere point or shift a torus sun by major angle.
    ShaderProperty sphereSun;
    ShaderProperty glowOrigin;
    ShaderProperty glowBlock;  // u_lod_light_map at the block stage
    ShaderProperty glowLod;    // ... at the terrain_lod stage
    std::shared_ptr<const SkyOcclusionMap> occlusion;
    bgfx::TextureHandle occlusionTexture = BGFX_INVALID_HANDLE;
    ShaderProperty occlusionOrigin;  // u_sky_occlusion_origin
    ShaderProperty occlusionBlock;   // u_sky_occlusion at the block stage
    ShaderProperty occlusionLod;     // ... at the terrain_lod stage
    std::shared_ptr<const SkyDiffuseMap> diffuse;
    bgfx::TextureHandle diffuseTexture = BGFX_INVALID_HANDLE;
    ShaderProperty diffuseBlock;  // u_diffuse_map at the block stage
    ShaderProperty diffuseLod;    // ... at the terrain_lod stage
    MeshHandle quad;
    bgfx::InstanceDataBuffer instances{};
    std::string shader = "light_glare";
    const LightSourceRegistry* registry = nullptr;
    std::vector<FarLightView> visible;
    WorldWrap wrap;
    SurfaceTopology topology;
    Vec3d eye;
    int activeLights = 0;
    int activeGlares = 0;
};
