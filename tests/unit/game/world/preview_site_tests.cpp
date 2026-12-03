#include <array>
#include <cmath>
#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

#include "test.hpp"
#include "world/preview/preview_navigation.hpp"
#include "world/preview/preview_site.hpp"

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

PreviewAction click(PreviewNavigation& nav, float x, float y) {
    PreviewAction action = PreviewAction::None;
    CHECK(nav.pointerDown(x, y, PreviewNavigation::LeftButton, &action));
    CHECK(action == PreviewAction::None);
    CHECK(nav.pointerUp(x, y, PreviewNavigation::LeftButton, &action));
    return action;
}

void openSite(PreviewNavigation& nav) {
    const Vec2 centre{nav.viewport().x + nav.viewport().width * 0.5f,
                      nav.viewport().y + nav.viewport().height * 0.5f};
    CHECK(click(nav, centre.x, centre.y) == PreviewAction::EnteredRegional);
    CHECK(click(nav, centre.x, centre.y) == PreviewAction::EnteredSite);
}

struct RecordedBuild {
    preview_site::BuildRequest request;
    bool initial = false;
};

}  // namespace

TEST(preview_site_footprint_fits_panel_and_shrinks_on_small_windows) {
    PreviewNavigation nav;
    nav.reset(8, 8, WorldWrap::fromRegions(8, 8));
    nav.setViewport(Rect{100, 40, 600, 600}, 1.0f);
    openSite(nav);
    CHECK(nav.view() == PreviewView::Site);
    EQUAL(nav.siteFootprintTiles(), PreviewNavigation::SiteFootprintTiles,
          "large panel keeps four regions");
    checkClose(nav.sitePixelsPerTile(), 600.0 / 512.0, "large site scale",
               __FILE__, __LINE__);
    checkClose(nav.siteRect().x, 100.0, "large square is flush x", __FILE__,
               __LINE__);
    checkClose(nav.siteRect().width, 600.0, "large square side", __FILE__,
               __LINE__);

    // A resize keeps the same world footprint; the projection simply scales.
    const double centerX = nav.siteCenterTileX();
    nav.setViewport(Rect{100, 40, 300, 300}, 1.0f);
    EQUAL(nav.siteFootprintTiles(), PreviewNavigation::SiteFootprintTiles,
          "resize keeps the visit footprint");
    checkClose(nav.sitePixelsPerTile(), 300.0 / 512.0, "resized site scale",
               __FILE__, __LINE__);
    checkClose(nav.siteCenterTileX(), centerX, "resize keeps site centre",
               __FILE__, __LINE__);

    // A visit that opens on a small panel starts with a smaller footprint so
    // one terrain tile still owns at least one logical pointer unit.
    PreviewNavigation small;
    small.reset(8, 8, WorldWrap::fromRegions(8, 8));
    small.setViewport(Rect{0, 0, 300, 300}, 1.0f);
    openSite(small);
    EQUAL(small.siteFootprintTiles(), 300, "small visit shrinks footprint");
    checkClose(small.sitePixelsPerTile(), 1.0, "small visit one pixel per tile",
               __FILE__, __LINE__);
    small.setViewport(Rect{0, 0, 800, 800}, 1.0f);
    EQUAL(small.siteFootprintTiles(), 300, "growth keeps visit footprint");
    checkClose(small.sitePixelsPerTile(), 800.0 / 300.0,
               "growth rescales the visit", __FILE__, __LINE__);

    // A rectangular panel letterboxes the square; its margins are not map.
    PreviewNavigation wide;
    wide.reset(8, 8, WorldWrap::fromRegions(8, 8));
    wide.setViewport(Rect{0, 0, 800, 600}, 1.0f);
    openSite(wide);
    CHECK(wide.siteRect().width == 600.0f);
    checkClose(wide.siteRect().x, 100.0, "rectangular site square x", __FILE__,
               __LINE__);
    CHECK(!wide.contains(50.0f, 300.0f));
    CHECK(!wide.pointerDown(50.0f, 300.0f, PreviewNavigation::LeftButton));
    CHECK(wide.contains(400.0f, 300.0f));
}

