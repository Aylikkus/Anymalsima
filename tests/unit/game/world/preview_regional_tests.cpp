#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

#include "feature_atlas.hpp"
#include "selector_fixture.hpp"
#include "test.hpp"
#include "world/generation/landforms.hpp"
#include "world/preview/preview_build.hpp"
#include "world/preview/preview_raster.hpp"
#include "world/preview/preview_regional.hpp"
#include "world/preview/preview_surface.hpp"
#include "world/preview/preview_symbols.hpp"

namespace {

using preview_raster::Image;
using preview_regional::Config;
using preview_regional::Placement;
using preview_regional::Source;
using preview_regional::Streamer;
using preview_regional::TileId;
using preview_regional::View;

PreviewCell landCell(float height = 0.55f) {
    PreviewCell cell;
    cell.height = height;
    cell.humidity = 0.3f;
    cell.temperatureC = 12.0f;
    cell.land = int8_t(LandType::PLAINS);
    cell.vegetation = int8_t(VegetationType::GRASS);
    return cell;
}

PreviewCell waterCell(float height = 0.3f) {
    PreviewCell cell;
    cell.height = height;
    cell.humidity = 0.5f;
    cell.temperatureC = 10.0f;
    cell.land = int8_t(LandType::DEEP_WATER);
    cell.flags |= PreviewCell::Wet;
    return cell;
}

PreviewCell canonicalCell(const std::vector<PreviewCell>& cells, int width,
                          int height, int x, int z) {
    const int cx = int(WorldWrap::mod(x, width));
    const int cz = int(WorldWrap::mod(z, height));
    return cells[size_t(cz) * size_t(width) + size_t(cx)];
}

struct Fixture {
    int width = 0;
    int height = 0;
    std::vector<PreviewCell> cells;
    bool wrapZ = true;

    preview_raster::Image build(const Placement& placement) const {
        preview_raster::Request request;
        request.regionsX = width;
        request.regionsZ = height;
        request.wrap = wrapZ ? WorldWrap::fromRegions(width, height)
                             : WorldWrap::fromRegions(width, 0);
        request.x0 = placement.regionX;
        request.z0 = placement.regionZ;
        request.x1 = placement.regionX + placement.regionsW;
        request.z1 = placement.regionZ + placement.regionsH;
        request.pixelWidth = placement.pixelWidth;
        request.pixelHeight = placement.pixelHeight;
        request.outline = true;
        request.samplesPerRegion = 4;
        request.cellAt = [this](int x, int z) {
            return canonicalCell(cells, width, height, x, z);
        };
        return preview_raster::rasterize(request);
    }
};

std::shared_ptr<Fixture> makeFixture(int width, int height, bool wrapZ = true) {
    auto fixture = std::make_shared<Fixture>();
    fixture->width = width;
    fixture->height = height;
    fixture->wrapZ = wrapZ;
    fixture->cells.assign(size_t(width) * size_t(height), landCell());
    return fixture;
}

preview_regional::Builder builderFor(std::shared_ptr<Fixture> fixture) {
    return
        [fixture](const preview_regional::BuildRequest& request, Image& image) {
            image = fixture->build(request.placement);
            return !image.empty();
        };
}

void configure(Streamer& streamer, int regionsPerTile, int pixelsPerRegion,
               size_t budget = 32u << 20) {
    Config config;
    config.async = false;
    config.regionsPerTile = regionsPerTile;
    config.samplesPerRegion = 4;
    config.logicalPixelsPerRegion = pixelsPerRegion;
    config.maxCacheBytes = budget;
    config.prefetchRing = 1;
    streamer.configure(config);
}

bool planCovers(const preview_regional::Plan& plan, double left, double right,
                double top, double bottom) {
    struct Span {
        double from = 0.0;
        double to = 0.0;
    };
    std::vector<Span> xs;
    std::vector<Span> zs;
    for (const auto& placement : plan.visible) {
        xs.push_back(
            {placement.regionX, placement.regionX + placement.regionsW});
        zs.push_back(
            {placement.regionZ, placement.regionZ + placement.regionsH});
    }
    const auto covers = [](std::vector<Span> spans, double from, double to) {
        std::sort(spans.begin(), spans.end(), [](const Span& a, const Span& b) {
            if (a.from != b.from) return a.from < b.from;
            return a.to < b.to;
        });
        double reach = from;
        for (const auto& span : spans) {
            if (span.to <= reach) continue;
            if (span.from > reach + 1e-9) return false;
            reach = std::max(reach, span.to);
            if (reach >= to - 1e-9) return true;
        }
        return reach >= to - 1e-9;
    };
    return covers(xs, left, right) && covers(zs, top, bottom);
}

}  // namespace

