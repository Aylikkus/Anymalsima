#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

#include "core/geometry.hpp"
#include "world/preview/preview_transform.hpp"
#include "world/topology/surface_topology.hpp"
#include "world/world_wrap.hpp"

// The three explicit scales of the world-creation menu.
//
// World is fixed: the whole map is fitted into the viewport and a click opens
// the regional view around that point. Regional pans freely with an unwrapped
// centre and a click opens the fixed start-site neighborhood. Site keeps a
// fixed footprint, its centre and the regional centre it came from; clicks
// place or move the single pin. Returning always restores the previous scale.
enum class PreviewView { World, Regional, Site };

enum class PreviewAction {
    None,
    EnteredRegional,
    EnteredSite,
    PlacedPin,
    ReturnedToWorld,
    ReturnedToRegional,
    Panned,
    Zoomed,
};

// Pointer-driven navigation for WorldPreview. This class has no UI, renderer
// or platform dependency so the transition rules can be driven by synthetic
// events in headless tests.
//
// World and regional views work in region columns. The start site works in
// terrain tiles so a click can name the exact column under the pin. The
// regional centre and the site centre stay unwrapped; canonical lookups go
// through WorldWrap.
class PreviewNavigation {
   public:
    // SDL's button numbers, kept here so tests need no platform header.
    static constexpr int LeftButton = 1;
    static constexpr int RightButton = 3;

    // Starting values from the design. Step 6 tunes the regional scale and
    // step 7 the site footprint against captures.
    static constexpr double RegionalPixelsPerRegion = 24.0;
    // The regional view starts at the closest scale and zooms out to the
    // tuned base resolution. The wheel moves in fixed steps; this value is
    // expected to be tuned from in-game feel.
    static constexpr double RegionalMinZoom = 2.0;
    static constexpr double RegionalMaxZoom = 4.0;
    static constexpr double RegionalStartZoom = RegionalMinZoom;
    static constexpr double RegionalZoomStep = 0.1;
    static constexpr int SiteFootprintRegions = 4;
    static constexpr int SiteFootprintTiles =
        SiteFootprintRegions * WorldWrap::RegionSize;
    static constexpr float DragThresholdLogical = 4.0f;
    static constexpr float WorldMarginLogical = 12.0f;

    // A new generation replaces the whole selection.
    void reset(int regionsX, int regionsZ, WorldWrap wrap,
               bool sphere = false) {
        regionsX_ = std::max(0, regionsX);
        regionsZ_ = std::max(0, regionsZ);
        wrap_ = wrap;
        sphere_ = sphere;
        topology_ =
            sphere_
                ? SurfaceTopology::forSphere(regionsX_ * WorldWrap::RegionSize)
                : SurfaceTopology{};
        if (sphere_ && !topology_.valid()) sphere_ = false;
        clearSelection();
    }

    // Returns the World view and clears the pin without changing dimensions.
    void clearSelection() {
        view_ = PreviewView::World;
        regionalCenterX_ = double(regionsX_) * 0.5;
        regionalCenterZ_ = double(regionsZ_) * 0.5;
        siteCenterTileX_ = regionalCenterX_ * double(WorldWrap::RegionSize);
        siteCenterTileZ_ = regionalCenterZ_ * double(WorldWrap::RegionSize);
        siteFootprintTiles_ = SiteFootprintTiles;
        regionalZoom_ = RegionalStartZoom;
        hasPin_ = false;
        pinTile_ = {};
        hoverTileValid_ = false;
        hoverTile_ = {};
        resetPress();
        ++revision_;
    }

    // The actual draw and hit-test rectangle of the map, in logical pixels.
    // The same viewport is shared by draw, hover and click.
    void setViewport(Rect area, float uiScale) {
        uiScale = std::max(uiScale, 0.01f);
        if (area == area_ && uiScale == uiScale_) return;
        area_ = area;
        uiScale_ = uiScale;
        ++revision_;
    }

    void setInteractive(bool value) {
        if (interactive_ == value) return;
        interactive_ = value;
        resetPress();
    }
    bool interactive() const { return interactive_; }

