#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include "items/rock.hpp"
#include "test.hpp"
#include "test_assets.hpp"
#include "world/generation/landforms.hpp"
#include "world/generation/surface_sampler.hpp"
#include "world/generation/world_generator.hpp"
#include "world/preview/preview_raster.hpp"
#include "world/preview/preview_symbols.hpp"

namespace {

using preview_raster::Image;
using preview_raster::Request;
using preview_raster::TileSample;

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

void expectPixelNear(const Image& image, int x, int y, const Color& expected,
                     int tolerance, const char* context) {
    const size_t index = size_t(y) * image.width + x;
    for (int channel = 0; channel < 3; ++channel) {
        const int actual = image.rgba[index * 4 + channel];
        const int target = channel == 0   ? expected.r
                           : channel == 1 ? expected.g
                                          : expected.b;
        const std::string where =
            std::string(context) + " channel " + std::to_string(channel);
        if (std::abs(actual - target) > tolerance)
            throw std::runtime_error(where + " differs by " +
                                     std::to_string(actual - target));
    }
}

Color pixelColor(const Image& image, int x, int y) {
    const size_t index = size_t(y) * image.width + x;
    return {image.rgba[index * 4 + 0], image.rgba[index * 4 + 1],
            image.rgba[index * 4 + 2], image.rgba[index * 4 + 3]};
}

struct PixelCount {
    int changed = 0;
    double centerX = 0.0;
    double centerY = 0.0;
};

// Counts pixels in a box that differ from one flat base colour, and their
// centroid. Used to prove a symbol landed on a world anchor.
PixelCount countChanged(const Image& image, int x0, int y0, int x1, int y1,
                        const Color& base, int tolerance) {
    PixelCount out;
    x0 = std::max(x0, 0);
    y0 = std::max(y0, 0);
    x1 = std::min(x1, image.width - 1);
    y1 = std::min(y1, image.height - 1);
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x) {
            const Color pixel = pixelColor(image, x, y);
            if (std::abs(pixel.r - base.r) <= tolerance &&
                std::abs(pixel.g - base.g) <= tolerance &&
                std::abs(pixel.b - base.b) <= tolerance)
                continue;
            ++out.changed;
            out.centerX += x;
            out.centerY += y;
        }
    if (out.changed) {
        out.centerX /= out.changed;
        out.centerY /= out.changed;
    }
    return out;
}

PreviewCell cellAtCanonical(const std::vector<PreviewCell>& cells, int width,
                            int height, int x, int z) {
    const int cx = int(WorldWrap::mod(x, width));
    const int cz = int(WorldWrap::mod(z, height));
    return cells[size_t(cz) * size_t(width) + size_t(cx)];
}

Request makeRequest(int regionsX, int regionsZ, double x0, double z0, double x1,
                    double z1, int pixelWidth, int pixelHeight,
                    std::function<PreviewCell(int, int)> cellAt) {
    Request request;
    request.regionsX = regionsX;
    request.regionsZ = regionsZ;
    request.wrap = WorldWrap::fromRegions(regionsX, regionsZ);
    request.x0 = x0;
    request.z0 = z0;
    request.x1 = x1;
    request.z1 = z1;
    request.pixelWidth = pixelWidth;
    request.pixelHeight = pixelHeight;
    request.maxRefinedPixels = 0;
    request.refineSamplesPerAxis = 3;
    request.outline = false;
    request.cellAt = std::move(cellAt);
    return request;
}

TileSample sampleTile(const std::function<bool(int64_t, int64_t)>& wetAt,
                      int64_t x, int64_t z) {
    TileSample sample;
    sample.wet = wetAt(x, z);
    sample.groundY = SEA_LEVEL_Y - 4;
    sample.waterSurfaceY = sample.wet ? sample.groundY + 6 : -1;
    return sample;
}

}  // namespace