TEST(preview_regional_tiles_cover_the_view_across_both_seams) {
    Streamer streamer;
    configure(streamer, 8, 24);
    auto fixture = makeFixture(32, 32);
    streamer.setBuilder(builderFor(fixture));
    streamer.setSource({32, 32, WorldWrap::fromRegions(32, 32), 7});
    CHECK(streamer.requestView(View{0.5, 0.5, 768, 768, 1.0f}));

    const auto& plan = streamer.plan();
    EQUAL(plan.scale, 24, "regional scale");
    // 16 pixels per region on each side of the centre, so a 768-pixel panel
    // covers 32 regions and the seam view touches 5 x 5 tiles of 8 regions.
    EQUAL(int(plan.visible.size()), 25, "seam tile count");
    CHECK(planCovers(plan, -15.5, 16.5, -15.5, 16.5));

    bool sawWrapped = false;
    for (const auto& placement : plan.visible) {
        if (placement.imageTileX == -1 && placement.imageTileZ == -1) {
            EQUAL(int(placement.id.x), 3, "wrapped tile x");
            EQUAL(int(placement.id.z), 3, "wrapped tile z");
            CHECK(std::abs(placement.regionX - (-8.0)) < 1e-9);
            CHECK(std::abs(placement.regionZ - (-8.0)) < 1e-9);
            sawWrapped = true;
        }
        if (placement.imageTileX >= 0 && placement.imageTileX < 4)
            EQUAL(int(placement.id.x), int(placement.imageTileX),
                  "interior tile x");
    }
    CHECK(sawWrapped);

    // A full-period pan reuses the same canonical tiles and moves every
    // placement by exactly one period.
    CHECK(streamer.requestView(View{32.5, 32.5, 768, 768, 1.0f}));
    const auto& shifted = streamer.plan();
    EQUAL(int(shifted.visible.size()), 25, "shifted tile count");
    std::unordered_set<size_t> originalIds;
    for (const auto& placement : plan.visible)
        originalIds.insert(preview_regional::TileIdHash{}(placement.id));
    for (const auto& placement : shifted.visible)
        CHECK(originalIds.count(preview_regional::TileIdHash{}(placement.id)));

    // Wide and tall panels keep square world units: the pixel size of a tile
    // follows its widest and tallest region extent at the same scale.
    CHECK(streamer.requestView(View{4.0, 4.0, 960, 360, 1.0f}));
    const auto& wide = streamer.plan();
    EQUAL(wide.scale, 24, "wide scale");
    for (const auto& placement : wide.visible) {
        EQUAL(placement.pixelWidth, placement.regionsW * wide.scale,
              "wide tile pixels");
        EQUAL(placement.pixelHeight, placement.regionsH * wide.scale,
              "tall tile pixels");
    }

    // A bounded Z world has no tiles above or below the map, while X still
    // wraps at both seams.
    Streamer bounded;
    configure(bounded, 8, 24);
    auto boundedFixture = makeFixture(32, 16, false);
    bounded.setBuilder(builderFor(boundedFixture));
    bounded.setSource({32, 16, WorldWrap::fromRegions(32, 0), 8});
    CHECK(bounded.requestView(View{0.5, 0.5, 768, 768, 1.0f}));
    for (const auto& placement : bounded.plan().visible) {
        CHECK(placement.regionZ >= 0.0);
        CHECK(placement.regionZ + placement.regionsH <= 16.0 + 1e-9);
    }
}

TEST(preview_regional_zoom_narrows_coverage_without_rebuilding_tiles) {
    Streamer streamer;
    configure(streamer, 8, 24);
    auto fixture = makeFixture(32, 32);
    streamer.setBuilder(builderFor(fixture));
    streamer.setSource({32, 32, WorldWrap::fromRegions(32, 32), 7});

    View view{4.0, 4.0, 768, 768, 1.0f};
    view.zoom = 4.0;
    CHECK(streamer.requestView(view));
    const auto& tight = streamer.plan();
    EQUAL(tight.scale, 24, "zoom keeps the base tile scale");
    // At four times the base scale the panel covers eight regions each way.
    CHECK(planCovers(tight, 0.5, 7.5, 0.5, 7.5));
    CHECK(!planCovers(tight, -12.5, 19.5, -12.5, 19.5));
    for (const auto& placement : tight.visible)
        EQUAL(placement.id.scale, 24, "zoomed tile id scale");
    const size_t tightTiles = tight.visible.size();

    // Build the tight view, then zoom out. The same canonical tiles stay
    // cached and the plan grows to cover the base-resolution view.
    CHECK(streamer.pump(32) > 0);
    const TileId cached = streamer.plan().visible.front().id;
    CHECK(streamer.hasTile(cached));

    view.zoom = 1.0;
    CHECK(streamer.requestView(view));
    const auto& wide = streamer.plan();
    EQUAL(wide.scale, 24, "zoom out keeps the base tile scale");
    CHECK(wide.visible.size() > tightTiles);
    CHECK(planCovers(wide, -11.5, 19.5, -11.5, 19.5));
    CHECK(streamer.hasTile(cached));
    for (const auto& placement : wide.visible)
        EQUAL(placement.id.scale, 24, "base tile id scale");
}

TEST(preview_regional_cache_reuses_by_source_scale_and_bounds_bytes) {
    Streamer streamer;
    // 32 x 32 images: 4 KiB RGBA plus two 1 KiB masks. Four such tiles fit in
    // the budget; the prefetch ring has to be evicted first.
    configure(streamer, 4, 8, 48u * 1024u);
    auto fixture = makeFixture(16, 16);
    const auto builder = builderFor(fixture);
    streamer.setBuilder(builder);
    streamer.setSource({16, 16, WorldWrap::fromRegions(16, 16), 11});

    CHECK(streamer.requestView(View{4.0, 4.0, 64, 64, 1.0f}));
    CHECK(streamer.pump(64) > 0);
    auto first = streamer.stats();
    CHECK(first.cacheEntries > 0);
    CHECK(first.cacheBytes <= 48u * 1024u);
    CHECK(first.highWaterBytes <= 48u * 1024u);
    CHECK(first.visibleBuilt > 0);
    CHECK(first.prefetchBuilt > 0);
    CHECK(first.evictions > 0);

    const auto& visible = streamer.plan().visible;
    CHECK(!visible.empty());
    uint64_t serialBefore = 0;
    auto imageBefore = streamer.tile(visible.front().id, &serialBefore);
    CHECK(imageBefore != nullptr);
    uint64_t serialAfter = 0;
    auto imageAfter = streamer.tile(visible.front().id, &serialAfter);
    CHECK(imageBefore.get() == imageAfter.get());
    EQUAL(serialBefore, serialAfter, "cached image serial");

    // The same view is free, and the same canonical tile is reused.
    CHECK(!streamer.requestView(View{4.0, 4.0, 64, 64, 1.0f}));
    EQUAL(streamer.pump(16), 0, "repeat pump");

    // A new UI scale is a different cache key and rebuilds the visible tiles.
    CHECK(streamer.requestView(View{4.0, 4.0, 64, 64, 2.0f}));
    CHECK(streamer.pump(64) > 0);
    EQUAL(streamer.plan().scale, 16, "double-scale pixels per region");
    CHECK(streamer.stats().builtTiles > first.builtTiles);

    // Replacing the generation drops the previous cache before any tile can be
    // shown for the new world.
    streamer.setSource({16, 16, WorldWrap::fromRegions(16, 16), 12});
    EQUAL(streamer.stats().cacheEntries, size_t(0), "source clears cache");
    CHECK(streamer.requestView(View{4.0, 4.0, 64, 64, 1.0f}));
    CHECK(streamer.pump(64) > 0);
}