    PreviewView view() const { return view_; }
    bool hasPin() const { return hasPin_; }
    Vec2i pinTile() const { return pinTile_; }
    uint64_t revision() const { return revision_; }
    const WorldWrap& wrap() const { return wrap_; }
    Rect viewport() const { return area_; }
    double regionalCenterX() const { return regionalCenterX_; }
    double regionalCenterZ() const { return regionalCenterZ_; }
    // Multiplier on the base regional scale, in [RegionalMinZoom,
    // RegionalMaxZoom]. The regional centre stays a region coordinate, so
    // zooming anchors the map point under the pointer.
    double regionalZoom() const { return regionalZoom_; }
    double siteCenterTileX() const { return siteCenterTileX_; }
    double siteCenterTileZ() const { return siteCenterTileZ_; }
    // The footprint side chosen when this site visit opened. It is four
    // regions (512 tiles) unless the panel is smaller than that in logical
    // pixels; then it shrinks so one tile still owns at least one pointer
    // unit. The extent stays fixed until the visit ends.
    int siteFootprintTiles() const { return siteFootprintTiles_; }

    double sitePixelsPerTile() const {
        const double side = std::min(double(area_.width), double(area_.height));
        if (!(side > 0.0) || siteFootprintTiles_ <= 0) return 0.0;
        return side / double(siteFootprintTiles_);
    }

    // The square the site footprint occupies inside the map panel. A
    // rectangular panel leaves letterboxed margins that are outside the map.
    Rect siteRect() const {
        const float side = std::min(area_.width, area_.height);
        return {area_.x + (area_.width - side) * 0.5f,
                area_.y + (area_.height - side) * 0.5f, side, side};
    }

    PreviewTransform worldTransform() const {
        return PreviewTransform::fitWorld(area_, WorldMarginLogical * uiScale_,
                                          double(regionsX_), double(regionsZ_));
    }

    // Mesh drawing and regional hover use region columns.
    PreviewTransform regionTransform() const {
        switch (view_) {
            case PreviewView::World:
                return worldTransform();
            case PreviewView::Regional:
                return PreviewTransform::centered(
                    area_, regionalCenterX_, regionalCenterZ_,
                    RegionalPixelsPerRegion * regionalZoom_ * double(uiScale_),
                    double(regionsX_), double(regionsZ_));
            case PreviewView::Site:
                return PreviewTransform::centered(
                           area_,
                           siteCenterTileX_ / double(WorldWrap::RegionSize),
                           siteCenterTileZ_ / double(WorldWrap::RegionSize),
                           sitePixelsPerTile() * double(WorldWrap::RegionSize),
                           double(regionsX_), double(regionsZ_))
                    .withClip(siteRect());
        }
        return {};
    }

    // Exact pin hit-testing uses terrain tiles.
    PreviewTransform tileTransform() const {
        return PreviewTransform::centered(
                   area_, siteCenterTileX_, siteCenterTileZ_,
                   sitePixelsPerTile(),
                   double(regionsX_) * double(WorldWrap::RegionSize),
                   double(regionsZ_) * double(WorldWrap::RegionSize))
            .withClip(siteRect());
    }

    // The map rectangle for the current view. The overview leaves a margin on
    // every side; the closer views use the whole panel.
    Rect mapRect() const { return hitTransform().drawRect(); }

    bool contains(float x, float y) const {
        return hitTransform().contains(x, y);
    }

    std::optional<Vec2i> regionAt(float x, float y) const {
        if (view_ == PreviewView::Site) {
            const auto tile = tileAt(x, y);
            if (!tile) return std::nullopt;
            return regionFromTile(*tile);
        }
        if (sphere_ && topology_.valid()) {
            // The sphere regional view is an unfolded signed chart. Map the
            // visible column through the same joint-parity rule gameplay uses
            // so a hover or drill-down past an atlas edge names the real
            // canonical region instead of the opposite edge.
            const PreviewTransform transform = regionTransform();
            if (!transform.valid() || !transform.contains(x, y))
                return std::nullopt;
            const double unitX =
                (double(x) - transform.originX()) / transform.pixelsPerUnit();
            const double unitZ =
                (double(y) - transform.originZ()) / transform.pixelsPerUnit();
            const auto image = topology_.canonicalRegion(
                int64_t(std::floor(unitX)), int64_t(std::floor(unitZ)));
            return Vec2i{image.canonicalX, image.canonicalZ};
        }
        return regionTransform().canonicalRegionAt(x, y, wrap_);
    }

    std::optional<Vec2i> tileAt(float x, float y) const {
        if (view_ != PreviewView::Site) return std::nullopt;
        return tileTransform().canonicalTileAt(x, y, wrap_);
    }