TEST(preview_raster_matches_tiled_assembly) {
    constexpr int width = 12;
    constexpr int height = 10;
    std::vector<PreviewCell> cells(size_t(width) * height);
    for (int z = 0; z < height; ++z) {
        for (int x = 0; x < width; ++x) {
            PreviewCell& cell = cells[size_t(z) * width + x];
            const bool wet = ((x * 7 + z * 13 + (x * z) % 5) % 11) < 4;
            cell = wet ? waterCell(0.22f + 0.04f * float((x + z) % 6))
                       : landCell(0.5f + 0.04f * float((x * 3 + z) % 9));
            if (!wet && ((x + z) % 5) == 0) {
                cell.land = int8_t(LandType::DEPRESSION);
                cell.height = 0.24f;
                cell.vegetation = int8_t(VegetationType::NONE);
            }
            if (!wet && ((x * 2 + z) % 7) == 0)
                cell.vegetation = int8_t(VegetationType::FOREST);
        }
    }
    const auto cellAt = [&](int x, int z) {
        return cellAtCanonical(cells, width, height, x, z);
    };

    const Request full =
        makeRequest(width, height, 0, 0, width, height, 96, 80, cellAt);
    const Image fullImage = preview_raster::rasterize(full);
    CHECK(!fullImage.empty());

    const Image left = preview_raster::rasterize(
        makeRequest(width, height, 0, 0, 6, height, 48, 80, cellAt));
    const Image right = preview_raster::rasterize(
        makeRequest(width, height, 6, 0, width, height, 48, 80, cellAt));
    CHECK(!left.empty());
    CHECK(!right.empty());

    for (int y = 0; y < 80; ++y) {
        for (int x = 0; x < 48; ++x) {
            expectPixelNear(left, x, y,
                            {fullImage.rgba[(size_t(y) * 96 + x) * 4 + 0],
                             fullImage.rgba[(size_t(y) * 96 + x) * 4 + 1],
                             fullImage.rgba[(size_t(y) * 96 + x) * 4 + 2], 255},
                            1, "left half");
            const size_t fullX = size_t(x + 48);
            expectPixelNear(
                right, x, y,
                {fullImage.rgba[(size_t(y) * 96 + fullX) * 4 + 0],
                 fullImage.rgba[(size_t(y) * 96 + fullX) * 4 + 1],
                 fullImage.rgba[(size_t(y) * 96 + fullX) * 4 + 2], 255},
                1, "right half");
        }
    }

    // A footprint crossing the seam agrees with the same world started half
    // a period earlier.
    const Image shifted = preview_raster::rasterize(
        makeRequest(width, height, -6, 0, 6, height, 96, 80, cellAt));
    CHECK(!shifted.empty());
    for (int y = 0; y < 80; ++y) {
        for (int x = 0; x < 96; ++x) {
            const int sourceX = (x + 48) % 96;
            expectPixelNear(
                shifted, x, y,
                {fullImage.rgba[(size_t(y) * 96 + sourceX) * 4 + 0],
                 fullImage.rgba[(size_t(y) * 96 + sourceX) * 4 + 1],
                 fullImage.rgba[(size_t(y) * 96 + sourceX) * 4 + 2], 255},
                1, "seam shift");
        }
    }
}

TEST(preview_raster_refines_feature_areas) {
    constexpr int width = 8;
    constexpr int height = 6;
    std::vector<PreviewCell> cells(size_t(width) * height, landCell());
    for (int z = 0; z < height; ++z) {
        PreviewCell& lake = cells[size_t(z) * width + 2];
        lake.features = uint32_t(FeatureMask::LAKE);
    }
    const auto cellAt = [&](int x, int z) {
        return cellAtCanonical(cells, width, height, x, z);
    };

    Request request =
        makeRequest(width, height, 0, 0, width, height, 128, 96, cellAt);
    request.refineSamplesPerAxis = 3;
    request.maxRefinedPixels = 100000;
    // The lake occupies the first half of region 2.
    const int64_t lakeStart = int64_t(2) * WorldWrap::RegionSize;
    const int64_t lakeEnd = lakeStart + WorldWrap::RegionSize / 2;
    request.tileAt = [&](int64_t x, int64_t z) {
        (void)z;
        return sampleTile(
            [&](int64_t tx, int64_t tz) {
                (void)tz;
                return tx >= lakeStart && tx < lakeEnd;
            },
            x, z);
    };
    request.outline = false;

    const Image image = preview_raster::rasterize(request);
    CHECK(!image.empty());

    const int regionPixelX = 2 * 16;
    for (int y = 0; y < 96; ++y) {
        for (int column = 0; column < 16; ++column) {
            const int px = regionPixelX + column;
            const bool wet = image.wet[size_t(y) * image.width + px] != 0;
            EQUAL(wet, column < 8, "lake half");
            if (column < 8)
                expectPixelNear(image, px, y, preview_raster::waterColor(6), 2,
                                "lake water");
            else
                expectPixelNear(image, px, y,
                                preview_raster::surfaceColor(
                                    preview_raster::SurfaceFamily::Grass),
                                2, "lake bank");
        }
    }
}

TEST(preview_raster_keeps_dry_depressions_dry) {
    constexpr int width = 4;
    constexpr int height = 4;
    std::vector<PreviewCell> cells(size_t(width) * height);
    for (auto& cell : cells) {
        cell = landCell(0.28f);
        cell.land = int8_t(LandType::DEPRESSION);
        cell.vegetation = int8_t(VegetationType::NONE);
    }
    const auto cellAt = [&](int x, int z) {
        return cellAtCanonical(cells, width, height, x, z);
    };

    Request request =
        makeRequest(width, height, 0, 0, width, height, 64, 64, cellAt);
    request.maxRefinedPixels = 100000;
    request.tileAt = [](int64_t x, int64_t z) {
        TileSample sample;
        sample.wet = true;
        sample.groundY = 0;
        sample.waterSurfaceY = 10;
        (void)x;
        (void)z;
        return sample;
    };

    const Image image = preview_raster::rasterize(request);
    CHECK(!image.empty());
    for (uint8_t wet : image.wet) EQUAL(wet, uint8_t(0), "depression water");
    expectPixelNear(
        image, 32, 32,
        preview_raster::surfaceColor(preview_raster::SurfaceFamily::DryBasin),
        2, "dry basin");
}

