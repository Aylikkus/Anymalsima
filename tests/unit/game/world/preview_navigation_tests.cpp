#include <cmath>
#include <sstream>
#include <string>

#include "test.hpp"
#include "world/preview/preview_navigation.hpp"

namespace {
constexpr double Tolerance = 1e-4;

void checkClose(double actual, double expected, const std::string& context,
                const char* file, int line) {
    if (std::abs(actual - expected) <= Tolerance) return;
    std::ostringstream message;
    message << file << ':' << line << ": " << context << ": expected "
            << expected << ", actual " << actual;
    throw std::runtime_error(message.str());
}

void resize(PreviewNavigation& nav, int regions = 8, float uiScale = 1.0f) {
    nav.reset(regions, regions, WorldWrap::fromRegions(regions, regions));
    // The map viewport is the remaining rectangle between the side panels.
    nav.setViewport(Rect{200, 0, 600, 600}, uiScale);
}

PreviewAction click(PreviewNavigation& nav, float x, float y) {
    PreviewAction action = PreviewAction::None;
    CHECK(nav.pointerDown(x, y, PreviewNavigation::LeftButton, &action));
    CHECK(action == PreviewAction::None);
    CHECK(nav.pointerUp(x, y, PreviewNavigation::LeftButton, &action));
    return action;
}

PreviewAction drag(PreviewNavigation& nav, float fromX, float fromY, float toX,
                   float toY) {
    PreviewAction action = PreviewAction::None;
    CHECK(
        nav.pointerDown(fromX, fromY, PreviewNavigation::LeftButton, &action));
    CHECK(action == PreviewAction::None);
    CHECK(nav.pointerMove(toX, toY, &action));
    const PreviewAction moved = action;
    action = PreviewAction::None;
    CHECK(nav.pointerUp(toX, toY, PreviewNavigation::LeftButton, &action));
    return moved;
}

PreviewAction rightClick(PreviewNavigation& nav, float x, float y) {
    PreviewAction action = PreviewAction::None;
    CHECK(nav.pointerDown(x, y, PreviewNavigation::RightButton, &action));
    const PreviewAction pressed = action;
    action = PreviewAction::None;
    CHECK(nav.pointerUp(x, y, PreviewNavigation::RightButton, &action));
    CHECK(action == PreviewAction::None);
    return pressed;
}

Vec2 panelCentre(const PreviewNavigation& nav) {
    const Rect area = nav.viewport();
    return {area.x + area.width * 0.5f, area.y + area.height * 0.5f};
}
}  // namespace

TEST(preview_navigation_click_advances_one_view_per_gesture) {
    PreviewNavigation nav;
    resize(nav);
    CHECK(nav.view() == PreviewView::World);
    CHECK(!nav.hasPin());

    const PreviewTransform world = nav.regionTransform();
    const Vec2 target = world.toScreen(4.25, 3.75);
    CHECK(click(nav, target.x, target.y) == PreviewAction::EnteredRegional);
    CHECK(nav.view() == PreviewView::Regional);
    checkClose(nav.regionalCenterX(), 4.25, "regional centre x", __FILE__,
               __LINE__);
    checkClose(nav.regionalCenterZ(), 3.75, "regional centre z", __FILE__,
               __LINE__);

    // The release that completed the transition is consumed. A second release
    // without a new press cannot advance again.
    PreviewAction action = PreviewAction::None;
    CHECK(!nav.pointerUp(target.x, target.y, PreviewNavigation::LeftButton,
                         &action));
    CHECK(nav.view() == PreviewView::Regional);

    // The next full click opens the fixed site view around that point.
    const PreviewTransform regional = nav.regionTransform();
    const Vec2 regionalCentre = panelCentre(nav);
    CHECK(click(nav, regionalCentre.x, regionalCentre.y) ==
          PreviewAction::EnteredSite);
    CHECK(nav.view() == PreviewView::Site);
    checkClose(nav.siteCenterTileX(), 4.25 * WorldWrap::RegionSize,
               "site centre x", __FILE__, __LINE__);
    checkClose(nav.siteCenterTileZ(), 3.75 * WorldWrap::RegionSize,
               "site centre z", __FILE__, __LINE__);
    CHECK(regional.contains(regionalCentre.x, regionalCentre.y));

    // Clicks inside the site place and replace the one pin without leaving
    // the view.
    const PreviewTransform site = nav.tileTransform();
    const int firstX = int(std::floor(nav.siteCenterTileX())) + 13;
    const int firstZ = int(std::floor(nav.siteCenterTileZ())) - 9;
    const Vec2 first = site.toScreen(firstX + 0.5, firstZ + 0.5);
    CHECK(click(nav, first.x, first.y) == PreviewAction::PlacedPin);
    CHECK(nav.hasPin());
    CHECK(nav.pinTile() == (Vec2i{firstX, firstZ}));
    CHECK(nav.view() == PreviewView::Site);

    const int secondX = firstX + 5;
    const int secondZ = firstZ + 4;
    const Vec2 second = site.toScreen(secondX + 0.5, secondZ + 0.5);
    CHECK(click(nav, second.x, second.y) == PreviewAction::PlacedPin);
    CHECK(nav.pinTile() == (Vec2i{secondX, secondZ}));
}