    std::optional<Vec2i> pinRegion() const {
        if (!hasPin_) return std::nullopt;
        return regionFromTile(pinTile_);
    }

    // Both overview presentations open the same continuous regional centre.
    PreviewAction openRegional(double x, double z) {
        if (!interactive_ || view_ != PreviewView::World)
            return PreviewAction::None;
        regionalCenterX_ = x;
        regionalCenterZ_ = z;
        regionalZoom_ = RegionalStartZoom;
        clampRegionalCenter();
        view_ = PreviewView::Regional;
        hasPin_ = false;
        ++revision_;
        return PreviewAction::EnteredRegional;
    }

    bool exceedsDragThreshold(Vec2 from, Vec2 to) const {
        const double dx = double(to.x) - from.x;
        const double dz = double(to.y) - from.y;
        return dx * dx + dz * dz > thresholdSquared();
    }

    // A left press starts a click-release gesture. Returns whether the event
    // belongs to the map. Right presses start a view restore immediately.
    bool pointerDown(float x, float y, int button,
                     PreviewAction* action = nullptr) {
        setAction(action, PreviewAction::None);
        if (!interactive_) return false;

        if (button == RightButton) {
            if (!hitTransform().contains(x, y)) return false;
            if (view_ == PreviewView::Site) {
                returnToRegional();
                setAction(action, PreviewAction::ReturnedToRegional);
            } else if (view_ == PreviewView::Regional) {
                view_ = PreviewView::World;
                hasPin_ = false;
                resetPress();
                ++revision_;
                setAction(action, PreviewAction::ReturnedToWorld);
            }
            rightPressed_ = true;
            return true;
        }

        if (button != LeftButton) return false;
        if (!hitTransform().contains(x, y)) return false;

        leftPressed_ = true;
        dragging_ = false;
        pressCancelled_ = false;
        pressX_ = x;
        pressY_ = y;
        lastX_ = x;
        lastY_ = y;
        return true;
    }

    // Moves the regional centre once the drag threshold is crossed. The other
    // views stay fixed; a drag there only cancels the pending drill-down.
    bool pointerMove(float x, float y, PreviewAction* action = nullptr) {
        setAction(action, PreviewAction::None);
        if (!interactive_ || !leftPressed_) return false;

        if (movedBeyondThreshold(x, y)) {
            if (view_ == PreviewView::Regional) {
                dragging_ = true;
                const PreviewTransform transform = regionTransform();
                if (transform.valid()) {
                    const double scale = transform.pixelsPerUnit();
                    regionalCenterX_ -= (double(x) - double(lastX_)) / scale;
                    regionalCenterZ_ -= (double(y) - double(lastY_)) / scale;
                    clampRegionalCenter();
                    ++revision_;
                    setAction(action, PreviewAction::Panned);
                }
            } else {
                pressCancelled_ = true;
            }
        }

        lastX_ = x;
        lastY_ = y;
        return true;
    }

    // Finishes the gesture. A click inside the threshold advances exactly one
    // view, or places the pin while already in the site view. The completing
    // release is consumed. Right releases only clear the right-press latch.
    bool pointerUp(float x, float y, int button,
                   PreviewAction* action = nullptr) {
        setAction(action, PreviewAction::None);

        if (button == RightButton) {
            if (!rightPressed_) return false;
            rightPressed_ = false;
            return true;
        }
        if (button != LeftButton || !leftPressed_) return false;

        const bool wasDragging = dragging_;
        const bool wasCancelled = pressCancelled_;
        leftPressed_ = false;
        dragging_ = false;
        pressCancelled_ = false;

        if (view_ == PreviewView::Site) {
            if (!wasDragging && !wasCancelled && !movedBeyondThreshold(x, y)) {
                if (const auto tile = tileAt(x, y)) {
                    pinTile_ = *tile;
                    hasPin_ = true;
                    ++revision_;
                    setAction(action, PreviewAction::PlacedPin);
                }
            }
        } else if (view_ == PreviewView::Regional) {
            if (!wasDragging && !wasCancelled && !movedBeyondThreshold(x, y)) {
                double unitX = 0.0;
                double unitZ = 0.0;
                if (continuousUnitAt(regionTransform(), x, y, unitX, unitZ)) {
                    double centerX = unitX * double(WorldWrap::RegionSize);
                    double centerZ = unitZ * double(WorldWrap::RegionSize);
                    if (sphere_ && topology_.valid()) {
                        const auto point =
                            topology_.canonicalPoint(centerX, centerZ);
                        centerX = point.x;
                        centerZ = point.z;
                    }
                    siteCenterTileX_ = centerX;
                    siteCenterTileZ_ = centerZ;
                    chooseSiteFootprint();
                    clampSiteCenter();
                    view_ = PreviewView::Site;
                    hasPin_ = false;
                    ++revision_;
                    setAction(action, PreviewAction::EnteredSite);
                }
            }
        } else {
            if (!wasCancelled && !movedBeyondThreshold(x, y)) {
                double unitX = 0.0;
                double unitZ = 0.0;
                if (continuousUnitAt(regionTransform(), x, y, unitX, unitZ)) {
                    setAction(action, openRegional(unitX, unitZ));
                }
            }
        }

        return true;
    }