TEST(preview_regional_publishes_progressive_detail_levels) {
    Streamer streamer;
    Config config;
    config.async = false;
    config.regionsPerTile = 2;
    config.samplesPerRegion = 8;
    config.detailLevels = 3;
    config.logicalPixelsPerRegion = 8;
    config.prefetchRing = 0;
    config.maxCacheBytes = 32u << 20;
    streamer.configure(config);

    struct Built {
        TileId id;
        int level = 0;
        int levelCount = 0;
        int samplesPerRegion = 0;
        int pixelWidth = 0;
    };
    std::vector<Built> built;
    auto fixture = makeFixture(32, 32);
    streamer.setBuilder(
        [fixture, &built](const preview_regional::BuildRequest& request,
                          Image& image) {
            built.push_back({request.placement.id, request.level,
                             request.levelCount, request.samplesPerRegion,
                             request.placement.pixelWidth});
            image = fixture->build(request.placement);
            return !image.empty();
        });
    streamer.setSource({32, 32, WorldWrap::fromRegions(32, 32), 31});
    CHECK(streamer.requestView(View{4.0, 4.0, 56, 56, 1.0f}));

    const auto& visible = streamer.plan().visible;
    CHECK(visible.size() >= 2);
    const size_t tiles = visible.size();
    const TileId first = visible.front().id;
    const int targetWidth = visible.front().pixelWidth;
    const auto levelWidth = [&](int level) {
        const int shift = config.detailLevels - 1 - level;
        const int factor = 1 << shift;
        return std::max(1, (targetWidth + factor / 2) / factor);
    };

    // One tile owns a job and publishes its three passes before the worker
    // claims the next tile: coarse, middle, then fine.
    CHECK(streamer.pump(1) == 1);
    CHECK(!built.empty());
    EQUAL(built.front().level, 0, "first level");
    EQUAL(built.front().levelCount, 3, "three passes");
    EQUAL(built.front().samplesPerRegion, 2, "coarse samples");
    EQUAL(built.front().pixelWidth, levelWidth(0), "coarse width");
    uint64_t serial = 0;
    int level = -1;
    CHECK(streamer.tile(first, &serial, &level) != nullptr);
    EQUAL(level, 0, "first tile publishes the coarse pass");

    CHECK(streamer.pump(1) == 1);
    EQUAL(built.back().level, 1, "middle follows on the same tile");
    CHECK(built.back().id == first);
    auto image = streamer.tile(first, &serial, &level);
    CHECK(image != nullptr);
    EQUAL(level, 1, "first tile publishes the middle pass");
    EQUAL(image->width, levelWidth(1), "middle image size");

    CHECK(streamer.pump(1) == 1);
    EQUAL(built.back().level, 2, "fine pass finishes the tile");
    CHECK(built.back().id == first);
    image = streamer.tile(first, &serial, &level);
    CHECK(image != nullptr);
    EQUAL(level, 2, "first tile publishes the fine pass");
    EQUAL(image->width, targetWidth, "fine image size");

    // Only after the first tile is complete does the worker take the next one.
    CHECK(streamer.pump(1) == 1);
    EQUAL(built.back().level, 0, "next tile starts coarse");
    CHECK(built.back().id == visible[1].id);

    CHECK(streamer.pump(int(tiles) * 3 - 4) == int(tiles) * 3 - 4);
    for (size_t i = 0; i + 2 < built.size(); i += 3) {
        CHECK(built[i].id == built[i + 1].id);
        CHECK(built[i].id == built[i + 2].id);
        EQUAL(built[i].level, 0, "tile coarse");
        EQUAL(built[i + 1].level, 1, "tile middle");
        EQUAL(built[i + 2].level, 2, "tile fine");
    }
    for (const auto& placement : visible) {
        const auto finalImage = streamer.tile(placement.id, &serial, &level);
        CHECK(finalImage != nullptr);
        EQUAL(level, 2, "every tile finishes all passes");
        EQUAL(finalImage->width, placement.pixelWidth, "fine image size");
        CHECK(streamer.tileAtLevel(placement.id, 2) != nullptr);
    }
    EQUAL(streamer.detailLevels(), 3, "pass count");
}