TEST(preview_raster_outlines_water_land_boundary) {
    constexpr int width = 4;
    constexpr int height = 4;
    std::vector<PreviewCell> cells(size_t(width) * height, landCell());
    PreviewCell water = waterCell(0.55f);
    water.land = int8_t(LandType::DEEP_WATER);
    for (int z = 0; z < height; ++z) cells[size_t(z) * width + 1] = water;
    const auto cellAt = [&](int x, int z) {
        return cellAtCanonical(cells, width, height, x, z);
    };

    Request request =
        makeRequest(width, height, 0, 0, width, height, 32, 32, cellAt);
    request.outline = true;
    const Image image = preview_raster::rasterize(request);
    CHECK(!image.empty());

    const Color land =
        preview_raster::surfaceColor(preview_raster::SurfaceFamily::Grass);
    const Color deep =
        preview_raster::surfaceColor(preview_raster::SurfaceFamily::DeepWater);
    // Interior land keeps the flat palette colour.
    expectPixelNear(image, 4, 16, land, 0, "interior land");
    // The land pixel beside the shore is darkened by the outline.
    const size_t landEdge = size_t(16) * 32 + 7;
    const int landSum = image.rgba[landEdge * 4] +
                        image.rgba[landEdge * 4 + 1] +
                        image.rgba[landEdge * 4 + 2];
    CHECK(landSum < land.r + land.g + land.b);
    // The water pixel beside the shore is darkened by its outline.
    const size_t waterEdge = size_t(16) * 32 + 8;
    expectPixelNear(image, 8, 16, deep, 12, "water edge");
    const int waterSum = image.rgba[waterEdge * 4] +
                         image.rgba[waterEdge * 4 + 1] +
                         image.rgba[waterEdge * 4 + 2];
    CHECK(waterSum <= deep.r + deep.g + deep.b);
}

TEST(preview_raster_keeps_published_water_when_exact_mask_is_missing) {
    constexpr int width = 2;
    constexpr int height = 2;
    std::vector<PreviewCell> cells(size_t(width) * height);
    for (auto& cell : cells) {
        cell = waterCell(0.3f);
        cell.features = uint32_t(FeatureMask::LAKE);
    }
    const auto cellAt = [&](int x, int z) {
        return cellAtCanonical(cells, width, height, x, z);
    };

    Request request =
        makeRequest(width, height, 0, 0, width, height, 16, 16, cellAt);
    request.maxRefinedPixels = 1000;
    // The published region map says water; an uncached exact mask must not
    // erase it.
    request.tileAt = [](int64_t x, int64_t z) {
        (void)x;
        (void)z;
        return TileSample{};
    };
    const Image image = preview_raster::rasterize(request);
    CHECK(!image.empty());
    for (uint8_t wet : image.wet) EQUAL(wet, uint8_t(1), "published water");
}