    // The wheel zooms the regional view in fixed steps around the pointer.
    // The world and site views keep their fixed scales. A zero delta only
    // tests the hit area, which keeps callers that do not pass wheel motion
    // working.
    bool wheel(float x, float y, double delta = 0.0,
               PreviewAction* action = nullptr) {
        setAction(action, PreviewAction::None);
        if (!interactive_) return false;
        if (!hitTransform().contains(x, y)) return false;
        if (view_ != PreviewView::Regional || delta == 0.0) return true;

        const auto snapped = [](double zoom) {
            const double steps =
                std::round((zoom - RegionalMinZoom) / RegionalZoomStep);
            return std::clamp(RegionalMinZoom + steps * RegionalZoomStep,
                              RegionalMinZoom, RegionalMaxZoom);
        };
        const double next = snapped(regionalZoom_ + delta * RegionalZoomStep);
        if (next == regionalZoom_) return true;

        const double panelCenterX = double(area_.x) + double(area_.width) * 0.5;
        const double panelCenterZ =
            double(area_.y) + double(area_.height) * 0.5;
        const double oldScale =
            RegionalPixelsPerRegion * regionalZoom_ * double(uiScale_);
        const double newScale =
            RegionalPixelsPerRegion * next * double(uiScale_);
        // Keep the region under the pointer fixed while the scale changes.
        regionalCenterX_ +=
            (double(x) - panelCenterX) * (1.0 / oldScale - 1.0 / newScale);
        regionalCenterZ_ +=
            (double(y) - panelCenterZ) * (1.0 / oldScale - 1.0 / newScale);
        regionalZoom_ = next;
        clampRegionalCenter();
        ++revision_;
        setAction(action, PreviewAction::Zoomed);
        return true;
    }

    // The Back action has the same destination as a right click.
    bool back() {
        if (!interactive_) return false;
        if (view_ == PreviewView::Site) {
            returnToRegional();
            return true;
        }
        if (view_ == PreviewView::Regional) {
            view_ = PreviewView::World;
            hasPin_ = false;
            resetPress();
            ++revision_;
            return true;
        }
        return false;
    }

    // Remembers the last site tile under the pointer for highlight drawing.
    // Returns true when it changed.
    bool updateHover(float x, float y) {
        Vec2i next{};
        bool valid = false;
        if (view_ == PreviewView::Site) {
            if (const auto tile = tileAt(x, y)) {
                next = *tile;
                valid = true;
            }
        }
        if (valid == hoverTileValid_ && (!valid || next == hoverTile_))
            return false;
        hoverTileValid_ = valid;
        hoverTile_ = next;
        return true;
    }

    bool hoverTileValid() const { return hoverTileValid_; }
    Vec2i hoverTile() const { return hoverTile_; }

   private:
    static void setAction(PreviewAction* out, PreviewAction value) {
        if (out) *out = value;
    }

    PreviewTransform hitTransform() const {
        return view_ == PreviewView::Site ? tileTransform() : regionTransform();
    }

    double thresholdSquared() const {
        const double threshold =
            double(DragThresholdLogical) * double(uiScale_);
        return threshold * threshold;
    }

    bool movedBeyondThreshold(float x, float y) const {
        return exceedsDragThreshold({pressX_, pressY_}, {x, y});
    }

    static bool continuousUnitAt(const PreviewTransform& transform, float x,
                                 float y, double& unitX, double& unitZ) {
        if (!transform.valid() || !transform.contains(x, y)) return false;
        unitX = (double(x) - transform.originX()) / transform.pixelsPerUnit();
        unitZ = (double(y) - transform.originZ()) / transform.pixelsPerUnit();
        return true;
    }

