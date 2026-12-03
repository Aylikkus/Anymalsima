#include <cmath>
#include <vector>

#include "test.hpp"
#include "world/preview/preview_transform.hpp"

namespace {
constexpr double Tolerance = 1e-5;

void checkClose(double actual, double expected, const std::string& context,
                const char* file, int line) {
    if (std::abs(actual - expected) <= Tolerance) return;
    std::ostringstream message;
    message << file << ':' << line << ": " << context << ": expected "
            << expected << ", actual " << actual;
    throw std::runtime_error(message.str());
}

struct WorldSize {
    const char* name;
    int width;
    int height;
};

void checkFitRoundTrip(const WorldSize& size, Rect panel, float margin) {
    const auto transform = PreviewTransform::fitWorld(
        panel, margin, double(size.width), double(size.height));
    CHECK(transform.valid());
    CHECK(transform.fitted());

    const Rect draw = transform.drawRect();
    const double availableWidth = double(panel.width) - 2.0 * margin;
    const double availableHeight = double(panel.height) - 2.0 * margin;
    const double expectedScale =
        std::min(availableWidth / size.width, availableHeight / size.height);
    checkClose(transform.pixelsPerUnit(), expectedScale,
               std::string(size.name) + " fit scale", __FILE__, __LINE__);

    // The fitted rectangle is centred with at least the requested margin.
    checkClose(
        draw.x -
            (panel.x + double(panel.width) * 0.5 - double(draw.width) * 0.5),
        0.0, std::string(size.name) + " horizontal centre", __FILE__, __LINE__);
    checkClose(
        draw.y -
            (panel.y + double(panel.height) * 0.5 - double(draw.height) * 0.5),
        0.0, std::string(size.name) + " vertical centre", __FILE__, __LINE__);
    CHECK(draw.x >= panel.x + margin - float(Tolerance));
    CHECK(draw.y >= panel.y + margin - float(Tolerance));
    CHECK(draw.x + draw.width <=
          panel.x + panel.width - margin + float(Tolerance));
    CHECK(draw.y + draw.height <=
          panel.y + panel.height - margin + float(Tolerance));

    // Every region/tile centre survives a round trip.
    const std::vector<int> columns{0, 1, size.width / 2, size.width - 1};
    const std::vector<int> rows{0, 1, size.height / 2, size.height - 1};
    for (const int x : columns) {
        for (const int z : rows) {
            const Vec2 screen = transform.toScreen(x + 0.5, z + 0.5);
            const auto unit = transform.unitAt(screen.x, screen.y);
            CHECK(unit.has_value());
            EQUAL(unit->x, x, std::string(size.name) + " centre x");
            EQUAL(unit->y, z, std::string(size.name) + " centre z");

            // The drawn cell rectangle and the hit-test cell agree.
            const Rect cell = transform.toScreenRect(x, z);
            checkClose(cell.width, transform.pixelsPerUnit(), "cell width",
                       __FILE__, __LINE__);
            checkClose(cell.height, transform.pixelsPerUnit(), "cell height",
                       __FILE__, __LINE__);
            const auto drawn = transform.unitAt(cell.x + 0.01f, cell.y + 0.01f);
            CHECK(drawn.has_value());
            EQUAL(drawn->x, x, std::string(size.name) + " drawn x");
            EQUAL(drawn->y, z, std::string(size.name) + " drawn z");
        }
    }

    // Corner pixels select the corner cells, including the exclusive far
    // edges.
    const float epsilon = 0.25f;
    const auto topLeft = transform.unitAt(draw.x + epsilon, draw.y + epsilon);
    CHECK(topLeft.has_value());
    EQUAL(topLeft->x, 0, "top-left column");
    EQUAL(topLeft->y, 0, "top-left row");

    const auto bottomRight = transform.unitAt(draw.x + draw.width - epsilon,
                                              draw.y + draw.height - epsilon);
    CHECK(bottomRight.has_value());
    EQUAL(bottomRight->x, size.width - 1, "bottom-right column");
    EQUAL(bottomRight->y, size.height - 1, "bottom-right row");

    // Right and bottom edges are exclusive.
    CHECK(!transform.unitAt(draw.x + draw.width, draw.y + draw.height * 0.5f));
    CHECK(!transform.unitAt(draw.x + draw.width * 0.5f, draw.y + draw.height));

    // A click just outside each margin has no target.
    const float outside = std::max(0.5f, margin * 0.5f);
    CHECK(!transform.unitAt(draw.x - outside, draw.y + draw.height * 0.5f));
    CHECK(!transform.unitAt(draw.x + draw.width + outside,
                            draw.y + draw.height * 0.5f));
    CHECK(!transform.unitAt(draw.x + draw.width * 0.5f, draw.y - outside));
    CHECK(!transform.unitAt(draw.x + draw.width * 0.5f,
                            draw.y + draw.height + outside));
}

void checkCanonicalWrapping(const WorldWrap& wrap, int regionsX, int regionsZ) {
    // Regression fixture for step 1's coordinate contract: a view centred on
    // region 0,0, one period wide in each direction.
    const Rect panel{0, 0, 512, 512};
    const auto transform = PreviewTransform::centered(
        panel, 0.0, 0.0, 32.0, double(regionsX), double(regionsZ));

    // Centre maps to the top-left region cell; negative columns wrap to the
    // far side of each axis.
    const Vec2 center = transform.toScreen(0.0, 0.0);
    auto unit = transform.canonicalRegionAt(center.x, center.y, wrap);
    CHECK(unit.has_value());
    EQUAL(unit->x, 0, "centred region x");
    EQUAL(unit->y, 0, "centred region z");

    const Vec2 negative = transform.toScreen(-0.5, -0.5);
    unit = transform.canonicalRegionAt(negative.x, negative.y, wrap);
    CHECK(unit.has_value());
    EQUAL(unit->x, regionsX - 1, "negative region x wraps");
    EQUAL(unit->y, regionsZ - 1, "negative region z wraps");

    // One full period away lands on the same canonical column.
    const Vec2 period = transform.toScreen(regionsX - 0.5, regionsZ - 0.5);
    unit = transform.canonicalRegionAt(period.x, period.y, wrap);
    CHECK(unit.has_value());
    EQUAL(unit->x, regionsX - 1, "period region x");
    EQUAL(unit->y, regionsZ - 1, "period region z");

    // Diagonal seam crossing: one step beyond the same corner.
    const Vec2 diagonal = transform.toScreen(-1.5, -1.5);
    unit = transform.canonicalRegionAt(diagonal.x, diagonal.y, wrap);
    CHECK(unit.has_value());
    EQUAL(unit->x, (regionsX - 2 + regionsX) % regionsX, "diagonal region x");
    EQUAL(unit->y, (regionsZ - 2 + regionsZ) % regionsZ, "diagonal region z");

    // Terrain-tile units are the same contract at 128 tiles per region.
    const auto tiles = PreviewTransform::centered(
        panel, 0.0, 0.0, 1.0, double(wrap.tiles), double(wrap.depth));
    const Vec2 tileCorner = tiles.toScreen(-0.5, -0.5);
    const auto tile = tiles.canonicalTileAt(tileCorner.x, tileCorner.y, wrap);
    CHECK(tile.has_value());
    EQUAL(tile->x, int(wrap.tiles - 1), "negative tile x wraps");
    EQUAL(tile->y, int(wrap.depth - 1), "negative tile z wraps");
}
}  // namespace

