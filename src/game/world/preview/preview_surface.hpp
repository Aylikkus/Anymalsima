#pragma once

#include <functional>
#include <memory>
#include <unordered_map>

#include "world/generation/surface_sampler.hpp"

namespace preview_raster {
struct Image;
struct Request;
}  // namespace preview_raster

namespace preview_surface {

Color waterDepthColor(float depth);

struct Source {
    std::function<GeneratedSurfaceSample(int, int)> column;
    std::function<bool(int, int, int)> fineTerrain;
    std::function<Color(uint16_t)> swatch;
};

// Worker-local samples survive neighbouring jobs and site refinement levels.
// The shared input cache holds immutable generation data, independently of
// the worker samples and the streamers' image budgets.
class Sampler {
   public:
    explicit Sampler(const World& world, const IAssets& assets,
                     std::shared_ptr<SurfaceInputCache> inputs,
                     SurfaceSampler::PreviewSurface detail =
                         SurfaceSampler::PreviewSurface::Full);
    Source source();

   private:
    GeneratedSurfaceSample column(int x, int z);
    GeneratedSurfaceSample rawColumn(int x, int z);
    SurfaceSampler& terrain();

    const World& world;
    const IAssets& assets;
    std::shared_ptr<SurfaceInputCache> inputs;
    const SurfaceSampler::PreviewSurface detail;
    std::unique_ptr<SurfaceSampler> sampler;
    std::unordered_map<uint64_t, GeneratedSurfaceSample> samples;
    size_t recentProbes = 0;
};

preview_raster::Image rasterize(const preview_raster::Request& request);

}  // namespace preview_surface