    std::optional<Vec2i> regionFromTile(Vec2i tile) const {
        if (regionsX_ <= 0 || regionsZ_ <= 0) return std::nullopt;
        int64_t rx = int64_t(tile.x) / WorldWrap::RegionSize;
        int64_t rz = int64_t(tile.y) / WorldWrap::RegionSize;
        if (wrap_.enabled()) {
            rx = wrap_.wrapRegion(rx);
        } else if (rx < 0 || rx >= regionsX_) {
            return std::nullopt;
        }
        if (wrap_.wrapsZ()) {
            rz = wrap_.wrapRegionZ(rz);
        } else if (rz < 0 || rz >= regionsZ_) {
            return std::nullopt;
        }
        return Vec2i{int(rx), int(rz)};
    }

    void returnToRegional() {
        view_ = PreviewView::Regional;
        hasPin_ = false;
        resetPress();
        ++revision_;
    }

    void resetPress() {
        leftPressed_ = false;
        rightPressed_ = false;
        dragging_ = false;
        pressCancelled_ = false;
    }

    void clampRegionalCenter() {
        // A sphere atlas unfolds into an unbounded signed chart, so the
        // regional view pans forever; its tiles reflect at every edge instead
        // of repeating.
        if (sphere_) return;
        if (!wrap_.enabled() && regionsX_ > 0)
            regionalCenterX_ =
                std::clamp(regionalCenterX_, 0.0, double(regionsX_));
        if (!wrap_.wrapsZ() && regionsZ_ > 0)
            regionalCenterZ_ =
                std::clamp(regionalCenterZ_, 0.0, double(regionsZ_));
    }

    // Four regions normally; a smaller panel shrinks the square so every
    // tile still has a pickable pointer unit. The choice is made once per
    // visit; resizing keeps the same world footprint.
    void chooseSiteFootprint() {
        const double maxTiles = double(SiteFootprintTiles);
        const double side = std::min(double(area_.width), double(area_.height));
        if (!(side >= 1.0)) {
            siteFootprintTiles_ = SiteFootprintTiles;
            return;
        }
        siteFootprintTiles_ =
            std::clamp(int(std::floor(side)), 1, int(maxTiles));
    }

    void clampSiteCenter() {
        const double half = double(siteFootprintTiles_) * 0.5;
        const double periodX =
            wrap_.enabled() ? double(wrap_.tiles)
                            : double(regionsX_) * double(WorldWrap::RegionSize);
        if (!wrap_.enabled() && periodX > 0.0) {
            siteCenterTileX_ =
                periodX <= half * 2.0
                    ? periodX * 0.5
                    : std::clamp(siteCenterTileX_, half, periodX - half);
        }
        const double periodZ =
            wrap_.wrapsZ() ? double(wrap_.depth)
                           : double(regionsZ_) * double(WorldWrap::RegionSize);
        if (!wrap_.wrapsZ() && periodZ > 0.0) {
            siteCenterTileZ_ =
                periodZ <= half * 2.0
                    ? periodZ * 0.5
                    : std::clamp(siteCenterTileZ_, half, periodZ - half);
        }
    }

    Rect area_{};
    float uiScale_ = 1.0f;
    int regionsX_ = 0;
    int regionsZ_ = 0;
    WorldWrap wrap_{};
    // Sphere worlds unfold into an unbounded signed chart; the topology maps
    // an unwrapped hover or drill-down position back to a canonical region.
    bool sphere_ = false;
    SurfaceTopology topology_{};

    PreviewView view_ = PreviewView::World;
    double regionalCenterX_ = 0.0;
    double regionalCenterZ_ = 0.0;
    double regionalZoom_ = RegionalStartZoom;
    double siteCenterTileX_ = 0.0;
    double siteCenterTileZ_ = 0.0;
    int siteFootprintTiles_ = SiteFootprintTiles;

    bool interactive_ = true;
    bool hasPin_ = false;
    Vec2i pinTile_{};

    bool hoverTileValid_ = false;
    Vec2i hoverTile_{};

    bool leftPressed_ = false;
    bool rightPressed_ = false;
    bool dragging_ = false;
    bool pressCancelled_ = false;
    float pressX_ = 0.0f;
    float pressY_ = 0.0f;
    float lastX_ = 0.0f;
    float lastY_ = 0.0f;

    uint64_t revision_ = 1;
};
