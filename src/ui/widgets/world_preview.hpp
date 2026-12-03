#pragma once
#include <memory>
#include <unordered_map>

#include "base_widget.hpp"
#include "core/measurement.hpp"
#include "render/renderer_api.hpp"
#include "render/vertex.hpp"
#include "world/preview/preview_atlas.hpp"
#include "world/preview/preview_navigation.hpp"
#include "world/preview/preview_raster.hpp"
#include "world/preview/preview_regional.hpp"
#include "world/preview/preview_site.hpp"
#include "world/preview/preview_stage.hpp"
#include "world/preview/preview_symbols.hpp"
#include "world/preview/preview_transform.hpp"
#include "world/world.hpp"

class TreeSpeciesTable;
struct TreeLandmark;

class WorldPreview : public BaseWidget {
   public:
    WorldPreview(const UIContext& context);
    ~WorldPreview();

    Signal<const Region&> onRegionHovered;
    Signal<const Region&> onRegionSelected;
    // The view, pin or interaction state changed; actions may need resyncing.
    Signal<> onSelectionChanged;

    std::optional<const Region*> getSelectedRegion();
    // The canonical terrain tile under the site pin, when one is placed.
    std::optional<Vec2u> getSelectedTile() const;

    void setWorld(const World* w);
    // Associates player-interaction marks (atlas, first drill-down) with the
    // generation run started from the creation menu.
    void setRunTrace(std::shared_ptr<anym::measure::Trace> trace);
    // Shows an owned generation milestone. The widget keeps the stage alive
    // and never reads the generator's mutable World.
    void setStage(std::shared_ptr<const PreviewStage> stage);
    void resetSelection();
    void setInteractive(bool value);
    bool canChoose() const;
    PreviewView view() const;
    // Restores the previous view, like a right click.
    bool back();

    virtual void draw(RenderTarget& target, const UIContext& context) override;
    virtual bool handleInput(const InputEvent& e,
                             const UIContext& context) override;

   private:
    const World* world = nullptr;
    std::shared_ptr<const PreviewStage> stage;
    std::shared_ptr<anym::measure::Trace> runTrace;
    bool firstRegionalFrameMarked = false;
    bool firstSiteFrameMarked = false;

    PreviewNavigation navigation;

    int mapWidth() const;
    int mapHeight() const;
    WorldWrap mapWrap() const;

    void ensureRaster(const UIContext& context);
    void releaseRasterTexture();
    void ensureAtlas(const UIContext& context, int width, int height);
    void uploadRaster(const UIContext& context);
    const preview_symbols::Data* worldSymbols(const UIContext& context);
    void resetRegional();
    void ensureRegional(const UIContext& context);
    void drawRegional(RenderTarget& target, const UIContext& context);
    void ensureRegionalBase(const UIContext& context);
    void releaseRegionalTextures();
    void buildRegionalTextures(const UIContext& context);
    void resetSite();
    void ensureSite(const UIContext& context);
    void drawSite(RenderTarget& target, const UIContext& context);
    void releaseSiteTexture();
    void buildSiteTexture(const UIContext& context);
    const preview_symbols::Data* siteSymbols(const UIContext& context);
    void updateHover(int mx, int my);
    void drawRegionHighlight(RenderTarget& target,
                             const PreviewTransform& transform, int regionX,
                             int regionZ, const Color& color);
    void drawSiteTile(RenderTarget& target, int tileX, int tileZ,
                      const Color& color, float minimumSize);

    // The overview is a cached CPU raster uploaded to one reusable texture.
    // The atlas worker owns the pixels; this widget only polls and uploads.
    bgfx::TextureHandle rasterTexture = BGFX_INVALID_HANDLE;
    Vec2u rasterTextureSize{};
    uint64_t rasterSourceId = 0;
    uint64_t atlasUploadedSerial = 0;
    uint64_t atlasSourceId = ~uint64_t(0);
    bool atlasConfigured = false;
    // World-anchored symbol geometry, published with the atlas frame.
    std::shared_ptr<const preview_symbols::Data> symbolData;
    std::shared_ptr<const TreeSpeciesTable> treeTable;
    std::shared_ptr<const std::vector<TreeLandmark>> landmarkSites;
    preview_atlas::Streamer atlas;

    // The regional view streams canonical CPU tiles and uploads each one once.
    struct RegionalTexture {
        bgfx::TextureHandle handle = BGFX_INVALID_HANDLE;
        Vec2u size{};
        uint64_t serial = 0;
    };
    preview_regional::Streamer regional;
    uint64_t regionalBuilderSource = ~uint64_t(0);
    uint64_t regionalBuilderSymbols = ~uint64_t(0);
    std::unordered_map<preview_regional::TileId, RegionalTexture,
                       preview_regional::TileIdHash>
        regionalTextures;
    std::vector<bgfx::TextureHandle> regionalTextureGarbage;
    bgfx::TextureHandle regionalBaseTexture = BGFX_INVALID_HANDLE;
    Vec2u regionalBaseTextureSize{};
    preview_raster::Image regionalBaseImage;
    uint64_t regionalBaseSource = ~uint64_t(0);
    int regionalBaseScale = 0;
    int regionalBaseWidth = 0;
    int regionalBaseHeight = 0;
    double regionalBaseCenterX = 0.0;
    double regionalBaseCenterZ = 0.0;
    double regionalBaseX0 = 0.0;
    double regionalBaseZ0 = 0.0;
    double regionalBaseX1 = 0.0;
    double regionalBaseZ1 = 0.0;

    // The fixed site neighborhood rebuilds a coarse-to-fine raster in place.
    preview_site::Streamer site;
    uint64_t siteBuilderSource = ~uint64_t(0);
    uint64_t siteBuilderSymbols = ~uint64_t(0);
    bgfx::TextureHandle siteTexture = BGFX_INVALID_HANDLE;
    Vec2u siteTextureSize{};
    uint64_t siteTextureSerial = 0;
    std::shared_ptr<const preview_symbols::Data> siteSymbolData;
    uint64_t siteSymbolSource = ~uint64_t(0);
    double siteSymbolCenterX = 0.0;
    double siteSymbolCenterZ = 0.0;
    int siteSymbolFootprint = 0;

    const Region* hoveredRegion = nullptr;
    int hoveredX = -1;
    int hoveredY = -1;

    bool debugHighlight = true;
};