TEST(preview_site_plan_refines_from_coarse_to_display_resolution) {
    preview_site::Config config;
    config.async = false;
    config.initialSamplesPerRegion = 16;
    config.maxSamplesPerRegion = WorldWrap::RegionSize;
    config.maxImageSide = 2048;

    preview_site::View view;
    view.centerTileX = 1000.5;
    view.centerTileZ = 2024.5;
    view.footprintTiles = 512;
    view.panelWidth = 512;
    view.panelHeight = 512;
    view.uiScale = 1.0f;

    const preview_site::Plan plan = preview_site::makePlan(view, config);
    CHECK(plan.valid);
    EQUAL(plan.footprintTiles, 512, "four-region footprint");
    checkClose(plan.x0, (1000.5 - 256.0) / 128.0, "plan left", __FILE__,
               __LINE__);
    checkClose(plan.x1, (1000.5 + 256.0) / 128.0, "plan right", __FILE__,
               __LINE__);
    EQUAL(int(plan.levels.size()), 4, "four progressive levels");
    const int expectedSamples[4] = {16, 32, 64, 128};
    const int expectedPixels[4] = {64, 128, 256, 512};
    for (size_t i = 0; i < plan.levels.size(); ++i) {
        EQUAL(plan.levels[i].samplesPerRegion, expectedSamples[i],
              "level samples");
        EQUAL(plan.levels[i].pixelWidth, expectedPixels[i], "level pixels");
        EQUAL(plan.levels[i].pixelHeight, expectedPixels[i],
              "level square pixels");
    }

    // High DPI raises the drawable image size but keeps the sample lattice at
    // one probe per terrain tile.
    view.uiScale = 2.0f;
    const preview_site::Plan highDpi = preview_site::makePlan(view, config);
    EQUAL(highDpi.levels.back().pixelWidth, 1024, "high-DPI final pixels");
    EQUAL(highDpi.levels.back().samplesPerRegion, 128, "high-DPI sample cap");

    // A smaller panel stops refining once one probe covers a drawable pixel.
    view.uiScale = 1.0f;
    view.panelWidth = 256;
    view.panelHeight = 256;
    const preview_site::Plan compact = preview_site::makePlan(view, config);
    EQUAL(int(compact.levels.size()), 3, "compact level count");
    EQUAL(compact.levels.back().samplesPerRegion, 64, "compact final samples");
    EQUAL(compact.levels.back().pixelWidth, 256, "compact final pixels");

    // A tiny panel and a smaller footprint still start from the quick pass.
    view.panelWidth = 100;
    view.panelHeight = 100;
    view.footprintTiles = 100;
    const preview_site::Plan tiny = preview_site::makePlan(view, config);
    EQUAL(tiny.levels.front().samplesPerRegion, 16, "tiny first samples");
    EQUAL(tiny.levels.back().pixelWidth, 100, "tiny final pixels");
    CHECK(tiny.levels.back().samplesPerRegion >= 100);
}

TEST(preview_site_streamer_publishes_progressive_levels) {
    preview_site::Config config;
    config.async = false;
    config.initialSamplesPerRegion = 16;
    config.maxSamplesPerRegion = 128;
    config.maxImageSide = 2048;

    preview_site::Streamer streamer;
    streamer.configure(config);
    std::vector<RecordedBuild> builds;
    streamer.setBuilder([&builds](const preview_site::BuildRequest& build,
                                  preview_raster::Image& image) {
        builds.push_back({build, build.samplesPerRegion == 16});
        preview_raster::Request request;
        request.regionsX = 8;
        request.regionsZ = 8;
        request.wrap = WorldWrap::fromRegions(8, 8);
        request.x0 = build.x0;
        request.z0 = build.z0;
        request.x1 = build.x1;
        request.z1 = build.z1;
        request.pixelWidth = build.pixelWidth;
        request.pixelHeight = build.pixelHeight;
        request.samplesPerRegion = build.samplesPerRegion;
        request.outline = false;
        request.cellAt = [](int, int) {
            PreviewCell cell;
            cell.height = 0.55f;
            cell.humidity = 0.4f;
            cell.temperatureC = 12.0f;
            cell.land = int8_t(LandType::PLAINS);
            cell.vegetation = int8_t(VegetationType::GRASS);
            return cell;
        };
        image = preview_raster::rasterize(request);
        return !image.empty();
    });
    streamer.setSource({8, 8, WorldWrap::fromRegions(8, 8), 5});
    CHECK(streamer.requestView(
        preview_site::View{1000.5, 2024.5, 512, 512, 512, 1.0f}));

    uint64_t serial = 0;
    preview_site::Progress progress;
    auto image = streamer.image(&serial, &progress);
    CHECK(image != nullptr);
    EQUAL(progress.level, 0, "coarse level is immediate");
    EQUAL(progress.samplesPerRegion, 16, "coarse samples");
    EQUAL(image->width, 64, "coarse image side");
    EQUAL(int(builds.size()), 1, "one synchronous coarse build");
    CHECK(builds.front().initial);

    CHECK(streamer.busy());
    EQUAL(streamer.pump(1), 1, "one refinement step");
    image = streamer.image(&serial, &progress);
    EQUAL(progress.level, 1, "second level");
    EQUAL(image->width, 128, "second image side");
    EQUAL(streamer.pump(2), 2, "remaining levels");
    image = streamer.image(&serial, &progress);
    EQUAL(progress.level, 3, "final level");
    EQUAL(progress.samplesPerRegion, 128, "final samples");
    EQUAL(image->width, 512, "final image side");
    CHECK(!streamer.busy());

    // A new centre discards the previous image and starts at the coarse pass
    // again. The old levels cannot overwrite the new plan because the source
    // and view revisions moved.
    const uint64_t oldSerial = serial;
    CHECK(streamer.requestView(
        preview_site::View{3000.5, 400.5, 512, 512, 512, 1.0f}));
    image = streamer.image(&serial, &progress);
    CHECK(image != nullptr);
    CHECK(serial != oldSerial);
    EQUAL(progress.level, 0, "new view restarts coarse");
    EQUAL(int(streamer.plan().levels.size()), 4, "new view level count");

    // A source replacement clears the image until the next view arrives.
    streamer.setSource({8, 8, WorldWrap::fromRegions(8, 8), 6});
    CHECK(streamer.image() == nullptr);
    CHECK(!streamer.plan().valid);
    CHECK(streamer.requestView(
        preview_site::View{3000.5, 400.5, 512, 512, 512, 1.0f}));
    CHECK(streamer.image() != nullptr);
    CHECK(streamer.stats().builtLevels >= 1);
}

