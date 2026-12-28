#pragma once

#include <bgfx/bgfx.h>

#include <array>

class ResourceManager;
struct Camera;
struct StaticMesh;

class SkyRenderer {
   public:
    explicit SkyRenderer(const ResourceManager& resources);
    ~SkyRenderer();
    SkyRenderer(const SkyRenderer&) = delete;
    SkyRenderer& operator=(const SkyRenderer&) = delete;

    // The caller configures sky and cloud views and supplies a 0..1 screen
    // quad.
    void draw(const Camera& camera, float aspect, const StaticMesh& quad) const;

   private:
    const ResourceManager& resources;
    bgfx::TextureHandle cloudNoise = BGFX_INVALID_HANDLE;
    bgfx::UniformHandle cameraUniform;
    bgfx::UniformHandle sunUniform;
    bgfx::UniformHandle localSunUniform;
    bgfx::UniformHandle weatherUniform;
    bgfx::UniformHandle cloudOffsetUniform;
    bgfx::UniformHandle cloudSphereUniform;
    bgfx::UniformHandle seedUniform;
    bgfx::UniformHandle cloudGridUniform;
    bgfx::UniformHandle gridProjection;
    bgfx::UniformHandle gridLimits;
    bgfx::UniformHandle gridAnchor;
    std::array<bgfx::UniformHandle, 4> samplers;
};