TEST(preview_navigation_drag_pans_only_regional) {
    PreviewNavigation nav;
    resize(nav);

    // A world drag cancels the drill-down and leaves the fixed overview.
    const PreviewTransform world = nav.regionTransform();
    const Vec2 start = world.toScreen(4.0, 4.0);
    CHECK(drag(nav, start.x, start.y, start.x + 60.0f, start.y + 30.0f) ==
          PreviewAction::None);
    CHECK(nav.view() == PreviewView::World);

    // Open the regional view, then pan it.
    CHECK(click(nav, start.x, start.y) == PreviewAction::EnteredRegional);
    const double centerX = nav.regionalCenterX();
    const double centerZ = nav.regionalCenterZ();
    const Vec2 centre = panelCentre(nav);
    CHECK(drag(nav, centre.x, centre.y, centre.x + 60.0f, centre.y + 30.0f) ==
          PreviewAction::Panned);
    CHECK(nav.view() == PreviewView::Regional);
    const double scale = nav.regionTransform().pixelsPerUnit();
    checkClose(nav.regionalCenterX(), centerX - 60.0 / scale, "panned centre x",
               __FILE__, __LINE__);
    checkClose(nav.regionalCenterZ(), centerZ - 30.0 / scale, "panned centre z",
               __FILE__, __LINE__);

    // The wheel zooms the regional view around its pointer.
    const double beforeZoom = nav.regionalZoom();
    const PreviewTransform beforeRegional = nav.regionTransform();
    CHECK(nav.wheel(centre.x, centre.y, 1.0));
    checkClose(nav.regionalZoom(),
               beforeZoom + PreviewNavigation::RegionalZoomStep,
               "regional wheel zoom", __FILE__, __LINE__);
    checkClose(nav.regionTransform().pixelsPerUnit(),
               beforeRegional.pixelsPerUnit() * nav.regionalZoom() / beforeZoom,
               "regional wheel scale", __FILE__, __LINE__);

    // A click opens the site; a drag there neither moves it nor places a pin.
    CHECK(click(nav, centre.x, centre.y) == PreviewAction::EnteredSite);
    const double siteX = nav.siteCenterTileX();
    const double siteZ = nav.siteCenterTileZ();
    const PreviewTransform site = nav.tileTransform();
    const double siteScale = site.pixelsPerUnit();
    const Vec2 siteCentre = panelCentre(nav);
    CHECK(drag(nav, siteCentre.x, siteCentre.y, siteCentre.x + 50.0f,
               siteCentre.y + 20.0f) == PreviewAction::None);
    CHECK(nav.view() == PreviewView::Site);
    checkClose(nav.siteCenterTileX(), siteX, "site drag centre x", __FILE__,
               __LINE__);
    checkClose(nav.siteCenterTileZ(), siteZ, "site drag centre z", __FILE__,
               __LINE__);
    CHECK(!nav.hasPin());
    checkClose(nav.tileTransform().pixelsPerUnit(), siteScale,
               "site drag scale", __FILE__, __LINE__);
    CHECK(nav.wheel(siteCentre.x, siteCentre.y, -1.0));
    checkClose(nav.tileTransform().pixelsPerUnit(), siteScale,
               "site wheel scale", __FILE__, __LINE__);

    // The world overview scale is also immutable to the wheel.
    CHECK(nav.back());
    CHECK(nav.back());
    CHECK(nav.view() == PreviewView::World);
    const PreviewTransform beforeWorld = nav.regionTransform();
    CHECK(nav.wheel(panelCentre(nav).x, panelCentre(nav).y, -1.0));
    checkClose(nav.regionTransform().pixelsPerUnit(),
               beforeWorld.pixelsPerUnit(), "world wheel scale", __FILE__,
               __LINE__);
}