TEST(preview_raster_generated_shores_match_exact_columns) {
    test::Assets assets;
    auto settings = WorldGenSettings::fromSeed(90);
    settings.width = 8;
    settings.height = 8;
    // Generation and SurfaceSampler both need a base rock for continental,
    // transitional and oceanic crust; the synthetic fixture ships one.
    {
        auto templateRock = assets.getStorage<Rock>().get(1);
        std::vector<Rock> rocks;
        auto make = [&](uint8_t id, const char* name, RockType category,
                        const char* block) {
            Rock rock = templateRock;
            rock.id = id;
            rock.name = name;
            rock.block_name = block;
            rock.category = category;
            rock.placement.allowed_land.clear();
            rock.placement.allowed_crust.clear();
            rock.placement.allow_underwater = true;
            rock.placement.weight = 1.f;
            rock.properties.porosity = .40f;
            rock.properties.permeability = .10f;
            rock.transforms.clear();
            rocks.push_back(std::move(rock));
        };
        make(1, "baseline_sedimentary", RockType::SEDIMENTARY, "block1");
        make(2, "baseline_intrusive", RockType::IGNEOUS_INTRUSIVE, "block2");
        make(3, "baseline_extrusive", RockType::IGNEOUS_EXTRUSIVE, "block3");
        assets.setData<Rock>(std::move(rocks));
    }

    WorldGenerator generator;
    const World world =
        generator.generate(settings, &assets, [] { return false; });
    CHECK(!world.regions.empty());
    CHECK(world.hydrology != nullptr);

    SurfaceSampler sampler(world, assets, nullptr, nullptr,
                           SurfaceSampler::WaterDetail::Preview);

    // Prefer a lake or river region that is not the majority water: the
    // exact sampler can then prove both wet and dry columns inside it.
    int testX = -1;
    int testZ = -1;
    int fallbackX = -1;
    int fallbackZ = -1;
    const WorldWrap wrap = world.wrap();
    for (int z = 0; z < world.height; ++z) {
        for (int x = 0; x < world.width; ++x) {
            const Region& region =
                world.regions[size_t(z) * size_t(world.width) + size_t(x)];
            const bool feature = region.hasFeature(FeatureMask::LAKE) ||
                                 region.hasFeature(FeatureMask::OASIS) ||
                                 region.hasFeature(FeatureMask::SWAMP) ||
                                 region.hasFeature(FeatureMask::MARSH);
            if (!feature) continue;
            if (fallbackX < 0) {
                fallbackX = x;
                fallbackZ = z;
            }
            const bool majorWater =
                world.previewWater[size_t(z) * size_t(world.width) +
                                   size_t(x)] != 0;
            if (!majorWater) {
                testX = x;
                testZ = z;
                break;
            }
        }
        if (testX >= 0) break;
    }
    if (testX < 0 && fallbackX >= 0) {
        testX = fallbackX;
        testZ = fallbackZ;
    }
    if (testX < 0) {
        // No lake or river in this world: fall back to any water/land edge.
        for (int z = 0; z < world.height && testX < 0; ++z) {
            for (int x = 0; x < world.width && testX < 0; ++x) {
                const bool wet =
                    world.previewWater[size_t(z) * world.width + size_t(x)] !=
                    0;
                for (const auto [dx, dz] :
                     {std::pair{1, 0}, std::pair{-1, 0}, std::pair{0, 1},
                      std::pair{0, -1}}) {
                    const int nx = int(wrap.wrapRegion(x + dx));
                    const int nz = int(wrap.wrapRegionZ(z + dz));
                    const bool neighbourWet =
                        world.previewWater[size_t(nz) * world.width +
                                           size_t(nx)] != 0;
                    if (neighbourWet != wet) {
                        testX = x;
                        testZ = z;
                        break;
                    }
                }
            }
        }
    }
    CHECK(testX >= 0);

    constexpr int pixelSize = 32;
    const auto cellAt = [&world](int x, int z) {
        PreviewCell cell;
        const Region& region =
            world.regions[size_t(z) * size_t(world.width) + size_t(x)];
        cell.height = region.height;
        cell.humidity = region.humidity;
        cell.temperatureC = region.temperature_c;
        cell.landHeightSeaM = region.land_height_sea_m;
        cell.features = uint32_t(region.features);
        cell.biome = int8_t(region.biome);
        cell.land = int8_t(region.land);
        cell.vegetation = int8_t(region.vegetation);
        cell.riverFlow = int8_t(region.river.flow);
        cell.riverStrength = region.river.strength;
        const size_t index = size_t(z) * size_t(world.width) + size_t(x);
        const bool wet = world.previewWater.size() == world.regions.size()
                             ? world.previewWater[index] != 0
                             : region.land == LandType::DEEP_WATER ||
                                   region.land == LandType::WATER ||
                                   region.land == LandType::SHORE;
        if (wet) cell.flags |= PreviewCell::Wet;
        return cell;
    };

    Request request = makeRequest(8, 8, testX, testZ, testX + 1, testZ + 1,
                                  pixelSize, pixelSize, cellAt);
    request.refineSamplesPerAxis = 3;
    request.refineAll = true;
    request.maxRefinedPixels = pixelSize * pixelSize;
    request.tileAt = [&sampler](int64_t x, int64_t z) {
        TileSample sample;
        const auto water = sampler.waterAt(int(x), int(z));
        sample.wet = water.wet();
        sample.waterSurfaceY = water.wet() ? water.surfaceY : -1;
        sample.groundY = sampler.groundBed(int(x), int(z));
        return sample;
    };

    const Image image = preview_raster::rasterize(request);
    CHECK(!image.empty());

    constexpr int samples = 3;
    const double pixelsPerTile = double(pixelSize) / WorldWrap::RegionSize;
    bool sawWater = false;
    bool sawLand = false;
    bool sawMixed = false;
    for (int py = 0; py < pixelSize; ++py) {
        for (int px = 0; px < pixelSize; ++px) {
            const double tileX0 = double(testX * WorldWrap::RegionSize) +
                                  double(px) / pixelsPerTile;
            const double tileX1 = double(testX * WorldWrap::RegionSize) +
                                  double(px + 1) / pixelsPerTile;
            const double tileZ0 = double(testZ * WorldWrap::RegionSize) +
                                  double(py) / pixelsPerTile;
            const double tileZ1 = double(testZ * WorldWrap::RegionSize) +
                                  double(py + 1) / pixelsPerTile;
            int wetSamples = 0;
            for (int sy = 0; sy < samples; ++sy) {
                const double fz = (double(sy) + 0.5) / samples;
                const int64_t tz =
                    int64_t(std::floor(tileZ0 + fz * (tileZ1 - tileZ0)));
                for (int sx = 0; sx < samples; ++sx) {
                    const double fx = (double(sx) + 0.5) / samples;
                    const int64_t tx =
                        int64_t(std::floor(tileX0 + fx * (tileX1 - tileX0)));
                    if (sampler
                            .waterAt(int(wrap.wrapTile(tx)),
                                     int(wrap.wrapTileZ(tz)))
                            .wet())
                        ++wetSamples;
                }
            }
            const size_t index = size_t(py) * image.width + px;
            if (wetSamples == 0) {
                EQUAL(image.wet[index], uint8_t(0), "exact dry column");
                sawLand = true;
            } else if (wetSamples == samples * samples) {
                EQUAL(image.wet[index], uint8_t(1), "exact wet column");
                sawWater = true;
            } else {
                sawMixed = true;
            }
        }
    }
    CHECK(sawLand);
    CHECK(sawWater);
    CHECK(sawMixed);
}

