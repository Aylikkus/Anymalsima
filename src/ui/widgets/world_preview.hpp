#pragma once
#include <chrono>
#include <memory>
#include <unordered_map>

#include "base_widget.hpp"
#include "core/measurement.hpp"
#include "render/renderer_api.hpp"
#include "render/vertex.hpp"
#include "world/preview/preview_atlas.hpp"
#include "world/preview/preview_navigation.hpp"
#include "world/preview/preview_planet.hpp"
#include "world/preview/preview_raster.hpp"
#include "world/preview/preview_regional.hpp"
#include "world/preview/preview_river_clip.hpp"
#include "world/preview/preview_site.hpp"
#include "world/preview/preview_stage.hpp"
#include "world/preview/preview_symbols.hpp"
#include "world/preview/preview_transform.hpp"
#include "world/world.hpp"

class TreeSpeciesTable;
struct TreeLandmark;

class SurfaceInputCache;

class WorldPreview : public BaseWidget {
   public:
    WorldPreview(const UIContext& context);
    ~WorldPreview();

    Signal<const Region&> onRegionHovered;
    Signal<> onRegionHoverCleared;
    Signal<const Region&> onRegionSelected;
    // The view, pin or interaction state changed; actions may need resyncing.
    Signal<> onSelectionChanged;

    std::optional<const Region*> getSelectedRegion();
    // The canonical terrain tile under the site pin, when one is placed.
    std::optional<Vec2u> getSelectedTile() const;
    std::shared_ptr<const std::vector<TreeLandmark>> preparedLandmarks() const;

    void setWorld(const World* w);
    // Associates player-interaction marks (atlas, first drill-down) with the
    // generation run started from the creation menu.
    void setRunTrace(std::shared_ptr<anym::measure::Trace> trace);
    // Shows an owned generation milestone. The widget keeps the stage alive
    // and never reads the generator's mutable World.
    void setStage(std::shared_ptr<const PreviewStage> stage);
    void beginGeneration(uint64_t generation);
    void showHydrology();
    void setRiverClips(std::shared_ptr<const preview_river_clip::Inputs> clips);
    void endGeneration();
    bool awaitingAtlas() const { return previewGeneration != 0; }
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
    bool firstSiteDetailMarked = false;

    PreviewNavigation navigation;

    int mapWidth() const;
    int mapHeight() const;
    WorldWrap mapWrap() const;

    bool usesPlanet() const;
    bool drawPlanet(RenderTarget& target);
    bool handlePlanetInput(const InputEvent& event, PreviewAction& action);
    std::optional<preview_planet::MapPoint> pickPlanet(int x, int y) const;
    void releasePlanetTarget();
    void releasePlanetMesh();
    bool ensurePlanetTarget(Vec2u size);
    bool ensurePlanetMesh();

    const WorldOverview overview;
    bx::Quaternion orbit{bx::InitIdentity};
    float planetZoom = 1.f;
    std::optional<std::chrono::steady_clock::time_point> planetEpoch;
    std::optional<preview_planet::Camera> drawnPlanet;
    std::optional<Vec2> planetPress;
    Vec2 planetLast{};
    bool planetDragging = false;
    StaticMesh planetMesh{BGFX_INVALID_HANDLE, BGFX_INVALID_HANDLE};
    int planetShapeIndex = 0;
    bool planetSpherical = false;
    bgfx::FrameBufferHandle planetTarget = BGFX_INVALID_HANDLE;
    Vec2u planetTargetSize{};
    bgfx::TextureHandle planetAtlas = BGFX_INVALID_HANDLE;
    bgfx::TextureHandle planetRelief = BGFX_INVALID_HANDLE;