TEST(preview_regional_visible_precedes_prefetch_and_reversal_reorders) {
    Streamer streamer;
    configure(streamer, 4, 8);
    auto fixture = makeFixture(32, 32);
    std::vector<std::pair<bool, double>> built;
    streamer.setBuilder(
        [fixture, &built](const preview_regional::BuildRequest& r,
                          Image& image) {
            built.push_back({r.placement.prefetch, r.placement.regionX});
            image = fixture->build(r.placement);
            return !image.empty();
        });
    streamer.setSource({32, 32, WorldWrap::fromRegions(32, 32), 21});

    CHECK(streamer.requestView(View{8.0, 8.0, 64, 64, 1.0f}));
    const auto& plan = streamer.plan();
    CHECK(!plan.visible.empty());
    CHECK(!plan.prefetch.empty());
    for (const auto& placement : plan.prefetch) CHECK(placement.prefetch);

    // Visible tiles are built first, even when the budget is exhausted before
    // a single prefetched tile.
    built.clear();
    EQUAL(streamer.pump(int(plan.visible.size())), int(plan.visible.size()),
          "visible pump");
    CHECK(built.size() == plan.visible.size());
    for (const auto& entry : built) CHECK(!entry.first);

    // The remaining ring is built afterwards.
    built.clear();
    CHECK(streamer.pump(64) > 0);
    for (const auto& entry : built) CHECK(entry.first);

    // Move east, then reverse west. After each change the first built tile
    // belongs to the new visible set and the prefetch ring leads the way.
    CHECK(streamer.requestView(View{20.0, 8.0, 64, 64, 1.0f}));
    const auto& east = streamer.plan();
    double eastVisibleRight = -1e9;
    for (const auto& placement : east.visible)
        eastVisibleRight =
            std::max(eastVisibleRight, placement.regionX + placement.regionsW);
    CHECK(!east.prefetch.empty());
    CHECK(east.prefetch.front().regionX >= eastVisibleRight - 1e-9);

    built.clear();
    EQUAL(streamer.pump(1), 1, "east lead tile");
    CHECK(!built.empty());
    CHECK(!built.front().first);

    CHECK(streamer.requestView(View{-12.0, 8.0, 64, 64, 1.0f}));
    const auto& west = streamer.plan();
    double westVisibleLeft = 1e9;
    for (const auto& placement : west.visible)
        westVisibleLeft = std::min(westVisibleLeft, placement.regionX);
    CHECK(!west.prefetch.empty());
    CHECK(west.prefetch.front().regionX <= westVisibleLeft + 1e-9);

    built.clear();
    EQUAL(streamer.pump(1), 1, "west lead tile");
    CHECK(!built.empty());
    CHECK(!built.front().first);
}

TEST(preview_regional_samples_interpolate_a_continuous_coast) {
    constexpr int regions = 4;
    constexpr int pixels = 128;
    std::vector<PreviewCell> cells(size_t(regions) * regions, landCell());
    for (int z = 0; z < regions; ++z) {
        cells[size_t(z) * regions + 0] = waterCell();
        cells[size_t(z) * regions + 1] = waterCell();
    }
    const auto cellAt = [&](int x, int z) {
        return canonicalCell(cells, regions, regions, x, z);
    };
    const auto makeRequest = [&](double x0, double z0, double x1, double z1,
                                 int width, int height, bool outline) {
        preview_raster::Request request;
        request.regionsX = regions;
        request.regionsZ = regions;
        request.wrap = WorldWrap::fromRegions(regions, regions);
        request.x0 = x0;
        request.z0 = z0;
        request.x1 = x1;
        request.z1 = z1;
        request.pixelWidth = width;
        request.pixelHeight = height;
        request.samplesPerRegion = 4;
        request.outline = outline;
        request.cellAt = cellAt;
        request.tileAt = [](int64_t x, int64_t z) {
            preview_raster::TileSample sample;
            sample.wet = x < 2 * WorldWrap::RegionSize;
            sample.groundY = SEA_LEVEL_Y - 4;
            sample.waterSurfaceY = sample.wet ? sample.groundY + 5 : -1;
            (void)z;
            return sample;
        };
        return request;
    };

    const Image full = preview_raster::rasterize(
        makeRequest(0, 0, regions, regions, pixels, pixels, true));
    CHECK(!full.empty());

    // Every row crosses the bank at the same display column. The 4 x 4 exact
    // samples put the shoreline at the middle of the region instead of a
    // 32-tile staircase.
    int expectedEdge = -1;
    for (int y = 0; y < pixels; ++y) {
        int edge = -1;
        for (int x = 1; x < pixels; ++x) {
            const bool before = full.wet[size_t(y) * pixels + x - 1] != 0;
            const bool after = full.wet[size_t(y) * pixels + x] != 0;
            if (before != after) {
                edge = x;
                break;
            }
        }
        CHECK(edge >= 0);
        if (expectedEdge < 0) expectedEdge = edge;
        CHECK(std::abs(edge - expectedEdge) <= 1);
    }
    CHECK(std::abs(expectedEdge - pixels / 2) <= 2);

    // Open water keeps the blue palette. The land side of a mixed pixel is
    // weighted only by dry samples, so no beige beach flecks appear inside the
    // water.
    for (int y = 0; y < pixels; y += 7) {
        for (int x = 2; x < expectedEdge - 3; ++x) {
            const size_t index = size_t(y) * pixels + size_t(x);
            CHECK(full.rgba[index * 4 + 2] > full.rgba[index * 4 + 0] + 20);
        }
    }

    // Quadrant tiles agree with the full render at every pixel, including the
    // shared internal edges. The sample lattice is anchored to world zero, and
    // the outline asks the same lattice about neighbours outside the tile.
    constexpr int half = pixels / 2;
    for (int q = 0; q < 4; ++q) {
        const int qx = q % 2;
        const int qz = q / 2;
        const Image tile = preview_raster::rasterize(
            makeRequest(qx * 2.0, qz * 2.0, qx * 2.0 + 2.0, qz * 2.0 + 2.0,
                        half, half, true));
        CHECK(!tile.empty());
        for (int y = 0; y < half; ++y) {
            for (int x = 0; x < half; ++x) {
                const size_t fullIndex =
                    size_t(qz * half + y) * pixels + size_t(qx * half + x);
                const size_t tileIndex = size_t(y) * half + size_t(x);
                for (int channel = 0; channel < 4; ++channel) {
                    const int a = full.rgba[fullIndex * 4 + channel];
                    const int b = tile.rgba[tileIndex * 4 + channel];
                    CHECK(std::abs(a - b) <= 1);
                }
                EQUAL(tile.wet[tileIndex], full.wet[fullIndex],
                      "tile water mask");
            }
        }
    }
}