TEST(preview_navigation_regional_wheel_zooms_about_the_pointer) {
    PreviewNavigation nav;
    resize(nav);
    const Vec2 centre = panelCentre(nav);
    CHECK(click(nav, centre.x, centre.y) == PreviewAction::EnteredRegional);

    // Entering the regional map starts at the base scale.
    checkClose(nav.regionalZoom(), PreviewNavigation::RegionalStartZoom,
               "regional start zoom", __FILE__, __LINE__);
    checkClose(nav.regionalZoom(), PreviewNavigation::RegionalMinZoom,
               "regional base zoom", __FILE__, __LINE__);
    checkClose(nav.regionTransform().pixelsPerUnit(),
               PreviewNavigation::RegionalPixelsPerRegion *
                   PreviewNavigation::RegionalStartZoom,
               "regional start scale", __FILE__, __LINE__);

    // One wheel step zooms in and keeps the map point under the pointer.
    const Vec2 pointer{centre.x + 137.0f, centre.y - 71.0f};
    const PreviewTransform before = nav.regionTransform();
    const auto unit = before.unitAt(pointer.x, pointer.y);
    CHECK(unit.has_value());
    PreviewAction action = PreviewAction::None;
    CHECK(nav.wheel(pointer.x, pointer.y, 1.0, &action));
    CHECK(action == PreviewAction::Zoomed);
    checkClose(nav.regionalZoom(),
               PreviewNavigation::RegionalMinZoom +
                   PreviewNavigation::RegionalZoomStep,
               "one wheel step", __FILE__, __LINE__);
    const auto anchored = nav.regionTransform().unitAt(pointer.x, pointer.y);
    CHECK(anchored.has_value());
    EQUAL(anchored->x, unit->x, "zoom keeps column x under pointer");
    EQUAL(anchored->y, unit->y, "zoom keeps column z under pointer");

    // The range is two to four; the clamp stops at either end.
    CHECK(nav.wheel(pointer.x, pointer.y, -100.0, &action));
    CHECK(action == PreviewAction::Zoomed);
    checkClose(nav.regionalZoom(), PreviewNavigation::RegionalMinZoom,
               "zoomed out to base", __FILE__, __LINE__);
    CHECK(nav.wheel(pointer.x, pointer.y, -1.0, &action));
    CHECK(action == PreviewAction::None);
    checkClose(nav.regionalZoom(), PreviewNavigation::RegionalMinZoom,
               "base zoom holds", __FILE__, __LINE__);
    CHECK(nav.wheel(pointer.x, pointer.y, 100.0, &action));
    CHECK(action == PreviewAction::Zoomed);
    checkClose(nav.regionalZoom(), PreviewNavigation::RegionalMaxZoom,
               "zoomed in to max", __FILE__, __LINE__);
    CHECK(nav.wheel(pointer.x, pointer.y, 1.0, &action));
    CHECK(action == PreviewAction::None);
    checkClose(nav.regionalZoom(), PreviewNavigation::RegionalMaxZoom,
               "max zoom holds", __FILE__, __LINE__);

    // Returning from the site restores the zoom the regional view had.
    CHECK(nav.wheel(pointer.x, pointer.y, -20.0, &action));
    checkClose(nav.regionalZoom(), 2.0, "site return zoom", __FILE__, __LINE__);
    CHECK(click(nav, centre.x, centre.y) == PreviewAction::EnteredSite);
    CHECK(nav.back());
    CHECK(nav.view() == PreviewView::Regional);
    checkClose(nav.regionalZoom(), 2.0, "site return restores zoom", __FILE__,
               __LINE__);

    // The world overview keeps its fixed scale.
    CHECK(nav.back());
    CHECK(nav.view() == PreviewView::World);
    const double worldScale = nav.regionTransform().pixelsPerUnit();
    CHECK(nav.wheel(centre.x, centre.y, -1.0));
    checkClose(nav.regionTransform().pixelsPerUnit(), worldScale,
               "world wheel scale", __FILE__, __LINE__);
}