TEST(preview_rivers_project_and_fade_with_scale) {
    using preview_symbols::riverCoverage;
    using preview_symbols::riverWidthPixels;

    // The handoff's worked example: a 16-tile reach on a 768-pixel atlas.
    const double visible = riverWidthPixels(16.0f, 768.0 / 128.0);
    const double omitted = riverWidthPixels(16.0f, 768.0 / 2048.0);
    CHECK(std::abs(visible - 0.75) < 1e-9);
    CHECK(std::abs(omitted - 0.046875) < 1e-9);
    CHECK(riverCoverage(visible) > 0.0);
    CHECK(riverCoverage(omitted) == 0.0);
    CHECK(riverCoverage(riverWidthPixels(4.0f, 768.0 / 128.0)) == 0.0);

    // Spans of one reach join into a continuous polyline, and a span pair
    // across the X seam stays continuous instead of jumping a whole period.
    const std::array<preview_symbols::RiverSegmentInput, 2> joined{
        preview_symbols::RiverSegmentInput{0, 0, 128, 0, 2.0f, 2.0f, 7},
        preview_symbols::RiverSegmentInput{128, 0, 256, 0, 2.0f, 2.0f, 7}};
    const auto joinedPath =
        preview_symbols::stitchRiverPaths(joined, WorldWrap::fromRegions(4, 4));
    CHECK(joinedPath.size() == 1);
    CHECK(joinedPath[0].points.size() == 3);
    CHECK(joinedPath[0].points[2].x == 256.0f);
    CHECK(joinedPath[0].points[2].width == 4.0f);

    const std::array<preview_symbols::RiverSegmentInput, 2> seam{
        preview_symbols::RiverSegmentInput{510, 0, 512, 0, 1.0f, 1.0f, 9},
        preview_symbols::RiverSegmentInput{0, 0, 2, 0, 1.0f, 1.0f, 9}};
    const auto seamPath =
        preview_symbols::stitchRiverPaths(seam, WorldWrap::fromRegions(4, 4));
    CHECK(seamPath.size() == 1);
    CHECK(seamPath[0].points.size() == 3);
    CHECK(seamPath[0].points[2].x == 514.0f);

    const PreviewCell land = landCell();
    const auto cellAt = [land](int, int) { return land; };
    preview_symbols::Data data;
    preview_symbols::RiverPath path;
    path.reach = 1;
    path.points = {{128.0f * 64.0f, 128.0f * 64.0f, 16.0f},
                   {128.0f * 65.0f, 128.0f * 64.0f, 16.0f}};
    data.rivers.push_back(path);

    const auto render = [&](int regions) {
        Request request = makeRequest(regions, regions, 0, 0, regions, regions,
                                      768, 768, cellAt);
        request.outline = false;
        request.drawSymbols = true;
        request.symbols = &data;
        request.featureSeed = 90;
        return preview_raster::rasterize(request);
    };

    // 128 regions at 768 pixels: 6 pixels per region, so the reach is a
    // visible subpixel stroke blended into the land.
    const Image dense = render(128);
    CHECK(!dense.empty());
    bool riverStroke = false;
    for (int y = 382; y <= 387; ++y)
        for (int x = 384; x <= 390; ++x) {
            const Color pixel = pixelColor(dense, x, y);
            if (pixel.b > pixel.r + 10) riverStroke = true;
        }
    CHECK(riverStroke);

    // The same reach on a full 2048-region atlas projects below the cutoff
    // and leaves the land untouched.
    const Image sparse = render(2048);
    CHECK(!sparse.empty());
    const Color omittedPixel = pixelColor(sparse, 24, 24);
    const Color base =
        preview_raster::surfaceColor(preview_raster::SurfaceFamily::Grass);
    CHECK(std::abs(omittedPixel.r - base.r) <= 2);
    CHECK(std::abs(omittedPixel.g - base.g) <= 2);
    CHECK(std::abs(omittedPixel.b - base.b) <= 2);
}