TEST(preview_transform_fit_roundtrip) {
    const std::vector<WorldSize> sizes{
        {"square", 512, 512}, {"wide", 640, 320}, {"tall", 320, 640}};
    for (const auto& size : sizes) {
        checkFitRoundTrip(size, Rect{0, 0, 1280, 720}, 16.0f);
        // A translated panel and a high-DPI drawable use the same mapping.
        checkFitRoundTrip(size, Rect{80, 45, 1280, 720}, 16.0f);
        checkFitRoundTrip(size, Rect{0, 0, 2560, 1440}, 32.0f);
    }

    // A panel too small for the margins has no target.
    const auto empty =
        PreviewTransform::fitWorld(Rect{0, 0, 20, 20}, 16.0f, 512, 512);
    CHECK(!empty.valid());
    CHECK(!empty.unitAt(10, 10).has_value());
}

TEST(preview_transform_high_dpi_matches_logical) {
    const Rect logical{100, 50, 1280, 720};
    const Rect highDpi{200, 100, 2560, 1440};
    const auto a = PreviewTransform::fitWorld(logical, 16.0f, 512, 512);
    const auto b = PreviewTransform::fitWorld(highDpi, 32.0f, 512, 512);
    CHECK(a.valid());
    CHECK(b.valid());
    checkClose(b.pixelsPerUnit(), a.pixelsPerUnit() * 2.0, "2x scale", __FILE__,
               __LINE__);

    for (const int x : {0, 100, 511}) {
        for (const int z : {0, 250, 511}) {
            const Vec2 la = a.toScreen(x + 0.5, z + 0.5);
            const Vec2 hb = b.toScreen(x + 0.5, z + 0.5);
            checkClose(hb.x, la.x * 2.0, "high-DPI x", __FILE__, __LINE__);
            checkClose(hb.y, la.y * 2.0, "high-DPI y", __FILE__, __LINE__);
        }
    }
}