TEST(preview_navigation_scales_the_drag_threshold) {
    PreviewNavigation nav;
    nav.reset(8, 8, WorldWrap::fromRegions(8, 8));
    nav.setViewport(Rect{200, 0, 600, 600}, 2.0f);

    const Vec2 centre = panelCentre(nav);
    CHECK(click(nav, centre.x, centre.y) == PreviewAction::EnteredRegional);
    const double centerX = nav.regionalCenterX();
    const double centerZ = nav.regionalCenterZ();

    PreviewAction action = PreviewAction::None;
    CHECK(nav.pointerDown(centre.x, centre.y, PreviewNavigation::LeftButton,
                          &action));
    // Six pixels is inside the 4 * 2 logical-pixel threshold.
    CHECK(nav.pointerMove(centre.x + 6.0f, centre.y, &action));
    CHECK(action == PreviewAction::None);
    checkClose(nav.regionalCenterX(), centerX, "sub-threshold centre x",
               __FILE__, __LINE__);
    checkClose(nav.regionalCenterZ(), centerZ, "sub-threshold centre z",
               __FILE__, __LINE__);

    // Twelve pixels crosses it and starts the pan.
    CHECK(nav.pointerMove(centre.x + 12.0f, centre.y, &action));
    CHECK(action == PreviewAction::Panned);
    CHECK(std::abs(nav.regionalCenterX() - centerX) > 0.0);
    action = PreviewAction::None;
    CHECK(nav.pointerUp(centre.x + 12.0f, centre.y,
                        PreviewNavigation::LeftButton, &action));
    CHECK(action == PreviewAction::None);
    CHECK(nav.view() == PreviewView::Regional);
}

TEST(preview_navigation_right_click_and_back_restore) {
    PreviewNavigation nav;
    resize(nav);

    const PreviewTransform world = nav.regionTransform();
    const Vec2 target = world.toScreen(2.25, 5.75);
    CHECK(click(nav, target.x, target.y) == PreviewAction::EnteredRegional);
    const double regionalCenterX = nav.regionalCenterX();
    const double regionalCenterZ = nav.regionalCenterZ();

    const Vec2 centre = panelCentre(nav);
    CHECK(click(nav, centre.x, centre.y) == PreviewAction::EnteredSite);
    const PreviewTransform site = nav.tileTransform();
    const Vec2 pin =
        site.toScreen(nav.siteCenterTileX() + 4.5, nav.siteCenterTileZ() + 3.5);
    CHECK(click(nav, pin.x, pin.y) == PreviewAction::PlacedPin);
    CHECK(nav.hasPin());

    // The first right click restores the regional position and clears the
    // pin because the site neighborhood was left.
    CHECK(rightClick(nav, centre.x, centre.y) ==
          PreviewAction::ReturnedToRegional);
    CHECK(nav.view() == PreviewView::Regional);
    CHECK(!nav.hasPin());
    checkClose(nav.regionalCenterX(), regionalCenterX, "back regional centre x",
               __FILE__, __LINE__);
    checkClose(nav.regionalCenterZ(), regionalCenterZ, "back regional centre z",
               __FILE__, __LINE__);

    // The second right click restores the whole-world frame.
    CHECK(rightClick(nav, centre.x, centre.y) ==
          PreviewAction::ReturnedToWorld);
    CHECK(nav.view() == PreviewView::World);
    CHECK(rightClick(nav, centre.x, centre.y) == PreviewAction::None);
    CHECK(nav.view() == PreviewView::World);

    // The explicit Back action follows the same path and keeps the regional
    // centre the player was examining.
    CHECK(click(nav, target.x, target.y) == PreviewAction::EnteredRegional);
    CHECK(click(nav, centre.x, centre.y) == PreviewAction::EnteredSite);
    CHECK(click(nav, pin.x, pin.y) == PreviewAction::PlacedPin);
    CHECK(nav.back());
    CHECK(nav.view() == PreviewView::Regional);
    CHECK(!nav.hasPin());
    checkClose(nav.regionalCenterX(), regionalCenterX, "Back keeps regional x",
               __FILE__, __LINE__);
    CHECK(nav.back());
    CHECK(nav.view() == PreviewView::World);
    CHECK(!nav.back());
}