    void ensureRaster(const UIContext& context);
    void releaseRasterTexture();
    void ensureAtlas(const UIContext& context, int width, int height);
    void uploadRaster(int requestedWidth, int requestedHeight);
    bool drawRiverClip(RenderTarget& target);
    void retireRiverClips();
    uint64_t previewGeneration = 0;
    bool hydrology = false;
    preview_river_clip::Baker riverBaker;
    preview_river_clip::Playback riverPlayback;
    std::optional<preview_river_clip::Clip> riverPlaying;
    std::optional<preview_river_clip::Clip> riverReady;
    bgfx::TextureHandle riverTexture = BGFX_INVALID_HANDLE;
    Vec2u riverTextureSize{};
    std::optional<preview_river_clip::Clock::time_point> riverPresentedAt;
    std::optional<preview_river_clip::Clock::time_point> overviewAt;
    const preview_symbols::Data* worldSymbols(const UIContext& context);
    void resetRegional();
    void ensureRegional(const UIContext& context);
    void drawRegional(RenderTarget& target, const UIContext& context);
    void ensureRegionalBase(const UIContext& context);
    void releaseRegionalTextures();
    void buildRegionalTextures();
    void drawAtlasBackdrop(RenderTarget& target,
                           const PreviewTransform& transform);
    void drawRegionalTiles(RenderTarget& target,
                           const PreviewTransform& transform);
    bool drewRegionalTile = false;
    uint64_t panInputNanos = 0;
    void resetSite();
    void ensureSite(const UIContext& context);
    void drawSite(RenderTarget& target, const UIContext& context);
    void releaseSiteTexture();
    void buildSiteTexture(const UIContext& context);
    void updateHover(int mx, int my);
    void clearHover();
    void drawHoverPoint(RenderTarget& target, float scale);
    void drawSiteTile(RenderTarget& target, int tileX, int tileZ,
                      const Color& color, float minimumSize);

    // The overview is a cached CPU raster uploaded to one reusable texture.
    // The atlas worker owns the pixels; this widget only polls and uploads.
    bgfx::TextureHandle rasterTexture = BGFX_INVALID_HANDLE;
    bgfx::TextureHandle rasterTerrainTexture = BGFX_INVALID_HANDLE;
    Vec2u rasterTextureSize{};
    uint64_t rasterSourceId = 0;
    uint64_t atlasUploadedSerial = 0;
    uint64_t atlasSourceId = ~uint64_t(0);
    bool atlasConfigured = false;
    // World-anchored symbol geometry, published with the atlas frame.
    std::shared_ptr<const preview_symbols::Data> symbolData;
    std::shared_ptr<const std::vector<TreeLandmark>> landmarkSites;
    preview_atlas::Streamer atlas;

    // The regional view streams canonical CPU tiles and uploads each one once.
    struct RegionalTexture {
        bgfx::TextureHandle handle = BGFX_INVALID_HANDLE;
        Vec2u size{};
        uint64_t serial = 0;
        // Progressive pass currently uploaded for this tile. Lower levels stay
        // on screen briefly so the coarse-to-fine change reads as an unblur.
        int level = -1;
        int64_t shownAtNanos = 0;
    };
    preview_regional::Streamer regional;
    uint64_t regionalBuilderSource = ~uint64_t(0);
    uint64_t regionalBuilderSymbols = ~uint64_t(0);
    using RegionalTextures =
        std::unordered_map<preview_regional::TileId, RegionalTexture,
                           preview_regional::TileIdHash>;
    RegionalTextures regionalTextures;
    // The single tile currently walking through its coarse-to-fine passes.
    // Other tiles keep their last published pass until this one finishes.
    std::optional<preview_regional::TileId> regionalRefineTile;
    preview_regional::Streamer regionalBackdrop;
    RegionalTextures backdropTextures;
    uint64_t regionalBackdropSource = ~uint64_t(0);
    uint64_t rasterTextureSource = ~uint64_t(0);
    uint64_t rasterTextureGeneration = 0;
    uint64_t rasterPresentationRevision = 0;

    // The fixed site neighborhood rebuilds a coarse-to-fine raster in place.
    preview_site::Streamer site;
    uint64_t siteBuilderSource = ~uint64_t(0);
    uint64_t siteBuilderSymbols = ~uint64_t(0);
    bgfx::TextureHandle siteTexture = BGFX_INVALID_HANDLE;
    Vec2u siteTextureSize{};
    uint64_t siteTextureSerial = 0;
    double siteTextureCenterX = 0.0;
    double siteTextureCenterZ = 0.0;
    int siteTextureFootprint = 0;

    const Region* hoveredRegion = nullptr;
    Vec2 hoverPoint{};
    std::shared_ptr<SurfaceInputCache> previewSurfaceInputs;

    bool debugHighlight = true;
};