TEST(preview_regional_narrow_rivers_stay_readable) {
    constexpr int regions = 8;
    constexpr int pixels = 192;
    std::vector<PreviewCell> cells(size_t(regions) * regions, landCell());
    const auto cellAt = [&](int x, int z) {
        return canonicalCell(cells, regions, regions, x, z);
    };

    preview_symbols::Data data;
    // Two nearby reaches and one mouth. The 32-tile probe lattice never sees
    // these four-tile channels, so only the verified vector pass can draw them.
    const double y0 = 2.5 * WorldWrap::RegionSize;
    const double y1 = 4.5 * WorldWrap::RegionSize;
    preview_symbols::RiverPath upper;
    upper.points = {{0.0f, float(y0), 4.0f},
                    {float(regions * WorldWrap::RegionSize), float(y0), 4.0f}};
    preview_symbols::RiverPath lower;
    lower.points = {{0.0f, float(y1), 4.0f},
                    {float(regions * WorldWrap::RegionSize), float(y1), 4.0f}};
    data.rivers.push_back(upper);
    data.rivers.push_back(lower);

    preview_raster::Request request;
    request.regionsX = regions;
    request.regionsZ = regions;
    request.wrap = WorldWrap::fromRegions(regions, regions);
    request.x0 = 0.0;
    request.z0 = 0.0;
    request.x1 = regions;
    request.z1 = regions;
    request.pixelWidth = pixels;
    request.pixelHeight = pixels;
    request.samplesPerRegion = 4;
    request.outline = false;
    request.drawSymbols = true;
    request.overheadSymbols = true;
    request.minimumRiverPixels = 1.25;
    request.featureSeed = 90;
    request.symbols = &data;
    request.cellAt = cellAt;

    const Image image = preview_raster::rasterize(request);
    CHECK(!image.empty());

    const double pixelsPerRegion = double(pixels) / regions;
    const int upperY =
        int(std::lround(y0 / WorldWrap::RegionSize * pixelsPerRegion));
    const int lowerY =
        int(std::lround(y1 / WorldWrap::RegionSize * pixelsPerRegion));
    const int middleY = (upperY + lowerY) / 2;
    const auto blue = [&](int x, int y) {
        const size_t index = size_t(y) * pixels + size_t(x);
        return image.rgba[index * 4 + 2] > image.rgba[index * 4 + 0] + 10;
    };
    bool upperStroke = false;
    bool lowerStroke = false;
    bool landBetween = true;
    for (int x = 4; x < pixels - 4; ++x) {
        if (blue(x, upperY)) upperStroke = true;
        if (blue(x, lowerY)) lowerStroke = true;
        if (blue(x, middleY)) landBetween = false;
    }
    CHECK(upperStroke);
    CHECK(lowerStroke);
    CHECK(landBetween);

    // The stroke keeps a minimum readable width instead of fading below one
    // pixel at the regional scale.
    int width = 0;
    for (int y = upperY - 4; y <= upperY + 4; ++y)
        if (blue(pixels / 2, y)) ++width;
    CHECK(width >= 2);
}

TEST(preview_regional_overhead_marks_center_on_terrain) {
    constexpr int regions = 12;
    constexpr int pixels = 288;
    std::vector<PreviewCell> cells(size_t(regions) * regions, landCell(0.6f));
    PreviewCell volcano = landCell(0.6f);
    volcano.features = uint32_t(FeatureMask::VOLCANO);
    volcano.landHeightM = 420;
    cells[size_t(6) * regions + 6] = volcano;
    const auto cellAt = [&](int x, int z) {
        return canonicalCell(cells, regions, regions, x, z);
    };

    const auto render = [&](bool overhead) {
        preview_raster::Request request;
        request.regionsX = regions;
        request.regionsZ = regions;
        request.wrap = WorldWrap::fromRegions(regions, regions);
        request.x0 = 0.0;
        request.z0 = 0.0;
        request.x1 = regions;
        request.z1 = regions;
        request.pixelWidth = pixels;
        request.pixelHeight = pixels;
        request.samplesPerRegion = 4;
        request.outline = false;
        request.drawSymbols = true;
        request.overheadSymbols = overhead;
        request.featureSeed = 90;
        request.cellAt = cellAt;
        request.presentation = test::volcanoPresentation();
        request.featureContext = test::selectorContext(WorldShape::Torus, 90);
        return preview_raster::rasterize(request);
    };
    const Image angled = render(false);
    const Image overhead = render(true);
    CHECK(!angled.empty());
    CHECK(!overhead.empty());

    landforms::VolcanoOwner owner;
    CHECK(landforms::volcanoOwnerForCell(6, 6, 420, 90, owner,
                                         test::selectorProbe()));
    const double scale = double(pixels) / regions;
    const int cx =
        int(std::lround(owner.centerX / WorldWrap::RegionSize * scale));
    const int cy =
        int(std::lround(owner.centerZ / WorldWrap::RegionSize * scale));
    // The overhead cone puts its dark caldera on the owner centre. The atlas
    // silhouette instead rises as a two-facet peak, so its centre pixel is the
    // lighter rock body.
    const auto sumAt = [&](const Image& image) {
        const size_t index = size_t(cy) * pixels + size_t(cx);
        return image.rgba[index * 4 + 0] + image.rgba[index * 4 + 1] +
               image.rgba[index * 4 + 2];
    };
    CHECK(sumAt(overhead) + 60 < sumAt(angled));
}

