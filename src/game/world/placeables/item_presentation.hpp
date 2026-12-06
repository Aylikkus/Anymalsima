#pragma once

#include <memory>
#include <span>

#include "world/lighting/light_shadows.hpp"
#include "world/placeables/placed_item_store.hpp"

class BlockLightPropagator;
class ChunkManager;
class LightRenderer;
class SkyHeightMap;

namespace anym::render {
struct ModelAsset;
}

namespace anym::placeables {

struct ItemPresentationStats {
    size_t draws = 0;
    size_t shadowDraws = 0;
    size_t meshBytes = 0;
    size_t models = 0;
    double submissionMs = 0;
};

class ItemPresentation {
   public:
    ItemPresentation(IRenderer& renderer, ChunkManager& chunks,
                     const BlockLightPropagator& blockLight,
                     const SkyHeightMap& sky);
    ~ItemPresentation();

    void begin(double seconds, ShaderProperty& eye, ShaderProperty& water,
               LightRenderer& lights);
    void draw(RenderTarget& target, const Camera& camera,
              const Frustum& frustum, float viewportHeight,
              const std::shared_ptr<const render::ModelAsset>& model,
              const FreePose& pose, float ghost = 0, Vec3 scale = {1, 1, 1},
              std::span<const Vec3d> probes = {});
    void shadow(RenderTarget& target, const LightShadows::Face& face,
                const std::shared_ptr<const render::ModelAsset>& model,
                const FreePose& pose, Vec3 scale = {1, 1, 1});
    const ItemPresentationStats& stats() const;

   private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}  // namespace anym::placeables