TEST(preview_transform_canonical_axes) {
    checkCanonicalWrapping(WorldWrap::fromRegions(4, 4), 4, 4);
    checkCanonicalWrapping(WorldWrap::fromRegions(3, 5), 3, 5);

    // A world saved before Z wrapping keeps Z bounded while X wraps.
    const WorldWrap bounded = WorldWrap::fromRegions(4);
    CHECK(!bounded.wrapsZ());
    const Rect panel{0, 0, 256, 256};
    const auto transform =
        PreviewTransform::centered(panel, 0.0, 0.0, 32.0, 4, 4);
    const Vec2 behindX = transform.toScreen(-0.5, 0.5);
    auto region = transform.canonicalRegionAt(behindX.x, behindX.y, bounded);
    CHECK(region.has_value());
    EQUAL(region->x, 3, "bounded world wraps x");
    EQUAL(region->y, 0, "bounded world keeps z");

    const Vec2 behindZ = transform.toScreen(0.5, -0.5);
    CHECK(!transform.canonicalRegionAt(behindZ.x, behindZ.y, bounded)
               .has_value());

    // The tile-unit view uses the same bounded rule.
    const auto tiles =
        PreviewTransform::centered(panel, 0.0, 0.0, 1.0, 512, 512);
    const Vec2 tileBehindZ = tiles.toScreen(0.5, -0.5);
    CHECK(!tiles.canonicalTileAt(tileBehindZ.x, tileBehindZ.y, bounded)
               .has_value());
}

TEST(preview_transform_regional_center_stays_unwrapped) {
    constexpr int regions = 8;
    constexpr int period = regions;
    const Rect panel{40, 30, 320, 240};
    // Centre just before the seam. The centre and mapping stay unwrapped.
    const auto transform = PreviewTransform::centered(
        panel, double(period) - 2.5, 3.25, 12.0, regions, regions);
    CHECK(!transform.fitted());
    checkClose(transform.centerX(), period - 2.5, "unwrapped centre x",
               __FILE__, __LINE__);
    checkClose(transform.centerZ(), 3.25, "unwrapped centre z", __FILE__,
               __LINE__);

    const Vec2 centre =
        transform.toScreen(transform.centerX(), transform.centerZ());
    checkClose(centre.x, 200.0, "centre screen x", __FILE__, __LINE__);
    checkClose(centre.y, 150.0, "centre screen y", __FILE__, __LINE__);

    const auto under = transform.canonicalRegionAt(
        centre.x, centre.y, WorldWrap::fromRegions(regions, regions));
    CHECK(under.has_value());
    EQUAL(under->x, period - 3, "floored centre x");
    EQUAL(under->y, 3, "floored centre z");

    // Moving the centre by one full period does not change canonical columns.
    const auto moved =
        PreviewTransform::centered(panel, transform.centerX() - period,
                                   transform.centerZ(), 12.0, regions, regions);
    for (const float x : {60.0f, 200.0f, 340.0f}) {
        for (const float y : {50.0f, 150.0f, 250.0f}) {
            if (!transform.contains(x, y)) continue;
            const auto before = transform.canonicalRegionAt(
                x, y, WorldWrap::fromRegions(regions, regions));
            const auto after = moved.canonicalRegionAt(
                x, y, WorldWrap::fromRegions(regions, regions));
            CHECK(before.has_value());
            CHECK(after.has_value());
            EQUAL(before->x, after->x, "one period x");
            EQUAL(before->y, after->y, "one period z");
        }
    }

    // Points outside the panel have no target in a regional view.
    CHECK(!transform.unitAt(panel.x - 1.0f, 150.0f).has_value());
    CHECK(!transform.unitAt(panel.x + panel.width, 150.0f).has_value());
}