TEST(preview_regional_dense_samples_round_lakes_without_beach_flecks) {
    constexpr int regions = 8;
    constexpr int pixelsPerRegion = 24;
    constexpr int pixels = regions * pixelsPerRegion;
    constexpr double lakeX = 4.0;
    constexpr double lakeZ = 4.0;
    constexpr double lakeRadius = 2.6;

    std::vector<PreviewCell> cells(size_t(regions) * regions, landCell());
    const auto cellAt = [&](int x, int z) {
        return canonicalCell(cells, regions, regions, x, z);
    };
    preview_raster::Request request;
    request.regionsX = regions;
    request.regionsZ = regions;
    request.wrap = WorldWrap::fromRegions(regions, regions);
    request.x0 = 0.0;
    request.z0 = 0.0;
    request.x1 = regions;
    request.z1 = regions;
    request.pixelWidth = pixels;
    request.pixelHeight = pixels;
    request.samplesPerRegion = 12;
    request.outline = true;
    request.cellAt = cellAt;
    // The exact shoreline is a smooth circle inside otherwise dry regions.
    request.tileAt = [](int64_t x, int64_t z) {
        preview_raster::TileSample sample;
        const double tx = double(x) / WorldWrap::RegionSize;
        const double tz = double(z) / WorldWrap::RegionSize;
        const double dx = tx - lakeX;
        const double dz = tz - lakeZ;
        sample.wet = dx * dx + dz * dz < lakeRadius * lakeRadius;
        sample.groundY = SEA_LEVEL_Y - 4;
        sample.waterSurfaceY = sample.wet ? sample.groundY + 5 : -1;
        return sample;
    };

    const Image image = preview_raster::rasterize(request);
    CHECK(!image.empty());

    // Sample the shoreline radius at sixteen directions. Dense probes make it
    // a round lake rather than a 32-tile octagon.
    double minimumEdge = 1e9;
    double maximumEdge = 0.0;
    for (int step = 0; step < 16; ++step) {
        const double angle = step * 3.14159265358979323846 / 8.0;
        const double dx = std::cos(angle);
        const double dz = std::sin(angle);
        double edge = 0.0;
        for (double r = 0.4; r < 4.0; r += 0.05) {
            const int x = int(std::lround((lakeX + dx * r) * pixelsPerRegion));
            const int y = int(std::lround((lakeZ + dz * r) * pixelsPerRegion));
            if (x < 0 || y < 0 || x >= pixels || y >= pixels) break;
            if (image.wet[size_t(y) * pixels + size_t(x)] == 0) {
                edge = r;
                break;
            }
        }
        CHECK(edge > 0.0);
        minimumEdge = std::min(minimumEdge, edge);
        maximumEdge = std::max(maximumEdge, edge);
    }
    CHECK(maximumEdge - minimumEdge < 0.45);

    // The shore transition is water/land palette only. No sample's dry-water
    // classification leaks a yellow beach fleck into the lake.
    for (int y = 0; y < pixels; ++y) {
        for (int x = 0; x < pixels; ++x) {
            const size_t index = size_t(y) * pixels + size_t(x);
            const int r = image.rgba[index * 4 + 0];
            const int g = image.rgba[index * 4 + 1];
            const int b = image.rgba[index * 4 + 2];
            if (r > b + 24 && g > b + 10)
                throw std::runtime_error("yellow beach fleck at " +
                                         std::to_string(x) + ", " +
                                         std::to_string(y));
        }
    }
}

TEST(preview_regional_blurs_biome_boundaries) {
    constexpr int regions = 8;
    constexpr int pixelsPerRegion = 24;
    constexpr int pixels = regions * pixelsPerRegion;
    std::vector<PreviewCell> cells(size_t(regions) * regions, landCell());
    for (int z = 0; z < regions; ++z) {
        for (int x = 4; x < regions; ++x) {
            PreviewCell& sand = cells[size_t(z) * regions + size_t(x)];
            sand.vegetation = int8_t(VegetationType::NONE);
            sand.features = uint32_t(FeatureMask::DESERT_DUNES);
        }
    }
    const auto cellAt = [&](int x, int z) {
        return canonicalCell(cells, regions, regions, x, z);
    };
    preview_raster::Request request;
    request.regionsX = regions;
    request.regionsZ = regions;
    request.wrap = WorldWrap::fromRegions(regions, regions);
    request.x0 = 0.0;
    request.z0 = 0.0;
    request.x1 = regions;
    request.z1 = regions;
    request.pixelWidth = pixels;
    request.pixelHeight = pixels;
    request.samplesPerRegion = pixelsPerRegion / 2;
    request.outline = false;
    request.cellAt = cellAt;
    const Image image = preview_raster::rasterize(request);
    CHECK(!image.empty());

    const int boundary = 4 * pixelsPerRegion;
    int blended = 0;
    for (int y = 0; y < pixels; ++y) {
        for (int x = boundary - 12; x < boundary + 12; ++x) {
            const size_t index = size_t(y) * pixels + size_t(x);
            const int r = image.rgba[index * 4 + 0];
            const int g = image.rgba[index * 4 + 1];
            const int b = image.rgba[index * 4 + 2];
            const bool forestTone = std::abs(r - 46) < 12 &&
                                    std::abs(g - 96) < 12 &&
                                    std::abs(b - 48) < 12;
            const bool sandTone = std::abs(r - 214) < 12 &&
                                  std::abs(g - 193) < 12 &&
                                  std::abs(b - 138) < 12;
            if (!forestTone && !sandTone) ++blended;
        }
    }
    // A hard region seam would leave only a pixel or two of interpolation;
    // the blur spreads the forest/sand transition over a visible band.
    CHECK(blended > pixels * 8);
}

TEST(preview_regional_partial_tiles_cover_repeated_world_seams) {
    Streamer streamer;
    configure(streamer, 8, 24);
    streamer.setSource({19, 21, WorldWrap::fromRegions(19, 21), 1});

    CHECK(streamer.requestView({38.5, -20.5, 480, 480, 1.f}));
    CHECK(planCovers(streamer.plan(), 28.5, 48.5, -30.5, -10.5));
    CHECK(streamer.requestView({-37.5, 42.5, 480, 480, 1.f}));
    CHECK(planCovers(streamer.plan(), -47.5, -27.5, 32.5, 52.5));
}