TEST(preview_site_pin_mapping_is_independent_of_pending_refinement) {
    PreviewNavigation nav;
    nav.reset(8, 8, WorldWrap::fromRegions(8, 8));
    nav.setViewport(Rect{0, 0, 512, 512}, 1.0f);
    openSite(nav);
    CHECK(nav.view() == PreviewView::Site);

    // The site centre lies between regions. The pin still names the exact
    // terrain tile under the pointer before any raster level exists.
    checkClose(nav.siteCenterTileX(), 4.0 * WorldWrap::RegionSize,
               "between-region site centre", __FILE__, __LINE__);
    const PreviewTransform tiles = nav.tileTransform();

    // Ten consecutive tiles share one coarse (16 samples per region) texel.
    // Each click must still select its own exact column.
    const int firstX = int(std::floor(nav.siteCenterTileX())) - 4;
    const int firstZ = int(std::floor(nav.siteCenterTileZ())) - 4;
    Vec2i previous{};
    for (int i = 0; i < 10; ++i) {
        const int tileX = firstX + i;
        const Vec2 point = tiles.toScreen(double(tileX) + 0.5, firstZ + 0.5);
        CHECK(click(nav, point.x, point.y) == PreviewAction::PlacedPin);
        EQUAL(nav.pinTile().x, tileX, "pending coarse texel exact x");
        EQUAL(nav.pinTile().y, firstZ, "pending coarse texel exact y");
        if (i > 0) CHECK(nav.pinTile() != previous);
        previous = nav.pinTile();
    }

    // A neighbouring bank and water column stay distinct while refinement is
    // still pending, and the second click moves the one pin.
    const Vec2 bank =
        tiles.toScreen(double(firstX) + 2.5, double(firstZ) + 6.5);
    const Vec2 water =
        tiles.toScreen(double(firstX) + 3.5, double(firstZ) + 6.5);
    CHECK(click(nav, bank.x, bank.y) == PreviewAction::PlacedPin);
    const Vec2i bankTile = nav.pinTile();
    CHECK(click(nav, water.x, water.y) == PreviewAction::PlacedPin);
    EQUAL(nav.pinTile().x, bankTile.x + 1, "bank and water differ by one tile");
    EQUAL(nav.pinTile().y, bankTile.y, "bank and water share a row");
}