TEST(preview_symbols_anchor_to_terrain_and_avoid_water) {
    constexpr int regions = 16;
    constexpr int pixels = 512;
    std::vector<PreviewCell> cells(size_t(regions) * regions, landCell(0.6f));
    for (int z = 0; z < regions; ++z) {
        // One dry volcano and one strait that also carries the flag: the
        // strait's cone must be suppressed instead of bridging the water.
        PreviewCell& dryVolcano = cells[size_t(z) * regions + 6];
        dryVolcano.features = uint32_t(FeatureMask::VOLCANO);
        dryVolcano.landHeightM = 420;
        PreviewCell& wet = cells[size_t(z) * regions + 10];
        wet = waterCell(0.35f);
        wet.features = uint32_t(FeatureMask::VOLCANO);
        wet.landHeightM = 420;
    }
    const auto cellAt = [&](int x, int z) {
        return cellAtCanonical(cells, regions, regions, x, z);
    };

    Request request = makeRequest(regions, regions, 0, 0, regions, regions,
                                  pixels, pixels, cellAt);
    request.outline = false;
    request.drawSymbols = true;
    request.featureSeed = 90;
    const Image image = preview_raster::rasterize(request);
    CHECK(!image.empty());

    landforms::VolcanoOwner owner;
    CHECK(landforms::volcanoOwnerForCell(6, 6, 420, 90, owner));
    const double scale = double(pixels) / regions;
    const int cx =
        int(std::lround(owner.centerX / WorldWrap::RegionSize * scale));
    const int cy =
        int(std::lround(owner.centerZ / WorldWrap::RegionSize * scale));
    const Color grass =
        preview_raster::surfaceColor(preview_raster::SurfaceFamily::Grass);
    const PixelCount dry =
        countChanged(image, cx - 22, cy - 22, cx + 22, cy + 22, grass, 3);
    CHECK(dry.changed > 20);
    // The symbol's centroid stays on the generated summit, not on the
    // surrounding region centre.
    CHECK(std::abs(dry.centerX - cx) < 4.0);
    CHECK(std::abs(dry.centerY - cy) < 4.0);

    const int straitX0 = 10 * pixels / regions + 2;
    const int straitX1 = 11 * pixels / regions - 2;
    const int straitY0 = 6 * pixels / regions + 2;
    const int straitY1 = 7 * pixels / regions - 2;
    for (int y = straitY0; y <= straitY1; ++y)
        for (int x = straitX0; x <= straitX1; ++x) {
            CHECK(image.wet[size_t(y) * image.width + size_t(x)] != 0);
            const Color pixel = pixelColor(image, x, y);
            // The wet column keeps the water palette; no cone was drawn over
            // the strait.
            CHECK(pixel.b > pixel.r);
        }
}

TEST(preview_landmark_trees_share_a_large_generic_symbol) {
    constexpr int regions = 32;
    constexpr int pixels = 768;
    const PreviewCell land = landCell(0.6f);
    const auto cellAt = [land](int, int) { return land; };
    preview_symbols::Data data;
    data.landmarkTrees.push_back({128.0 * 8.0, 128.0 * 16.0, 900.0f});
    data.landmarkTrees.push_back({128.0 * 24.0, 128.0 * 16.0, 100.0f});

    Request request = makeRequest(regions, regions, 0, 0, regions, regions,
                                  pixels, pixels, cellAt);
    request.outline = false;
    request.drawSymbols = true;
    request.symbols = &data;
    request.featureSeed = 90;
    const Image image = preview_raster::rasterize(request);
    CHECK(!image.empty());

    // The elder's crown reads as a large silhouette, and the same generic
    // mark scales with the species radius instead of being scattered dots.
    const Color grass =
        preview_raster::surfaceColor(preview_raster::SurfaceFamily::Grass);
    const int bigX = int(8.5 / regions * pixels);
    const int bigY = int(16.5 / regions * pixels);
    const int smallX = int(24.5 / regions * pixels);
    const int smallY = int(16.5 / regions * pixels);
    const PixelCount big = countChanged(image, bigX - 80, bigY - 110, bigX + 80,
                                        bigY + 40, grass, 3);
    const PixelCount small = countChanged(image, smallX - 45, smallY - 55,
                                          smallX + 45, smallY + 25, grass, 3);
    CHECK(big.changed > 800);
    CHECK(small.changed > 60);
    CHECK(big.changed > small.changed);

    // A second render at half the frame keeps the same world anchor and the
    // same generic silhouette, scaled with the projected radius.
    Request half = request;
    half.pixelWidth = pixels / 2;
    half.pixelHeight = pixels / 2;
    const Image shrunk = preview_raster::rasterize(half);
    CHECK(!shrunk.empty());
    const int halfSmallX = smallX / 2;
    const int halfSmallY = smallY / 2;
    const PixelCount stable =
        countChanged(shrunk, halfSmallX - 24, halfSmallY - 28, halfSmallX + 24,
                     halfSmallY + 14, grass, 3);
    CHECK(stable.changed > 30);
    CHECK(std::abs(stable.centerX - small.centerX / 2.0) < 3.0);
    CHECK(std::abs(stable.centerY - small.centerY / 2.0) < 4.0);
}