TEST(preview_regional_workers_claim_distinct_visible_tiles) {
    using namespace std::chrono_literals;
    std::mutex mutex;
    std::condition_variable wake;
    std::vector<TileId> started;
    bool release = false;
    Streamer streamer;
    Config config;
    config.workers = 2;
    config.prefetchRing = 0;
    streamer.configure(config);
    streamer.setBuilder([&](const auto& build, Image& image) {
        {
            std::unique_lock lock(mutex);
            started.push_back(build.placement.id);
            wake.notify_all();
            if (!wake.wait_for(lock, 2s, [&] { return release; })) return false;
        }
        image.width = image.height = 1;
        image.rgba = {0, 0, 0, 255};
        return true;
    });
    streamer.setSource({32, 32, WorldWrap::fromRegions(32, 32), 1});

    // Two copies of the same canonical tile are visible across the seam.
    streamer.requestView({4, 4, 33 * 24, 8 * 24, 1.f});
    bool distinct = false;
    {
        std::unique_lock lock(mutex);
        const bool ready =
            wake.wait_for(lock, 2s, [&] { return started.size() >= 2; });
        distinct = ready && started[0] != started[1];
        release = true;
    }
    wake.notify_all();
    CHECK(distinct);
}

TEST(preview_regional_backdrop_gutters_match_at_wrapped_seam) {
    auto stage = std::make_shared<PreviewStage>();
    stage->width = 16;
    stage->height = 8;
    for (int z = 0; z < stage->height; ++z)
        for (int x = 0; x < stage->width; ++x)
            stage->cells.push_back(x < 4 ? waterCell()
                                         : landCell(.55f + .01f * x));

    preview_build::RegionalInput input;
    input.stage = stage;
    const auto build = [&](int regionX) {
        preview_regional::BuildRequest request;
        request.placement.id.scale = 8;
        request.placement.regionX = regionX;
        request.placement.sourceRegionX = double(int(regionX) % stage->width);
        request.placement.regionsW = request.placement.regionsH = 8;
        request.placement.pixelWidth = request.placement.pixelHeight = 64;
        Image image;
        CHECK(preview_build::buildRegionalBackdrop(input, request, image));
        EQUAL(image.width, 66, "backdrop gutters");
        return image;
    };
    const auto left = build(8);
    const auto right = build(16);
    const auto wrapped = build(0);
    CHECK(right.rgba == wrapped.rgba);
    for (int row = 1; row <= 64; ++row) {
        const auto a = left.rgba.begin() + (row * left.width + 64) * 4;
        const auto b = right.rgba.begin() + row * right.width * 4;
        CHECK(std::equal(a, a + 8, b));
    }
}

TEST(preview_regional_detail_spirals_clockwise_from_view_center) {
    Streamer streamer;
    Config config;
    config.async = false;
    config.logicalPixelsPerRegion = 8;
    config.regionsPerTile = 2;
    config.clockwiseVisible = true;
    streamer.configure(config);
    streamer.setBuilder(builderFor(makeFixture(32, 32)));
    streamer.setSource({32, 32, WorldWrap::fromRegions(32, 32), 1});

    const auto checkOrder = [&](int x, int z) {
        const auto& visible = streamer.plan().visible;
        const std::array<std::pair<int, int>, 9> ring = {{{0, 0},
                                                          {0, -1},
                                                          {1, -1},
                                                          {1, 0},
                                                          {1, 1},
                                                          {0, 1},
                                                          {-1, 1},
                                                          {-1, 0},
                                                          {-1, -1}}};
        CHECK(visible.size() >= ring.size());
        for (size_t i = 0; i < ring.size(); ++i) {
            EQUAL(visible[i].imageTileX, x + ring[i].first, "clockwise X");
            EQUAL(visible[i].imageTileZ, z + ring[i].second, "clockwise Z");
        }
    };
    CHECK(streamer.requestView({1, 1, 56, 56, 1.f}));
    checkOrder(0, 0);
    const auto initial = streamer.plan().visible.front().id;
    CHECK(streamer.pump(1) == 1);
    CHECK(streamer.hasTile(initial));

    CHECK(streamer.requestView({5, 1, 56, 56, 1.f}));
    checkOrder(2, 0);
    CHECK(streamer.hasTile(initial));
    CHECK(streamer.pump(1) == 1);
    CHECK(streamer.hasTile(streamer.plan().visible.front().id));
}

TEST(preview_regional_center_prioritizes_visible_detail_across_the_wrap) {
    Streamer streamer;
    Config config;
    config.async = false;
    config.regionsPerTile = 2;
    config.logicalPixelsPerRegion = 8;
    config.clockwiseVisible = true;
    streamer.configure(config);
    streamer.setBuilder(builderFor(makeFixture(32, 32)));
    streamer.setSource({32, 32, WorldWrap::fromRegions(32, 32), 1});

    View view{1, 1, 56, 56, 1.f};
    CHECK(streamer.requestView(view));
    const auto center = streamer.plan().visible.front().id;
    CHECK(streamer.pump(1) == 1);
    EQUAL(center.x, int64_t(0), "initial center X");
    EQUAL(center.z, int64_t(0), "initial center Z");
    CHECK(!streamer.requestView(view));
    view.centerRegionX = view.centerRegionZ = -0.5;
    CHECK(streamer.requestView(view));
    const auto& first = streamer.plan().visible.front();
    EQUAL(first.imageTileX, int64_t(-1), "unwrapped X");
    EQUAL(first.imageTileZ, int64_t(-1), "unwrapped Z");
    EQUAL(first.id.x, int64_t(15), "canonical X");
    EQUAL(first.id.z, int64_t(15), "canonical Z");
    CHECK(streamer.pump(1) == 1);
    CHECK(streamer.hasTile(first.id));
    CHECK(streamer.hasTile(center));

    view.centerRegionX = view.centerRegionZ = 1;
    CHECK(streamer.requestView(view));
    CHECK(streamer.plan().visible.front().id == center);
}

