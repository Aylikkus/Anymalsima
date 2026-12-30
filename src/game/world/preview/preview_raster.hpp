#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "core/color.hpp"
#include "world/preview/preview_stage.hpp"
#include "world/preview/preview_symbols.hpp"
#include "world/world_wrap.hpp"

class World;

namespace preview_surface {
struct Source;
}
namespace features {
struct Catalog;
}

// CPU rasterizer for the world-creation map.
//
// The fitted atlas uses reduced world data. Closer views of a finished world
// draw generated columns through the overhead surface source. Workers produce
// RGBA pixels for the widget to upload.
namespace preview_trees {
struct Sprite;
}

namespace preview_raster {

// One exact terrain column, supplied by the owner only for pixels whose
// reduced region data is ambiguous or may hide a small feature.
struct TileSample {
    bool wet = false;
    // Ordinary ground/seabed and the water surface when wet.
    int groundY = 0;
    int waterSurfaceY = -1;
    // Optional smoothed seabed used only to pick the water depth colour.
    // Negative falls back to groundY.
    int depthGroundY = -1;
    bool resolved = true;
};

// Fast atlas probe against published hydrology, with an unresolved result
// when a shoreline/lake mask is not in memory.
TileSample atlasTileSample(const World& world, int x, int z);

// A view footprint in region units, half-open. The overview uses
// [0, regionsX) x [0, regionsZ); closer maps use an unwrapped window.
struct Request {
    int regionsX = 0;
    int regionsZ = 0;
    WorldWrap wrap{};

    double x0 = 0.0;
    double z0 = 0.0;
    double x1 = 0.0;
    double z1 = 0.0;

    int pixelWidth = 0;
    int pixelHeight = 0;

    // Additional exact samples per axis for an ambiguous pixel. 1 disables
    // refinement; odd counts put a sample on the pixel centre.
    int refineSamplesPerAxis = 3;
    // Closer maps: probe each region at this many points per axis, then
    // interpolate the surface and water coverage at display resolution. Zero
    // keeps the fitted atlas's area-weighted broad pass.
    int samplesPerRegion = 0;
    const preview_surface::Source* surface = nullptr;
    // Fraction of the usual surface color smoothing to apply.
    float surfaceColorSmoothing = 1.f;
    // Broad hill shading for the regional view and its loading raster.
    bool regionalView = false;
    // Height-filter radius in tiles. The interactive regional map keeps the
    // broad 48-tile field; a closer generation clip can expose local relief.
    int regionalSmoothing = 48;
    // Draw contours in the regional surface pass for generation clips.
    bool regionalContours = false;
    // Upper bound on refined pixels, so a long coastline cannot make one
    // frame unbounded. Zero keeps the cheap broad pass only.
    int maxRefinedPixels = 0;
    // Test/benchmark mode: refine every pixel, not just mixed or feature ones.
    bool refineAll = false;
    // Bilinear surface interpolation instead of flat area-weighted region
    // cells. The fitted atlas uses it for worlds whose longer side is 512
    // regions or less so biome, snow and water-depth boundaries form a
    // continuous field instead of showing the generation lattice.
    bool smoothSurface = false;
    // Also refine every pixel in a region that touches water or a known
    // coast/lake feature, not only pixels whose broad coverage is mixed. This
    // finds the real shoreline across the whole frame at pocket and small
    // world sizes; larger atlases leave it off and keep the cheap screen-space
    // outline. Requires maxRefinedPixels > 0 and tileAt.
    bool refineBoundaries = false;

    // Narrow dark boundary between water and land.
    bool outline = true;

    // Draw peaks, volcanoes, forests, wetlands, ice detail, massive-tree
    // marks and scale-dependent rivers on top of the surface pass.
    bool drawSymbols = false;
    bool illustratedAtlas = false;
    std::span<const preview_symbols::TreeMark> trees;
    std::function<const preview_trees::Sprite*(uint8_t)> treeSprite;
    // Closer maps read the same symbols from overhead: rounded rock, canopy,
    // snow and wetland shapes instead of the atlas's angled silhouettes.
    bool overheadSymbols = false;
    // Query the river/landmark spatial indexes with the visible rectangle
    // instead of walking every symbol in the world. The fitted atlas leaves
    // this off so its full-frame pass keeps the existing seam composition.
    bool spatialSymbols = false;
    // Minimum stroke for a verified reach in the closer maps. Zero keeps the
    // scale-dependent atlas width and cutoff.
    double minimumRiverPixels = 0.0;
    // The start site draws the generated ordinary-tree billboards instead of
    // the atlas's per-region canopy clusters.
    bool individualTrees = false;
    // Optional world-anchored geometry (final reach centrelines and landmark
    // trees). Volcanoes are derived from cells and `featureSeed`.
    const preview_symbols::Data* symbols = nullptr;
    uint32_t featureSeed = 0;
    std::shared_ptr<const features::Context> featureContext;
    // Installed presentation metadata for feature atlas icons. Falls back to
    // the generation context catalog when omitted.
    const features::Catalog* presentation = nullptr;