TEST(preview_wetlands_and_ice_draw_readable_marks) {
    constexpr int regions = 8;
    constexpr int pixels = 512;
    std::vector<PreviewCell> cells(size_t(regions) * regions, landCell(0.6f));
    PreviewCell marsh = landCell(0.55f);
    marsh.features = uint32_t(FeatureMask::MARSH);
    cells[size_t(2) * regions + 2] = marsh;
    PreviewCell swamp = landCell(0.55f);
    swamp.features = uint32_t(FeatureMask::SWAMP);
    cells[size_t(2) * regions + 4] = swamp;
    PreviewCell seaIce = waterCell(0.3f);
    seaIce.features = uint32_t(FeatureMask::SEA_ICE);
    cells[size_t(1) * regions + 1] = seaIce;
    PreviewCell iceSheet = landCell(0.55f);
    iceSheet.features = uint32_t(FeatureMask::ICE_SHEET);
    iceSheet.temperatureC = -20.0f;
    cells[size_t(1) * regions + 5] = iceSheet;
    PreviewCell snowyPeak = landCell(0.92f);
    snowyPeak.land = int8_t(LandType::PEAK);
    snowyPeak.temperatureC = -18.0f;
    snowyPeak.humidity = 0.8f;
    cells[size_t(6) * regions + 6] = snowyPeak;

    const auto cellAt = [&](int x, int z) {
        return cellAtCanonical(cells, regions, regions, x, z);
    };
    Request request = makeRequest(regions, regions, 0, 0, regions, regions,
                                  pixels, pixels, cellAt);
    request.outline = false;
    request.drawSymbols = true;
    request.featureSeed = 90;
    const Image image = preview_raster::rasterize(request);
    CHECK(!image.empty());

    const auto regionRect = [&](int rx, int rz, int inset) {
        return std::array<int, 4>{rx * pixels / regions + inset,
                                  rz * pixels / regions + inset,
                                  (rx + 1) * pixels / regions - inset,
                                  (rz + 1) * pixels / regions - inset};
    };

    // Sea ice carries at least one dark crack over the pale floe.
    const auto sea = regionRect(1, 1, 10);
    bool crack = false;
    for (int y = sea[1]; y < sea[3]; ++y)
        for (int x = sea[0]; x < sea[2]; ++x) {
            const Color pixel = pixelColor(image, x, y);
            if (pixel.r < 110 && pixel.b > pixel.g) crack = true;
        }
    CHECK(crack);

    // Marsh and swamp leave grouped vegetation/water marks on their cells.
    const Color grass =
        preview_raster::surfaceColor(preview_raster::SurfaceFamily::Grass);
    const auto marshRect = regionRect(2, 2, 8);
    const auto swampRect = regionRect(4, 2, 8);
    const PixelCount marshMark =
        countChanged(image, marshRect[0], marshRect[1], marshRect[2],
                     marshRect[3], grass, 3);
    const PixelCount swampMark =
        countChanged(image, swampRect[0], swampRect[1], swampRect[2],
                     swampRect[3], grass, 3);
    CHECK(marshMark.changed > 5);
    CHECK(swampMark.changed > 5);

    // A cold summit keeps a pale snow cap.
    const auto peak = regionRect(6, 6, 12);
    bool snow = false;
    for (int y = peak[1]; y < peak[3]; ++y)
        for (int x = peak[0]; x < peak[2]; ++x) {
            const Color pixel = pixelColor(image, x, y);
            if (pixel.r > 205 && pixel.g > 210 && pixel.b > 210) snow = true;
        }
    CHECK(snow);
}

TEST(preview_atlas_detail_policy_switches_at_512) {
    const auto pocket = preview_raster::atlasDetail(128, 128, 768, 768, false);
    CHECK(pocket.smoothSurface);
    CHECK(pocket.refineBoundaries);
    EQUAL(pocket.maxRefinedPixels, 768 * 768, "pocket probe budget");

    const auto boundary =
        preview_raster::atlasDetail(512, 512, 1024, 1024, false);
    CHECK(boundary.smoothSurface);
    CHECK(boundary.refineBoundaries);
    EQUAL(boundary.maxRefinedPixels, 1024 * 1024, "512 probe budget");

    // One step above the cutoff (528 x 512) keeps only the reduced summaries.
    const auto wider = preview_raster::atlasDetail(528, 512, 1024, 1024, false);
    CHECK(!wider.smoothSurface);
    CHECK(!wider.refineBoundaries);
    EQUAL(wider.maxRefinedPixels, 0, "528 probe budget");
    const auto taller =
        preview_raster::atlasDetail(512, 528, 1024, 1024, false);
    CHECK(!taller.smoothSurface);
    CHECK(!taller.refineBoundaries);
    EQUAL(taller.maxRefinedPixels, 0, "512 x 528 probe budget");

    // Provisional stages interpolate the reduced surface but never wait for
    // exact shoreline probes.
    const auto stage = preview_raster::atlasDetail(128, 128, 768, 768, true);
    CHECK(stage.smoothSurface);
    CHECK(!stage.refineBoundaries);
    EQUAL(stage.maxRefinedPixels, 0, "stage probe budget");
}

TEST(preview_atlas_refines_coastal_regions_across_the_frame) {
    constexpr int regions = 8;
    constexpr int pixels = 512;
    std::vector<PreviewCell> cells(size_t(regions) * regions, landCell());
    // The reduced map calls the last column water, but the exact mask says
    // every column is dry. Every pixel of the coast band must consult it.
    for (int z = 0; z < regions; ++z)
        cells[size_t(z) * regions + (regions - 1)] = waterCell(0.3f);
    const auto cellAt = [&](int x, int z) {
        return cellAtCanonical(cells, regions, regions, x, z);
    };

    Request request = makeRequest(regions, regions, 0, 0, regions, regions,
                                  pixels, pixels, cellAt);
    request.smoothSurface = true;
    request.refineBoundaries = true;
    request.maxRefinedPixels = pixels * pixels;
    request.outline = false;
    uint64_t probes = 0;
    request.tileAt = [&](int64_t x, int64_t z) {
        (void)x;
        (void)z;
        ++probes;
        return TileSample{};
    };

    const Image image = preview_raster::rasterize(request);
    CHECK(!image.empty());
    for (uint8_t wet : image.wet) EQUAL(wet, uint8_t(0), "exact dry coast");

    // The whole 512-pixel tall frame is sampled, not just the first few
    // thousand pixels in scan order. Each refined pixel takes 3 x 3 samples.
    CHECK(probes > 4096 * 9);
    const size_t bottomRight = size_t(pixels - 1) * pixels + (pixels - 1);
    EQUAL(image.wet[bottomRight], uint8_t(0), "lower coast refined");
}