TEST(preview_navigation_pin_and_hover_wrap_at_the_seam) {
    PreviewNavigation nav;
    nav.reset(4, 4, WorldWrap::fromRegions(4, 4));
    nav.setViewport(Rect{0, 0, 800, 600}, 1.0f);

    // Open the regional view just past the western seam.
    const PreviewTransform world = nav.regionTransform();
    const Vec2 seam = world.toScreen(0.1, 2.0);
    CHECK(click(nav, seam.x, seam.y) == PreviewAction::EnteredRegional);
    checkClose(nav.regionalCenterX(), 0.1, "seam regional centre", __FILE__,
               __LINE__);

    // A regional column one step left of the origin wraps to the far side.
    const PreviewTransform regional = nav.regionTransform();
    const Vec2 behind = regional.toScreen(-0.5, 2.0);
    CHECK(regional.contains(behind.x, behind.y));
    const auto behindRegion = nav.regionAt(behind.x, behind.y);
    CHECK(behindRegion.has_value());
    EQUAL(behindRegion->x, 3, "regional hover wraps x");

    // The second click opens the site around the regional centre, whose
    // centre lies just inside the seam.
    const Vec2 centre = panelCentre(nav);
    CHECK(click(nav, centre.x, centre.y) == PreviewAction::EnteredSite);
    checkClose(nav.siteCenterTileX(), 0.1 * WorldWrap::RegionSize,
               "seam site centre", __FILE__, __LINE__);

    // A click left of tile zero still names a canonical tile and region.
    const PreviewTransform site = nav.tileTransform();
    const Vec2 wrapped = site.toScreen(-4.0, nav.siteCenterTileZ());
    CHECK(click(nav, wrapped.x, wrapped.y) == PreviewAction::PlacedPin);
    CHECK(nav.hasPin());
    EQUAL(nav.pinTile().x, 4 * WorldWrap::RegionSize - 4, "pin wraps x");
    const auto pinRegion = nav.pinRegion();
    CHECK(pinRegion.has_value());
    EQUAL(pinRegion->x, 3, "pin region wraps x");
    const auto hoverRegion = nav.regionAt(wrapped.x, wrapped.y);
    CHECK(hoverRegion.has_value());
    EQUAL(hoverRegion->x, 3, "site hover wraps x");
}

TEST(preview_navigation_resize_reset_and_interaction_gate) {
    PreviewNavigation nav;
    resize(nav);

    const PreviewTransform world = nav.regionTransform();
    const Rect draw = world.drawRect();
    // A click in the overview margin has no target and is not consumed.
    CHECK(!nav.pointerDown(draw.x - 6.0f, draw.y + draw.height * 0.5f,
                           PreviewNavigation::LeftButton));
    // A click on the side panel is outside the map widget entirely.
    CHECK(!nav.pointerDown(50.0f, 300.0f, PreviewNavigation::LeftButton));

    const Vec2 centre = panelCentre(nav);
    CHECK(click(nav, centre.x, centre.y) == PreviewAction::EnteredRegional);
    CHECK(!nav.pointerDown(50.0f, 300.0f, PreviewNavigation::LeftButton));
    CHECK(click(nav, centre.x, centre.y) == PreviewAction::EnteredSite);
    const PreviewTransform site = nav.tileTransform();
    const Vec2 pin =
        site.toScreen(nav.siteCenterTileX() + 2.5, nav.siteCenterTileZ() + 1.5);
    CHECK(click(nav, pin.x, pin.y) == PreviewAction::PlacedPin);
    const Vec2i pinned = nav.pinTile();
    const double siteX = nav.siteCenterTileX();
    const double siteZ = nav.siteCenterTileZ();
    const double siteScale = site.pixelsPerUnit();
    const double regionalCenterX = nav.regionalCenterX();

    // A resize keeps the view, the fixed footprint centre and the pin.
    nav.setViewport(Rect{0, 0, 400, 300}, 1.0f);
    CHECK(nav.view() == PreviewView::Site);
    CHECK(nav.hasPin());
    CHECK(nav.pinTile() == pinned);
    checkClose(nav.siteCenterTileX(), siteX, "resize site centre x", __FILE__,
               __LINE__);
    checkClose(nav.siteCenterTileZ(), siteZ, "resize site centre z", __FILE__,
               __LINE__);
    checkClose(nav.tileTransform().pixelsPerUnit(), siteScale * 0.5,
               "resize site scale", __FILE__, __LINE__);

    // The interaction gate blocks map gestures while entry is pending.
    nav.setInteractive(false);
    CHECK(!nav.pointerDown(panelCentre(nav).x, panelCentre(nav).y,
                           PreviewNavigation::LeftButton));
    CHECK(!nav.back());
    nav.setInteractive(true);

    // A new generation resets the whole selection.
    nav.reset(8, 8, WorldWrap::fromRegions(8, 8));
    CHECK(nav.view() == PreviewView::World);
    CHECK(!nav.hasPin());
    checkClose(nav.regionalCenterX(), 4.0, "reset regional centre", __FILE__,
               __LINE__);
    CHECK(nav.back() == false);
    (void)regionalCenterX;
}