    // Canonical region lookups (already wrapped/clamped by the rasterizer).
    std::function<PreviewCell(int, int)> cellAt;
    // Canonical terrain tile lookups. Optional; called only for the pixels
    // selected above.
    std::function<TileSample(int64_t, int64_t)> tileAt;
    // Only opt in when tileAt, cellAt and cancellation can be called
    // concurrently after the smooth terrain grid has been populated.
    bool parallelShoreline = false;
    // Cooperative cancellation for worker-owned frames. Returning true stops
    // within a row and returns the partially produced image, which the owner
    // drops. Null keeps the synchronous paths unchanged.
    std::function<bool()> cancelled;
    // Optional fitted-atlas terrain pixels, captured before the artwork.
    // The closer views can magnify this without magnifying the atlas stamps.
    std::vector<uint8_t>* terrainRgba = nullptr;
    // A second composition from the same terrain pixels, using overhead
    // artwork and periodic stamp placement for the torus.
    std::vector<uint8_t>* planetRgba = nullptr;
    bool planetSymbols = false;
    // The torus atlas is periodic on both axes, so a height-gradient sample
    // and small world-anchored stamps that cross a frame edge wrap to the
    // opposite side. The spherical atlas square is not periodic; its opposite
    // edges are different points of the sphere, so both the relief gradient
    // and the stamps clamp at the edge.
    bool periodicAtlas = true;
    // The caller's world is a sphere. Preview palettes and samplers use this
    // to make the octahedral outer edges fold-consistent instead of repeating
    // the opposite edge.
    bool sphere = false;
    // Tangent-space normal XY, height, and the upland mask in RGBA8.
    std::vector<uint8_t>* planetReliefRgba = nullptr;
};

// Appends a full RGBA8 mip chain in upload order, sampling the map
// periodically. Cancellation discards the whole worker result.
bool appendPeriodicMipmaps(std::vector<uint8_t>& pixels, int width, int height,
                           const std::function<bool()>& cancelled);
// Appends a full RGBA8 mip chain in upload order, clamping at the outer edges.
// A sphere atlas square is not periodic, so its mips must not mix opposite
// edges.
bool appendClampedMipmaps(std::vector<uint8_t>& pixels, int width, int height,
                          const std::function<bool()>& cancelled);
// Makes the four outer edges of a sphere atlas fold-consistent at every mip
// level. The octahedral mesh sews each square edge onto itself with the
// opposite chart coordinate, so the two halves must carry the same texels or
// the globe shows a meridian seam.
void symmetrizeSphereAtlasEdges(std::vector<uint8_t>& pixels, int width,
                                int height);

struct Image {
    int width = 0;
    int height = 0;
    // Row-major RGBA8 pixels.
    std::vector<uint8_t> rgba;
    // Per-pixel water classification used for the outline and by tests.
    std::vector<uint8_t> wet;
    // Dominant SurfaceFamily per pixel, for ice and symbol edges.
    std::vector<uint8_t> families;

    bool empty() const { return width <= 0 || height <= 0 || rgba.empty(); }
};

// Broad surface families shared by every preview scale.
enum class SurfaceFamily : uint8_t {
    DeepWater,
    Water,
    ShallowWater,
    IceSheet,
    SeaIce,
    DryBasin,
    Sand,
    Soil,
    Rock,
    Peak,
    Snow,
    Grass,
    Shrub,
    Forest,
    Rainforest,
};

SurfaceFamily classifySurface(const PreviewCell& cell);
Color surfaceColor(SurfaceFamily family, float reliefTone = 0.0f);
Color waterColor(int depthMetres);
// Snow overlay uses the generated region climatology, not the animation time.
Color applySnow(const Color& base, const PreviewCell& cell);

// Detail the fitted atlas spends at the current world size.
//
// Worlds with a longer side above 512 regions use the reduced terrain/water
// summaries and skip fine shoreline probes entirely. At 512 or below the
// atlas interpolates a continuous surface and, once the world is finished,
// refines every coastal and known-water region across the whole frame.
struct AtlasDetail {
    bool smoothSurface = false;
    bool refineBoundaries = false;
    int maxRefinedPixels = 0;
};
AtlasDetail atlasDetail(int regionsX, int regionsZ, int pixelWidth,
                        int pixelHeight, bool provisional);

Image rasterize(const Request& request);

}  // namespace preview_raster