TEST(preview_atlas_smooths_pocket_material_boundaries_without_lattice) {
    constexpr int regions = 8;
    constexpr int pixels = 512;
    std::vector<PreviewCell> cells(size_t(regions) * regions, landCell());
    for (int z = 0; z < regions; ++z)
        for (int x = 4; x < regions; ++x) {
            PreviewCell& cell = cells[size_t(z) * regions + size_t(x)];
            cell.vegetation = int8_t(VegetationType::FOREST);
        }
    const auto cellAt = [&](int x, int z) {
        return cellAtCanonical(cells, regions, regions, x, z);
    };

    const auto render = [&](bool smooth) {
        Request request = makeRequest(regions, regions, 0, 0, regions, regions,
                                      pixels, pixels, cellAt);
        request.smoothSurface = smooth;
        request.outline = false;
        return preview_raster::rasterize(request);
    };
    const Image flat = render(false);
    const Image smooth = render(true);
    CHECK(!flat.empty());
    CHECK(!smooth.empty());

    const int boundary = 4 * pixels / regions;
    const int y = pixels / 2;
    const Color flatLeft = pixelColor(flat, boundary - 1, y);
    const Color flatRight = pixelColor(flat, boundary, y);
    const Color smoothLeft = pixelColor(smooth, boundary - 1, y);
    const Color smoothRight = pixelColor(smooth, boundary, y);
    CHECK(std::abs(flatLeft.g - flatRight.g) > 20);
    CHECK(std::abs(smoothLeft.g - smoothRight.g) < 8);
    CHECK(std::abs(smoothLeft.r - smoothRight.r) < 8);
    CHECK(std::abs(smoothLeft.b - smoothRight.b) < 8);

    // Four identical regions must not leave a cross-shaped seam at their
    // junction: bilinear interpolation of one colour is that colour.
    std::vector<PreviewCell> uniform(16, landCell());
    const auto uniformAt = [&](int x, int z) {
        return cellAtCanonical(uniform, 4, 4, x, z);
    };
    Request same = makeRequest(4, 4, 0, 0, 4, 4, 256, 256, uniformAt);
    same.smoothSurface = true;
    same.outline = false;
    const Image uniformImage = preview_raster::rasterize(same);
    CHECK(!uniformImage.empty());
    const Color centre = pixelColor(uniformImage, 128, 128);
    for (int dy = -2; dy <= 2; ++dy)
        for (int dx = -2; dx <= 2; ++dx)
            expectPixelNear(uniformImage, 128 + dx, 128 + dy, centre, 0,
                            "uniform region seam");
}

TEST(preview_atlas_keeps_planetary_volcano_icons_visible) {
    constexpr int regions = 512;
    constexpr int pixels = 512;
    constexpr int volcanoX = 256;
    constexpr int volcanoZ = 256;
    const uint32_t seed = 90;
    const PreviewCell grass = landCell();
    const auto cellAt = [&](int x, int z) {
        if (x == volcanoX && z == volcanoZ) {
            PreviewCell cell = grass;
            cell.landHeightM = 420;
            cell.landHeightSeaM = 0;
            cell.features = uint32_t(FeatureMask::VOLCANO);
            return cell;
        }
        return grass;
    };

    Request request = makeRequest(regions, regions, 0, 0, regions, regions,
                                  pixels, pixels, cellAt);
    request.smoothSurface =
        preview_raster::atlasDetail(regions, regions, pixels, pixels, false)
            .smoothSurface;
    request.drawSymbols = true;
    request.featureSeed = seed;
    request.outline = false;
    const Image image = preview_raster::rasterize(request);
    CHECK(!image.empty());

    landforms::VolcanoOwner owner;
    CHECK(landforms::volcanoOwnerForCell(volcanoX, volcanoZ, 420, seed, owner));
    const double scale = double(pixels) / regions;
    const int cx =
        int(std::lround(owner.centerX / WorldWrap::RegionSize * scale));
    const int cy =
        int(std::lround(owner.centerZ / WorldWrap::RegionSize * scale));
    const Color base =
        preview_raster::surfaceColor(preview_raster::SurfaceFamily::Grass);
    const PixelCount mark =
        countChanged(image, cx - 18, cy - 18, cx + 18, cy + 18, base, 3);
    CHECK(mark.changed > 30);
    CHECK(std::abs(mark.centerX - cx) < 4.0);
    CHECK(std::abs(mark.centerY - cy) < 4.0);
}