TEST(preview_regional_uses_flat_deep_ocean_and_samples_shallow_water) {
    auto cell = waterCell();
    cell.landHeightM = SEA_LEVEL_Y - 110;
    cell.temperatureC = 30.f;
    size_t probes = 0;
    float depth = 2.f;
    const preview_surface::Source surface{
        .column =
            [&](int, int) {
                ++probes;
                GeneratedSurfaceSample sample;
                sample.height = SEA_LEVEL_Y - depth;
                sample.waterDepth = depth;
                return sample;
            },
        .fineTerrain = {},
        .swatch = {},
    };
    preview_raster::Request request;
    request.regionsX = request.regionsZ = 32;
    request.wrap = WorldWrap::fromRegions(32, 32);
    request.x0 = request.z0 = 15;
    request.x1 = request.z1 = 17;
    request.pixelWidth = request.pixelHeight = 48;
    request.samplesPerRegion = 8;
    request.regionalView = true;
    request.surface = &surface;
    request.cellAt = [&](int, int) { return cell; };
    const auto deep = preview_surface::rasterize(request);
    CHECK(!deep.empty());
    EQUAL(probes, size_t(0), "deep ocean bypasses terrain probes");

    cell.land = int8_t(LandType::SHORE);
    const auto shore = preview_surface::rasterize(request);
    CHECK(!shore.empty());
    CHECK(probes > 0);
    depth = 14.f;
    const auto water = preview_surface::rasterize(request);
    CHECK(!water.empty());
    CHECK(shore.rgba[1] > water.rgba[1] && water.rgba[1] > deep.rgba[1]);
    CHECK(shore.rgba[1] - deep.rgba[1] < 28);
}

TEST(preview_regional_sphere_unfolds_infinite_blocks) {
    Streamer streamer;
    Config config;
    config.async = false;
    config.logicalPixelsPerRegion = 8;
    config.regionsPerTile = 2;
    streamer.configure(config);
    streamer.setBuilder([](const preview_regional::BuildRequest& request,
                           Image& image) {
        image.width = request.placement.pixelWidth;
        image.height = request.placement.pixelHeight;
        image.rgba.assign(size_t(image.width) * size_t(image.height) * 4, 255);
        image.wet.assign(size_t(image.width) * size_t(image.height), 0);
        image.families.assign(size_t(image.width) * size_t(image.height), 0);
        return true;
    });
    // The preview supplies a bounded wrap; the sphere flag unfolds the square
    // into the signed chart anyway.
    streamer.setSource({4, 4, WorldWrap{}, 1, true});

    CHECK(streamer.requestView(View{3.0, 2.0, 128, 128, 1.0f}));
    const auto& visible = streamer.plan().visible;
    const auto find = [&](int64_t imageTileX,
                          int64_t imageTileZ) -> const Placement* {
        for (const auto& placement : visible)
            if (placement.imageTileX == imageTileX &&
                placement.imageTileZ == imageTileZ)
                return &placement;
        return nullptr;
    };

    // Tile 2 is the first signed tile of the next block: it reflects and
    // rotates to canonical tile 1.
    const Placement* east = find(2, 0);
    CHECK(east != nullptr);
    EQUAL(east->id.x, 1, "east canonical tile");
    EQUAL(east->id.z, 1, "east canonical row");
    EQUAL(east->sourceRegionX, 2.0, "east source window");
    EQUAL(east->sourceRegionZ, 2.0, "east source row");
    EQUAL(east->regionX, 4.0, "east display window");
    CHECK(east->rotated);

    // Tile 3 reflects to canonical tile 0, still rotated.
    const Placement* further = find(3, 0);
    CHECK(further != nullptr);
    EQUAL(further->id.x, 0, "further canonical tile");
    EQUAL(further->sourceRegionX, 0.0, "further source window");
    EQUAL(further->regionX, 6.0, "further display window");
    CHECK(further->rotated);

    // Two blocks out is identity again.
    const Placement* repeat = find(4, 0);
    CHECK(repeat != nullptr);
    EQUAL(repeat->id.x, 0, "repeat canonical tile");
    EQUAL(repeat->id.z, 0, "repeat canonical row");
    EQUAL(repeat->regionX, 8.0, "repeat display window");
    CHECK(!repeat->rotated);

    // The block before the atlas reflects the other way.
    const Placement* west = find(-1, 0);
    CHECK(west != nullptr);
    EQUAL(west->id.x, 0, "west canonical tile");
    EQUAL(west->sourceRegionX, 0.0, "west source window");
    EQUAL(west->regionX, -2.0, "west display window");
    CHECK(west->rotated);

    // A real build consumes the canonical window, not the displayed one.
    CHECK(streamer.pump(8) > 0);
}

TEST(preview_build_sphere_reflected_tile_uses_the_canonical_window) {
    auto stage = std::make_shared<PreviewStage>();
    stage->width = 8;
    stage->height = 8;
    stage->shape = WorldShape::SphereOctahedral;
    for (int z = 0; z < stage->height; ++z) {
        for (int x = 0; x < stage->width; ++x) {
            PreviewCell cell = landCell(.45f + .03f * float(x));
            cell.humidity = .2f + .06f * float(z);
            cell.vegetation = x >= 4 ? int8_t(VegetationType::FOREST)
                                     : int8_t(VegetationType::GRASS);
            stage->cells.push_back(cell);
        }
    }
    preview_build::RegionalInput input;
    input.stage = stage;

    const auto build = [&](double displayX, double sourceX) {
        preview_regional::BuildRequest request;
        request.placement.id.scale = 8;
        request.placement.regionX = displayX;
        request.placement.sourceRegionX = sourceX;
        request.placement.regionsW = request.placement.regionsH = 2;
        request.placement.pixelWidth = request.placement.pixelHeight = 16;
        request.samplesPerRegion = 8;
        Image image;
        CHECK(preview_build::buildRegionalTile(input, request, image));
        return image;
    };

    // A reflected block displays the same canonical window further out; the
    // builder must sample the canonical region, not the displayed one.
    const Image reflected = build(4.0, 2.0);
    const Image canonical = build(2.0, 2.0);
    const Image displayed = build(4.0, 4.0);
    CHECK(reflected.rgba == canonical.rgba);
    CHECK(reflected.rgba != displayed.rgba);
}
