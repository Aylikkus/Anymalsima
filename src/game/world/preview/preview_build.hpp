#pragma once

#include "core/measurement.hpp"
#include "world/preview/preview_atlas.hpp"
#include "world/preview/preview_regional.hpp"
#include "world/preview/preview_site.hpp"
#include "world/preview/preview_surface.hpp"
#include "world/preview/preview_trees.hpp"
#include "world/world.hpp"

class IAssets;
namespace features {
struct Catalog;
struct Context;
}  // namespace features

namespace preview_build {

// Installed presentation metadata for atlas icons, falling back to the
// generation context when assets are not available.
const features::Catalog* presentationCatalog(
    const IAssets* assets,
    const std::shared_ptr<const features::Context>& featureContext);
uint64_t presentationRevision(
    const IAssets* assets,
    const std::shared_ptr<const features::Context>& featureContext);

// Bind the seed and catalog together on the owner thread. A worker may
// use a provisional stage or the completed world, never both at once.
struct MapSource {
    const World* world = nullptr;
    std::shared_ptr<const PreviewStage> stage;
    std::shared_ptr<const features::Context> featureContext;
    uint32_t featureSeed = 0;

    void capture(const World* source,
                 std::shared_ptr<const PreviewStage> frame);
};

// The regional and site workers each own their sampler. The streamer joins
// before the widget releases the world those samplers read.
struct RegionalInput : MapSource {
    IAssets* assets = nullptr;
    std::shared_ptr<const std::vector<TreeLandmark>> landmarks;
    std::shared_ptr<SurfaceInputCache> surfaceInputs;
    std::shared_ptr<const preview_symbols::Data> symbols;
    std::unique_ptr<preview_surface::Sampler> surface;
    std::unique_ptr<preview_trees::Sampler> trees;
};

// Immutable inputs owned by the atlas worker for one generation. `world` and
// the stage stay alive because the creation state keeps the preview world and
// the atlas joins before either is replaced.
struct AtlasInput : MapSource {
    IAssets* assets = nullptr;
    bool planet = false;
    std::shared_ptr<anym::measure::Trace> trace;
    // Only the atlas worker accesses these. Viewport size does not affect them.
    std::shared_ptr<const preview_symbols::Data> symbols;
    std::shared_ptr<const std::vector<TreeLandmark>> landmarks;
    std::unordered_map<uint8_t, preview_trees::Sprite> treeSprites;
};

bool buildRegionalBackdrop(const RegionalInput& input,
                           const preview_regional::BuildRequest& build,
                           preview_raster::Image& out);
bool buildRegionalTile(RegionalInput& input,
                       const preview_regional::BuildRequest& build,
                       preview_raster::Image& out);
bool buildSiteImage(RegionalInput& input,
                    const preview_site::BuildRequest& build,
                    preview_raster::Image& out);
preview_atlas::Output buildAtlasFrame(AtlasInput& input,
                                      const preview_atlas::Input& build,
                                      const std::function<bool()>& cancelled);

}  // namespace preview_build