TEST(preview_site_draws_individual_tree_billboards) {
    preview_raster::Request request;
    request.regionsX = 4;
    request.regionsZ = 4;
    request.wrap = WorldWrap::fromRegions(4, 4);
    request.x0 = 1.0;
    request.z0 = 1.0;
    request.x1 = 2.0;
    request.z1 = 2.0;
    request.pixelWidth = 128;
    request.pixelHeight = 128;
    request.samplesPerRegion = 16;
    request.outline = false;
    request.drawSymbols = true;
    request.overheadSymbols = true;
    request.individualTrees = true;
    request.featureSeed = 7;
    request.cellAt = [](int, int) {
        PreviewCell cell;
        cell.height = 0.55f;
        cell.humidity = 0.4f;
        cell.temperatureC = 12.0f;
        cell.land = int8_t(LandType::PLAINS);
        cell.vegetation = int8_t(VegetationType::FOREST);
        return cell;
    };

    preview_symbols::Data base;
    request.symbols = &base;
    const preview_raster::Image without = preview_raster::rasterize(request);

    preview_symbols::Data trees = base;
    trees.trees.push_back({192.5, 192.5, 4.0f, false});
    request.symbols = &trees;
    const preview_raster::Image with = preview_raster::rasterize(request);

    CHECK(without.width == with.width);
    size_t changed = 0;
    for (size_t i = 0; i < without.rgba.size(); i += 4) {
        if (without.rgba[i] != with.rgba[i] ||
            without.rgba[i + 1] != with.rgba[i + 1] ||
            without.rgba[i + 2] != with.rgba[i + 2])
            ++changed;
    }
    // The single tree changes a small footprint, not the whole forest cell,
    // and the atlas cluster pass did not also draw a forest mark there.
    CHECK(changed > 8);
    CHECK(changed < 400);
}

TEST(preview_site_edges_and_wrapped_corners_stay_reachable) {
    PreviewNavigation nav;
    nav.reset(4, 4, WorldWrap::fromRegions(4, 4));
    // A small visit shrinks the footprint to the pointer unit.
    nav.setViewport(Rect{0, 0, 300, 300}, 1.0f);
    const PreviewTransform world = nav.regionTransform();
    const Vec2 nearCorner = world.toScreen(0.05, 0.05);
    CHECK(click(nav, nearCorner.x, nearCorner.y) ==
          PreviewAction::EnteredRegional);
    CHECK(click(nav, 150.0f, 150.0f) == PreviewAction::EnteredSite);

    EQUAL(nav.siteFootprintTiles(), 300, "small corner footprint");
    const Rect square = nav.siteRect();
    checkClose(square.width, 300.0, "square width", __FILE__, __LINE__);

    const PreviewTransform tiles = nav.tileTransform();
    const auto expectedX = [&](double screenX) {
        const double unit =
            (double(screenX) - tiles.originX()) / tiles.pixelsPerUnit();
        return int(WorldWrap::mod(int64_t(std::floor(unit)), 512));
    };
    const auto expectedZ = [&](double screenY) {
        const double unit =
            (double(screenY) - tiles.originZ()) / tiles.pixelsPerUnit();
        return int(WorldWrap::mod(int64_t(std::floor(unit)), 512));
    };

    // Just inside every edge. The half-open rectangle must still name the
    // extreme row and column, including copies that wrap across the seam.
    const float edgeOffset = 0.01f;
    const std::array<Vec2, 4> edgePoints{{
        {square.x + edgeOffset, square.y + edgeOffset},
        {square.x + square.width - edgeOffset, square.y + edgeOffset},
        {square.x + edgeOffset, square.y + square.height - edgeOffset},
        {square.x + square.width - edgeOffset,
         square.y + square.height - edgeOffset},
    }};
    for (const Vec2& point : edgePoints) {
        CHECK(click(nav, point.x, point.y) == PreviewAction::PlacedPin);
        EQUAL(nav.pinTile().x, expectedX(point.x), "edge x");
        EQUAL(nav.pinTile().y, expectedZ(point.y), "edge y");
    }

    // Clicks just outside the square are not consumed and cannot move the
    // pin, even though they lie inside the widget panel.
    PreviewNavigation wide;
    wide.reset(4, 4, WorldWrap::fromRegions(4, 4));
    wide.setViewport(Rect{0, 0, 800, 600}, 1.0f);
    openSite(wide);
    const Vec2 first = wide.tileTransform().toScreen(
        wide.siteCenterTileX() + 0.5, wide.siteCenterTileZ() + 0.5);
    CHECK(click(wide, first.x, first.y) == PreviewAction::PlacedPin);
    const Vec2i pinned = wide.pinTile();
    CHECK(!wide.pointerDown(20.0f, 300.0f, PreviewNavigation::LeftButton));
    CHECK(wide.pinTile() == pinned);
    CHECK(wide.pointerDown(400.0f, 300.0f, PreviewNavigation::LeftButton));
}