TEST(preview_navigation_sphere_regional_scrolls_forever) {
    PreviewNavigation nav;
    const WorldWrap torus = WorldWrap::fromRegions(4, 4);
    const WorldWrap previewWrap = previewMapWrap(true, torus);
    CHECK(!previewWrap.enabled());
    CHECK(!previewWrap.wrapsZ());
    // A torus keeps its two-axis wrap through the same helper.
    EQUAL(previewMapWrap(false, torus).tiles, torus.tiles, "torus x period");
    EQUAL(previewMapWrap(false, torus).depth, torus.depth, "torus z period");

    nav.reset(4, 4, previewWrap, true);
    nav.setViewport(Rect{0, 0, 800, 600}, 1.0f);

    // Opening the regional view just inside the right edge is allowed.
    const PreviewTransform world = nav.regionTransform();
    const Vec2 nearEdge = world.toScreen(3.9, 2.0);
    CHECK(click(nav, nearEdge.x, nearEdge.y) == PreviewAction::EnteredRegional);
    checkClose(nav.regionalCenterX(), 3.9, "sphere regional centre", __FILE__,
               __LINE__);

    // The regional view is an unbounded unfolded chart: dragging far past an
    // edge keeps scrolling into reflected atlas blocks.
    const Vec2 centre = panelCentre(nav);
    (void)drag(nav, centre.x, centre.y, centre.x - 5000.0f, centre.y);
    CHECK(nav.regionalCenterX() > 4.0);
    const double eastCenter = nav.regionalCenterX();
    (void)drag(nav, centre.x, centre.y, centre.x + 9000.0f, centre.y);
    CHECK(nav.regionalCenterX() < eastCenter);

    // Hover maps the unfolded position back to a real canonical region.
    const auto hovered = nav.regionAt(centre.x, centre.y);
    CHECK(hovered.has_value());
    CHECK(hovered->x >= 0 && hovered->x < 4);
    CHECK(hovered->y >= 0 && hovered->y < 4);

    // A site opened far outside the square lands on its canonical location
    // and keeps its whole footprint inside the atlas.
    CHECK(click(nav, centre.x, centre.y) == PreviewAction::EnteredSite);
    const double half = 0.5 * double(nav.siteFootprintTiles());
    CHECK(nav.siteCenterTileX() - half >= -Tolerance);
    CHECK(nav.siteCenterTileX() + half <=
          4.0 * WorldWrap::RegionSize + Tolerance);
    CHECK(nav.siteCenterTileZ() - half >= -Tolerance);
    CHECK(nav.siteCenterTileZ() + half <=
          4.0 * WorldWrap::RegionSize + Tolerance);

    // The site stays a bounded canonical window.
    const PreviewTransform site = nav.tileTransform();
    const Vec2 outside =
        site.toScreen(4.0 * WorldWrap::RegionSize + 8.0, nav.siteCenterTileZ());
    if (site.contains(outside.x, outside.y)) {
        CHECK(!nav.tileAt(outside.x, outside.y).has_value());
        CHECK(!nav.regionAt(outside.x, outside.y).has_value());
    }
}
