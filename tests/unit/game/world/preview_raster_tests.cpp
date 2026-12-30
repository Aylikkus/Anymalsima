#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include "feature_atlas.hpp"
#include "flora_assets.hpp"
#include "items/rock.hpp"
#include "selector_fixture.hpp"
#include "test.hpp"
#include "test_assets.hpp"
#include "world/generation/landforms.hpp"
#include "world/generation/surface_sampler.hpp"
#include "world/generation/world_generator.hpp"
#include "world/preview/preview_raster.hpp"
#include "world/preview/preview_surface.hpp"
#include "world/preview/preview_symbols.hpp"
#include "world/preview/preview_trees.hpp"
#include "world/trees/tree_generator.hpp"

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
        lake.features = TerrainOp::Basin;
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
        cell.features = TerrainOp::Basin;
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

TEST(preview_parallel_shoreline_matches_serial_pixels) {
    auto request = makeRequest(4, 4, 0, 0, 4, 4, 256, 256, [](int x, int) {
        return x < 2 ? waterCell() : landCell();
    });
    request.smoothSurface = true;
    request.refineBoundaries = true;
    request.maxRefinedPixels = 256 * 256;
    request.tileAt = [](int64_t x, int64_t z) {
        TileSample tile;
        tile.wet = x < 220 + z % 64;
        tile.resolved = z % 7 != 0;
        return tile;
    };
    const auto serial = preview_raster::rasterize(request);
    CHECK(!serial.empty());
    request.parallelShoreline = true;
    const auto parallel = preview_raster::rasterize(request);
    CHECK(parallel.rgba == serial.rgba);
    CHECK(parallel.wet == serial.wet);
    CHECK(parallel.families == serial.families);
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
            const bool feature = region.hasOperation(TerrainOp::Basin) ||
                                 region.hasOperation(TerrainOp::Pocket) ||
                                 region.hasOperation(TerrainOp::MosaicCore) ||
                                 region.hasOperation(TerrainOp::MosaicFringe);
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
        cell.features = region.features;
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
        dryVolcano.features = TerrainOp::Cone;
        dryVolcano.landHeightM = 420;
        PreviewCell& wet = cells[size_t(z) * regions + 10];
        wet = waterCell(0.35f);
        wet.features = TerrainOp::Cone;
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
    request.presentation = test::volcanoPresentation();
    request.featureContext = test::selectorContext(
        request.sphere ? WorldShape::SphereOctahedral : WorldShape::Torus,
        request.featureSeed);
    const Image image = preview_raster::rasterize(request);
    CHECK(!image.empty());

    landforms::VolcanoOwner owner;
    CHECK(landforms::volcanoOwnerForCell(6, 6, 420, 90, owner));
    const double scale = double(pixels) / regions;
    const int cx =
        int(std::lround(owner.centerX / WorldWrap::RegionSize * scale));
    const int cy =
        int(std::lround(owner.centerZ / WorldWrap::RegionSize * scale));
    auto unpresented = request;
    // A null presentation falls back to the generation catalog.
    const auto noArtwork = features::compile({});
    unpresented.presentation = noArtwork.get();
    request.drawSymbols = false;
    const auto bare = preview_raster::rasterize(request);
    request.drawSymbols = true;
    CHECK(preview_raster::rasterize(unpresented).rgba == bare.rgba);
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

TEST(preview_landmark_symbols_carry_species_shape_and_rotation) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    TreeSpeciesTable table(assets);
    uint8_t elder = 0, redwood = 0;
    for (const auto& rule : table.species()) {
        if (rule.species.name == "trees.elder") elder = rule.id;
        if (rule.species.name == "trees.redwood") redwood = rule.id;
    }
    CHECK(elder != 0);
    CHECK(redwood != 0);

    // The same species and variant with different quarter turns must produce
    // distinct, deterministic shapes instead of one generic crown.
    std::vector<TreeLandmark> sites(3);
    sites[0].species = elder;
    sites[0].x = 128 * 8;
    sites[0].z = 128 * 12;
    sites[0].hash = 0x00000100u;
    sites[0].spacing = 1800;
    sites[1] = sites[0];
    sites[1].x = 128 * 20;
    sites[1].hash = 0x00000300u;
    sites[2].species = redwood;
    sites[2].x = 128 * 14;
    sites[2].z = 128 * 20;
    sites[2].hash = 0x00000200u;
    sites[2].spacing = 22;

    preview_symbols::Data data;
    preview_trees::buildLandmarkSymbols(table, sites, data);
    CHECK(data.landmarkTrees.size() == sites.size());
    CHECK(data.landmarkTrees[0].rotation == 1);
    CHECK(data.landmarkTrees[1].rotation == 3);
    CHECK(data.landmarkTrees[0].shape != data.landmarkTrees[1].shape);
    CHECK(data.landmarkTrees[0].shape != static_cast<uint32_t>(-1));
    CHECK(data.landmarkTrees[2].shape != static_cast<uint32_t>(-1));
    CHECK(data.landmarkTrees[0].identity == sites[0].hash);

    for (const auto& mark : data.landmarkTrees) {
        CHECK(mark.shape < data.landmarkShapes.size());
        const auto& shape = data.landmarkShapes[mark.shape];
        CHECK(shape.valid());
        CHECK(!shape.limbs.empty());
        CHECK(!shape.crowns.empty());
        CHECK(shape.crowns.size() <= 24u * 24u);
        CHECK(shape.radius > 0.0f);
        CHECK(mark.radius >= shape.trunkRadius);
    }
    const auto& elderShape = data.landmarkShapes[data.landmarkTrees[0].shape];
    const auto& redwoodShape = data.landmarkShapes[data.landmarkTrees[2].shape];
    CHECK(elderShape.radius > redwoodShape.radius * 10.0f);
    CHECK(elderShape.height > redwoodShape.height * 2.0f);
}

TEST(preview_landmark_footprints_show_wood_not_leaves_and_seam_copies) {
    constexpr int regions = 4;
    constexpr int pixels = 512;
    const PreviewCell land = landCell(0.6f);
    const auto cellAt = [land](int, int) { return land; };

    preview_symbols::Data data;
    preview_symbols::LandmarkShape shape;
    shape.radius = 22.0f;
    shape.height = 20.0f;
    shape.trunkRadius = 1.5f;
    // A trunk, one long branch, and two crown masses for the atlas. The
    // closer map must show only the wood, leaving the ground below the leaves
    // visible.
    shape.limbs.push_back({0, 0, 0, 0, 20, 0, 1.5f, .6f});
    shape.limbs.push_back({-18, 6, 5, 18, 6, 5, 1.2f, .8f});
    shape.crowns.push_back({-10, 12, 0, 6.0f});
    shape.crowns.push_back({10, 12, 0, 6.0f});
    data.landmarkShapes.push_back(shape);
    preview_symbols::LandmarkTree mark;
    mark.x = 2.0 * WorldWrap::RegionSize;
    mark.z = 2.0 * WorldWrap::RegionSize;
    mark.radius = 22.0f;
    mark.height = 20.0f;
    mark.species = 7;
    mark.shape = 0;
    mark.identity = 11;
    data.landmarkTrees.push_back(mark);

    Request request = makeRequest(regions, regions, 0, 0, regions, regions,
                                  pixels, pixels, cellAt);
    request.outline = false;
    request.drawSymbols = true;
    request.overheadSymbols = true;
    request.symbols = &data;
    request.featureSeed = 90;

    // Top-down: wood only. The branch is visible, while the ground under
    // both leaf masses and the gap between them keeps the terrain colour.
    const Image overhead = preview_raster::rasterize(request);
    CHECK(!overhead.empty());
    const int centerX = 256;
    const int centerY = 256;
    const Color grass =
        preview_raster::surfaceColor(preview_raster::SurfaceFamily::Grass);
    const auto isTerrain = [&](int x, int y) {
        const Color pixel = pixelColor(overhead, x, y);
        return std::abs(pixel.r - grass.r) <= 3 &&
               std::abs(pixel.g - grass.g) <= 3 &&
               std::abs(pixel.b - grass.b) <= 3;
    };
    CHECK(isTerrain(centerX, centerY - 15));
    CHECK(isTerrain(centerX - 10, centerY));
    CHECK(isTerrain(centerX + 10, centerY));
    const Color branch = pixelColor(overhead, centerX, centerY + 5);
    CHECK(branch.r > branch.g);
    CHECK(branch.r > branch.b);

    // The atlas uses the same shape as an angled silhouette, not the old
    // single generic ellipse.
    Request atlas = request;
    atlas.overheadSymbols = false;
    atlas.illustratedAtlas = true;
    const Image angled = preview_raster::rasterize(atlas);
    CHECK(!angled.empty());
    const PixelCount silhouette =
        countChanged(angled, centerX - 40, centerY - 40, centerX + 40,
                     centerY + 20, grass, 3);
    CHECK(silhouette.changed > 120);

    // The gameplay-approved tree crosses a wet mask and a detail tile
    // boundary. The tiled branches must match the single full render.
    auto wetRequest = request;
    wetRequest.cellAt = [](int, int) { return waterCell(.3f); };
    data.buildSpatialIndex(wetRequest.wrap);
    wetRequest.spatialSymbols = true;
    const auto wetWhole = preview_raster::rasterize(wetRequest);
    CHECK(pixelColor(wetWhole, centerX - 8, centerY + 5).r >
          pixelColor(wetWhole, centerX - 8, centerY + 5).b);
    for (int column = 0; column < 2; ++column) {
        auto tile = wetRequest;
        tile.x0 = column * 2;
        tile.x1 = tile.x0 + 2;
        tile.pixelWidth = pixels / 2;
        const auto image = preview_raster::rasterize(tile);
        for (int row = centerY - 10; row <= centerY + 10; ++row) {
            const auto a = image.rgba.begin() + row * image.width * 4;
            const auto b = wetWhole.rgba.begin() +
                           (row * pixels + column * image.width) * 4;
            CHECK(std::equal(a, a + image.width * 4, b));
        }
    }

    // A distant atlas still draws the minimum-size silhouette.
    auto distant = atlas;
    distant.pixelWidth = distant.pixelHeight = 48;
    const auto small = preview_raster::rasterize(distant);
    distant.drawSymbols = false;
    CHECK(small.rgba != preview_raster::rasterize(distant).rgba);

    // A landmark rooted at the left seam also appears at the right edge.
    data.landmarkTrees[0].x = 0.5;
    data.landmarkTrees[0].z = 2.0 * WorldWrap::RegionSize;
    const Image wrapped = preview_raster::rasterize(atlas);
    CHECK(!wrapped.empty());
    const PixelCount acrossSeam = countChanged(
        wrapped, pixels - 40, centerY - 40, pixels - 1, centerY + 20, grass, 3);
    CHECK(acrossSeam.changed > 80);
}

TEST(preview_wetlands_and_ice_draw_readable_marks) {
    constexpr int regions = 8;
    constexpr int pixels = 512;
    std::vector<PreviewCell> cells(size_t(regions) * regions, landCell(0.6f));
    PreviewCell marsh = landCell(0.55f);
    marsh.features = TerrainOp::MosaicFringe;
    cells[size_t(2) * regions + 2] = marsh;
    PreviewCell swamp = landCell(0.55f);
    swamp.features = TerrainOp::MosaicCore;
    cells[size_t(2) * regions + 4] = swamp;
    PreviewCell seaIce = waterCell(0.3f);
    seaIce.features = TerrainOp::ThinIce;
    cells[size_t(1) * regions + 1] = seaIce;
    PreviewCell iceSheet = landCell(0.55f);
    iceSheet.features = TerrainOp::Sheet;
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

TEST(preview_planet_artwork_repeats_at_both_texture_joins) {
    Request request = makeRequest(16, 32, 0, 0, 16, 32, 96, 192,
                                  [](int, int) { return landCell(); });
    request.wrap = WorldWrap::fromRegions(16, 32);
    request.illustratedAtlas = true;
    request.drawSymbols = true;
    preview_symbols::Data symbols;
    preview_symbols::LandmarkShape shape;
    shape.radius = 100;
    shape.crowns.push_back({0, 30, 0, 95});
    symbols.landmarkShapes.push_back(std::move(shape));
    symbols.landmarkTrees.push_back({2, 2, 100, 0, 40, 0});
    request.symbols = &symbols;

    const auto flat = preview_raster::rasterize(request);
    std::vector<uint8_t> terrain, planet;
    request.terrainRgba = &terrain;
    request.planetRgba = &planet;
    CHECK(preview_raster::rasterize(request).rgba == flat.rgba);
    CHECK(planet.size() == terrain.size());

    // All four corners are the same crown crossing both texture joins.
    for (int y : {0, request.pixelHeight - 1}) {
        for (int x : {0, request.pixelWidth - 1}) {
            const size_t pixel = (size_t(y) * request.pixelWidth + x) * 4;
            CHECK(!std::equal(planet.begin() + pixel,
                              planet.begin() + pixel + 3,
                              terrain.begin() + pixel));
        }
    }
}

TEST(preview_planet_relief_keeps_water_and_ice_level) {
    constexpr int Pixels = 160;
    Request request =
        makeRequest(8, 8, 0, 0, 8, 8, Pixels, Pixels, [](int x, int) {
            if (x == 0) return waterCell();
            PreviewCell cell = landCell();
            cell.landHeightSeaM = x == 1 ? 25 : 400;
            if (x == 5) cell.features = TerrainOp::Sheet;
            if (x == 3) cell.features = TerrainOp::IceMass;
            if (x == 6) cell.features = TerrainOp::PolarCap;
            return cell;
        });
    request.wrap = WorldWrap::fromRegions(8, 8);
    request.illustratedAtlas = true;
    request.smoothSurface = true;
    std::vector<uint8_t> relief;
    request.planetReliefRgba = &relief;
    CHECK(!preview_raster::rasterize(request).empty());
    CHECK(relief.size() == Pixels * Pixels * 4);
    for (int column : {10, 29, 110, 130}) {
        const auto* pixel = &relief[(80 * Pixels + column) * 4];
        CHECK(pixel[0] == 128 && pixel[1] == 128);
        CHECK(pixel[2] == 0 && pixel[3] == 0);
    }
    // A glacier owner no longer flattens its entire region to an ice sheet.
    const auto* peak = &relief[(80 * Pixels + 70) * 4];
    CHECK(peak[2] > 210 && peak[3] == 255);
    const auto* hillside = &relief[(80 * Pixels + 43) * 4];
    CHECK(hillside[0] != 128 && hillside[2] > 0);
    CHECK(preview_raster::appendPeriodicMipmaps(relief, Pixels, Pixels, {}));
    CHECK(relief.size() == (160 * 160 + 80 * 80 + 40 * 40 + 20 * 20 + 10 * 10 +
                            5 * 5 + 2 * 2 + 1) *
                               4);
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
            cell.features = TerrainOp::Cone;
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
    request.presentation = test::volcanoPresentation();
    request.featureContext = test::selectorContext(
        request.sphere ? WorldShape::SphereOctahedral : WorldShape::Torus,
        request.featureSeed);
    std::vector<uint8_t> terrainRgba;
    request.terrainRgba = &terrainRgba;
    const Image image = preview_raster::rasterize(request);
    CHECK(!image.empty());
    auto unpresented = request;
    // A null presentation falls back to the generation catalog.
    const auto noArtwork = features::compile({});
    unpresented.presentation = noArtwork.get();
    CHECK(preview_raster::rasterize(unpresented).rgba == terrainRgba);
    request.drawSymbols = false;
    request.terrainRgba = nullptr;
    CHECK(terrainRgba == preview_raster::rasterize(request).rgba);
    CHECK(terrainRgba != image.rgba);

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

TEST(preview_atlas_unavailable_shores_keep_the_continuous_stage) {
    const auto cells = [](int x, int z) {
        if (x < 1 + z / 2) return waterCell();
        auto cell = landCell();
        if (x >= 3) cell.vegetation = int8_t(VegetationType::FOREST);
        return cell;
    };
    auto request = makeRequest(6, 6, 0, 0, 6, 6, 96, 96, cells);
    request.smoothSurface = true;
    request.outline = true;
    const auto stage = preview_raster::rasterize(request);
    request.refineBoundaries = true;
    request.maxRefinedPixels = 96 * 96;
    request.tileAt = [](int64_t, int64_t) {
        TileSample sample;
        sample.resolved = false;
        return sample;
    };
    const auto finished = preview_raster::rasterize(request);
    CHECK(stage.rgba == finished.rgba);
    CHECK(stage.wet == finished.wet);
}

TEST(preview_overhead_contours_join_tiles_and_wrapped_views) {
    constexpr int period = WorldWrap::RegionSize * 2;
    bool flat = true;
    preview_surface::Source source;
    source.swatch = [](uint16_t) { return Color{140, 126, 98, 255}; };
    source.column = [&](int x, int z) {
        GeneratedSurfaceSample sample;
        const double px = WorldWrap::mod(x, period) * 6.28318530718 / period;
        const double pz = WorldWrap::mod(z, period) * 6.28318530718 / period;
        sample.height =
            flat ? 440.f : float(440 + 22 * std::sin(px + .65 * std::sin(pz)));
        return sample;
    };
    auto req = makeRequest(2, 2, 0, 0, 2, 2, 96, 96, {});
    req.surface = &source;
    req.samplesPerRegion = 32;
    const auto uniform = preview_raster::rasterize(req);
    CHECK(!uniform.empty());
    for (int z = 0; z < 96; ++z)
        for (int x = 0; x < 96; ++x)
            CHECK(pixelColor(uniform, x, z) == pixelColor(uniform, 0, 0));

    flat = false;
    const auto relief = preview_raster::rasterize(req);
    CHECK(relief.rgba != uniform.rgba);
    req.x1 = 1;
    req.pixelWidth = 48;
    const auto left = preview_raster::rasterize(req);
    req.x0 = 1;
    req.x1 = 2;
    const auto right = preview_raster::rasterize(req);
    req.x0 = 2;
    req.x1 = 4;
    req.z0 = -2;
    req.z1 = 0;
    req.pixelWidth = 96;
    const auto wrapped = preview_raster::rasterize(req);
    CHECK(relief.rgba == wrapped.rgba);
    for (int z = 0; z < 96; ++z)
        for (int x = 0; x < 48; ++x) {
            CHECK(pixelColor(left, x, z) == pixelColor(relief, x, z));
            CHECK(pixelColor(right, x, z) == pixelColor(relief, x + 48, z));
        }
}

TEST(preview_regional_uses_broad_shading_without_region_grid_ink) {
    constexpr int side = WorldWrap::RegionSize;
    bool ocean = false;
    preview_surface::Source source;
    source.swatch = [](uint16_t) { return Color{140, 126, 98, 255}; };
    source.column = [&](int x, int z) {
        // A worst-case square shelf meets level ground on two axes.
        const bool shelf = WorldWrap::mod(x, side * 2) >= side &&
                           WorldWrap::mod(z, side * 2) >= side;
        GeneratedSurfaceSample sample;
        sample.height = shelf ? 515 : 435;
        if (ocean) sample.waterDepth = shelf ? 4.f : 70.f;
        return sample;
    };
    auto req = makeRequest(2, 2, 0, 0, 2, 2, 48, 48, {});
    req.surface = &source;
    req.samplesPerRegion = 24;
    const auto detailed = preview_raster::rasterize(req);

    req.regionalView = true;
    const auto broad = preview_raster::rasterize(req);
    CHECK(!broad.empty());
    const auto maxJump = [](const Image& image) {
        int jump = 0;
        for (int z = 4; z < 43; ++z)
            for (int x = 4; x < 43; ++x) {
                const int r = pixelColor(image, x, z).r;
                jump =
                    std::max(jump, std::abs(r - pixelColor(image, x + 1, z).r));
                jump =
                    std::max(jump, std::abs(r - pixelColor(image, x, z + 1).r));
            }
        return jump;
    };
    CHECK(pixelColor(broad, 10, 10) != pixelColor(broad, 25, 25));
    CHECK(maxJump(broad) <= 4);
    CHECK(maxJump(detailed) > maxJump(broad) * 2);
    CHECK(broad.wet == detailed.wet);

    req.x0 = 1;
    req.pixelWidth = 24;
    const auto tile = preview_raster::rasterize(req);
    for (int z = 0; z < 48; ++z)
        for (int x = 0; x < 24; ++x)
            CHECK(pixelColor(tile, x, z) == pixelColor(broad, x + 24, z));

    ocean = true;
    req.x0 = 0;
    req.pixelWidth = 48;
    const auto sea = preview_raster::rasterize(req);
    CHECK(!sea.empty());
    CHECK(std::ranges::all_of(sea.wet, [](uint8_t wet) { return wet == 1; }));
    CHECK(pixelColor(sea, 12, 12) == preview_surface::waterDepthColor(70.f));
    CHECK(pixelColor(sea, 36, 36) == preview_surface::waterDepthColor(4.f));
    CHECK(maxJump(sea) <= 12);
}

TEST(preview_regional_glacier_uses_blue_ice) {
    // At the same elevation and climate the exposed glacier must differ
    // from a sandy shore, even with no material textures in geometry mode.
    preview_surface::Source source;
    source.column = [](int x, int) {
        GeneratedSurfaceSample sample;
        sample.height = SEA_LEVEL_Y + 8;
        sample.glacier = x >= 128 && x < 384;
        if (x >= 256 && sample.glacier) sample.snowDepth = 1;
        return sample;
    };
    auto request = makeRequest(4, 4, 0, 0, 4, 4, 96, 96, [](int, int) {
        auto cell = landCell();
        cell.landHeightM = SEA_LEVEL_Y + 8;
        return cell;
    });
    request.surface = &source;
    request.samplesPerRegion = 16;
    request.regionalView = true;
    const auto map = preview_raster::rasterize(request);
    CHECK(!map.empty());
    const auto shore = pixelColor(map, 12, 48);
    const auto ice = pixelColor(map, 36, 48);
    const auto snow = pixelColor(map, 60, 48);
    CHECK(shore.r > shore.b);
    CHECK(ice.b > ice.r + 50 && ice.g > ice.r);
    CHECK(snow.r > ice.r + 35 && snow.b > snow.r);
    CHECK(!map.wet[48 * 96 + 36]);
}

TEST(preview_regional_palette_uses_terrain_and_climate_over_column_swatches) {
    bool detailedColors = false;
    preview_surface::Source source;
    source.swatch = [](uint16_t id) {
        return id == 1 ? Color{197, 79, 62, 255} : Color{75, 126, 81, 255};
    };
    source.column = [&](int x, int z) {
        GeneratedSurfaceSample sample;
        sample.height = 480.f + .12f * z;
        if (detailedColors) {
            sample.material = (x / 8 + z / 8) % 2 ? 1 : 2;
            sample.snowDepth = sample.material == 1 ? 2.f : 0.f;
            sample.cover = {2, uint8_t(sample.material == 2 ? 255 : 0), 65535};
        }
        return sample;
    };
    auto request = makeRequest(4, 4, 0, 0, 4, 4, 96, 96, [](int x, int z) {
        auto cell = landCell();
        cell.landHeightM = 480 + int(15 * z);
        cell.temperatureC = z < 2 ? 20.f : -18.f;
        cell.humidity = x < 2 ? .1f : .68f;
        if (x < 2) cell.features = TerrainOp::Dunes;
        return cell;
    });
    request.surface = &source;
    request.samplesPerRegion = 24;
    request.regionalView = true;
    const auto broad = preview_raster::rasterize(request);
    detailedColors = true;
    const auto patchy = preview_raster::rasterize(request);
    CHECK(!broad.empty());
    CHECK(broad.rgba == patchy.rgba);
    CHECK(broad.wet == patchy.wet);

    const auto sand = pixelColor(broad, 14, 16);
    const auto grass = pixelColor(broad, 74, 16);
    const auto snow = pixelColor(broad, 74, 71);
    CHECK(sand.r > sand.g);
    CHECK(grass.g > grass.r);
    CHECK(snow.r > grass.r + 45);

    request.regionalView = false;
    const auto site = preview_raster::rasterize(request);
    CHECK(site.rgba != broad.rgba);
}

TEST(preview_overhead_refines_a_narrow_channel_between_probes) {
    preview_surface::Source source;
    source.swatch = [](uint16_t) { return Color{138, 122, 98, 255}; };
    source.column = [](int x, int) {
        GeneratedSurfaceSample sample;
        sample.height = x == 57 ? 432.f : 440.f;
        sample.waterDepth = x == 57 ? 2.f : 0.f;
        return sample;
    };
    auto req = makeRequest(2, 2, 0, 0, 1, 1, 32, 32, {});
    req.surface = &source;
    req.samplesPerRegion = 16;
    const auto regular = preview_raster::rasterize(req);
    source.fineTerrain = [](int x, int, int size) {
        return x <= 57 && x + size > 57;
    };
    const auto refined = preview_raster::rasterize(req);
    CHECK(!regular.empty() && !refined.empty());
    const auto bank = pixelColor(refined, 11, 16);
    const auto channel = pixelColor(refined, 14, 16);
    CHECK(channel.b > channel.r);
    CHECK(bank.r > bank.b);
    CHECK(refined.wet[16 * 32 + 14]);
    CHECK(!regular.wet[16 * 32 + 14]);
    CHECK(pixelColor(refined, 11, 16) == pixelColor(regular, 11, 16));
    CHECK(pixelColor(refined, 24, 16) == pixelColor(regular, 24, 16));
}

TEST(preview_overhead_uses_generated_columns_across_a_region_seam) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    World world{};
    world.width = world.height = 6;
    world.genSettings = WorldGenSettings::fromSeed(90);
    world.genSettings.width = world.genSettings.height = 6;
    world.generatorVersion = WorldMeta::GeneratorVersion;
    world.regions.resize(36);
    for (int z = 0; z < 6; ++z)
        for (int x = 0; x < 6; ++x) {
            auto& region = world.regions[z * 6 + x];
            region =
                test::regionAt(z < 3 ? SEA_LEVEL_Y + 20 : SEA_LEVEL_Y + 210);
            region.coord = {unsigned(x), unsigned(z)};
            region.land = LandType::PLAINS;
            region.humidity = .65;
            region.temperature_c = z < 3 ? -30 : 27;
            region.vegetation = VegetationType::GRASS;
        }
    world.regions[4 * 6 + 3].addOperation(TerrainOp::Cone);
    test::bindSelector(world);

    preview_surface::Sampler map(world, assets,
                                 std::make_shared<SurfaceInputCache>(16));
    const auto source = map.source();
    snow::polar::Baselines baseline(world);
    int bare = 0, packed = 0, covered = 0, eruptive = 0, softened = 0;
    for (const auto center : {Vec2u{2, 1}, Vec2u{3, 1}, Vec2u{3, 4}}) {
        const auto data = TerrainNeighborhood::capture(world, center, assets);
        TerrainSampler terrain(data);
        SurfaceSampler surface(world, assets);
        for (const unsigned chunkX :
             {0u, CHUNKS_PER_REGION / 2u, CHUNKS_PER_REGION - 1u}) {
            const unsigned chunkZ = CHUNKS_PER_REGION / 2;
            const auto columns =
                terrain.columns(center.x * CHUNKS_PER_REGION + chunkX,
                                center.y * CHUNKS_PER_REGION + chunkZ);
            for (int dz = 0; dz < Chunk::SIZE_Z; dz += 3)
                for (int dx = 0; dx < Chunk::SIZE_X; dx += 3) {
                    const int x = int(center.x) * WorldWrap::RegionSize +
                                  int(chunkX) * Chunk::SIZE_X + dx;
                    const int z = int(center.y) * WorldWrap::RegionSize +
                                  int(chunkZ) * Chunk::SIZE_Z + dz;
                    const auto& ground =
                        columns.columns[dz * Chunk::SIZE_X + dx];
                    const auto sample = source.column(x, z);
                    const auto geometry = surface.initialSurface(
                        x, z, SurfaceSampler::PreviewSurface::Geometry);
                    EQUAL(geometry.height, sample.height, "regional height");
                    EQUAL(geometry.waterDepth, sample.waterDepth,
                          "regional water depth");
                    EQUAL(geometry.ice, sample.ice, "regional ice");
                    EQUAL(geometry.iceSheet, sample.iceSheet,
                          "regional ice sheet");
                    EQUAL(geometry.lava, sample.lava, "regional lava");

                    EQUAL(int(std::floor(sample.height)), ground.surface_y,
                          "exterior height matches the generated column");
                    EQUAL(sample.waterDepth > 0, ground.generatedWet,
                          "water belongs to the generated column");
                    EQUAL(int(sample.coverType), int(ground.soil.cover),
                          "cover type matches the generated column");
                    EQUAL(int(sample.cover.density),
                          int(ground.soil.coverDensity) * 17,
                          "cover density matches the generated column");
                    if (!ground.ventBlockId)
                        EQUAL(sample.material, surface.column(x, z).material,
                              "ground material matches the exterior sampler");
                    const auto pack = baseline.at(x, z, ground);
                    const float depth = pack ? float(double(pack->volume()) /
                                                     snow::UnitsPerCubicMetre)
                                             : 0.f;
                    CHECK(std::abs(depth - sample.snowDepth) < 1e-5f);
                    const auto clip = surface.initialSurface(
                        x, z, SurfaceSampler::PreviewSurface::RiverClip);
                    EQUAL(clip.material, sample.material,
                          "clip ground material");
                    EQUAL(clip.cover.density, sample.cover.density,
                          "clip ground cover");
                    EQUAL(clip.waterDepth, sample.waterDepth, "clip water");
                    if (center.y == 1 && ground.groundShape.code() &&
                        sample.snowDepth > clip.snowDepth + .05f)
                        ++softened;
                    if (center.y == 4) CHECK(clip.snowDepth == 0.f);
                    if (center.y == 1) packed += sample.snowDepth > 0;
                    if (center.y == 4 && !sample.coverType)
                        bare += sample.snowDepth == 0 && !sample.lava;
                    covered += sample.cover.density > 0;
                    eruptive += sample.lava || ground.ventBlockId;
                }
        }
    }
    CHECK(packed > 0);
    CHECK(bare > 0);
    CHECK(covered > 0);
    CHECK(softened > 0);
    landforms::VolcanoOwner owner;
    const auto& region = world.regions[4 * 6 + 3];
    CHECK(landforms::volcanoOwnerForCell(
        3, 4, region.land_height_m, world.genSettings.feature_seed, owner));
    const auto summit = source.column(int(std::lround(owner.centerX)),
                                      int(std::lround(owner.centerZ)));
    CHECK(eruptive > 0 || summit.lava);
}

TEST(preview_illustrated_atlas_uses_relief_and_omits_sea_ice) {
    bool ice = false;
    bool forest = false;
    auto request = makeRequest(8, 8, 0, 0, 8, 8, 192, 192, [&](int x, int) {
        if (x < 4) {
            auto cell = waterCell();
            if (ice) cell.features = TerrainOp::ThinIce;
            return cell;
        }
        auto cell = landCell(.56f + float(x - 4) * .06f);
        if (forest) cell.vegetation = int8_t(VegetationType::RAINFOREST);
        return cell;
    });
    request.smoothSurface = true;
    request.illustratedAtlas = true;
    request.drawSymbols = true;
    const auto base = preview_raster::rasterize(request);
    CHECK(!base.empty());
    ice = forest = true;
    const auto styled = preview_raster::rasterize(request);
    CHECK(base.rgba == styled.rgba);
    CHECK(base.wet == styled.wet);
    CHECK(pixelColor(styled, 117, 73) != pixelColor(styled, 175, 73));
    const auto water = pixelColor(styled, 33, 73);
    CHECK(water.b > water.g && water.g > water.r);
}

TEST(preview_atlas_uses_the_shared_shallow_to_deep_water_gradient) {
    auto request = makeRequest(6, 2, 0, 0, 6, 2, 144, 48, [](int x, int) {
        auto cell = waterCell();
        const int depth = x < 2 ? 2 : x < 4 ? 14 : 90;
        cell.landHeightSeaM = -depth;
        cell.landHeightM = SEA_LEVEL_Y - depth;
        return cell;
    });
    request.illustratedAtlas = true;
    request.outline = false;
    for (const bool smooth : {false, true}) {
        request.smoothSurface = smooth;
        const auto image = preview_raster::rasterize(request);
        CHECK(!image.empty());
        CHECK(pixelColor(image, 24, 24) == preview_surface::waterDepthColor(2));
        CHECK(pixelColor(image, 72, 24) ==
              preview_surface::waterDepthColor(14));
        CHECK(pixelColor(image, 120, 24) ==
              preview_surface::waterDepthColor(90));
        if (smooth) {
            const int middle = pixelColor(image, 48, 24).g;
            CHECK(middle < pixelColor(image, 24, 24).g);
            CHECK(middle > pixelColor(image, 72, 24).g);
        }
    }
}

TEST(preview_illustrated_billboards_clip_continuously_at_tile_edges) {
    preview_trees::Sprite sprite;
    for (int z = 10; z < 51; ++z)
        for (int x = 13; x < 50; ++x) {
            if (z > 21 && z < 30 && x > 26 && x < 35) continue;
            const size_t i = (z * sprite.Size + x) * 4;
            sprite.rgba[i] = 235;
            sprite.rgba[i + 1] = 100;
            sprite.rgba[i + 2] = 62;
            sprite.rgba[i + 3] = 255;
        }
    sprite.visible = true;
    const auto cell = [](int, int) { return landCell(); };
    auto req = makeRequest(2, 2, 0, 0, 2, 2, 128, 128, cell);
    req.smoothSurface = true;
    req.illustratedAtlas = true;
    req.drawSymbols = true;
    const auto terrain = preview_raster::rasterize(req);
    req.treeSprite = [&](uint8_t species) {
        return species == 7 ? &sprite : nullptr;
    };
    const std::array trees{
        preview_symbols::TreeMark{128, 128, 12, false, 7, 20}};
    req.trees = trees;
    const auto full = preview_raster::rasterize(req);
    CHECK(full.rgba != terrain.rgba);
    req.pixelWidth = 64;
    req.x1 = 1;
    const auto left = preview_raster::rasterize(req);
    req.x0 = 1;
    req.x1 = 2;
    const auto right = preview_raster::rasterize(req);
    for (int z = 42; z < 71; ++z)
        for (int x = 44; x < 84; ++x)
            CHECK(pixelColor(full, x, z) ==
                  (x < 64 ? pixelColor(left, x, z)
                          : pixelColor(right, x - 64, z)));
}

TEST(preview_atlas_derives_snow_from_temperature_alone) {
    constexpr int regions = 4;
    constexpr int pixels = 192;
    std::vector<PreviewCell> cells(size_t(regions) * regions);
    for (int z = 0; z < regions; ++z) {
        for (int x = 0; x < regions; ++x) {
            PreviewCell cell = landCell(0.30f);
            // Low, dry ground would stay bare under the old height/humidity
            // rule; temperature alone must now decide the snow.
            cell.humidity = 0.05f;
            cell.temperatureC = x < regions / 2 ? 16.0f : -20.0f;
            cell.landHeightM = 40;
            cells[size_t(z) * regions + size_t(x)] = cell;
        }
    }
    // A warm summit stays bare: elevation alone does not bring snow.
    PreviewCell warmPeak = landCell(0.95f);
    warmPeak.land = int8_t(LandType::PEAK);
    warmPeak.humidity = 0.9f;
    warmPeak.temperatureC = 16.0f;
    warmPeak.landHeightM = 900;
    cells[0] = warmPeak;

    const auto cellAt = [&](int x, int z) {
        return cellAtCanonical(cells, regions, regions, x, z);
    };
    Request request = makeRequest(regions, regions, 0, 0, regions, regions,
                                  pixels, pixels, cellAt);
    request.smoothSurface = true;
    request.illustratedAtlas = true;
    request.outline = false;
    const Image image = preview_raster::rasterize(request);
    CHECK(!image.empty());

    const int step = pixels / regions;
    const Color cold =
        pixelColor(image, 3 * step + step / 2, 2 * step + step / 2);
    CHECK(cold.r > 200);
    CHECK(cold.g > 205);
    CHECK(cold.b > 205);

    const Color warm =
        pixelColor(image, 1 * step + step / 2, 2 * step + step / 2);
    CHECK(warm.b < 150);
    CHECK(warm.r > warm.b + 30);

    const Color peak = pixelColor(image, step / 2, step / 2);
    CHECK(peak.b < 170);
}

TEST(preview_sphere_atlas_uses_sampled_snow) {
    constexpr int pixels = 128;
    const auto cellAt = [](int x, int) {
        auto cell = landCell(.65f);
        cell.temperatureC = -20.f;
        cell.features = TerrainOp::IceMass;
        cell.snowDepth = x < 2 ? 0.f : .5f;
        return cell;
    };
    Request request = makeRequest(4, 4, 0, 0, 4, 4, pixels, pixels, cellAt);
    request.sphere = true;
    request.smoothSurface = true;
    request.illustratedAtlas = true;
    request.outline = false;
    const auto image = preview_raster::rasterize(request);
    CHECK(!image.empty());
    const auto bare = pixelColor(image, 16, 64);
    const auto snow = pixelColor(image, 112, 64);
    CHECK(bare.b < 155);
    CHECK(snow.b > 205);
}

TEST(preview_atlas_only_depressions_use_basin_paint) {
    for (bool sphere : {false, true}) {
        auto request =
            makeRequest(8, 8, 0, 0, 8, 8, 192, 192, [](int x, int z) {
                auto cell = landCell(.3f);
                cell.land = int8_t(LandType::SHORE);
                cell.landHeightSeaM = -30;
                cell.landHeightM = SEA_LEVEL_Y - 30;
                cell.humidity = .85f;
                if (x == 3 && z == 3) cell.flags |= PreviewCell::Wet;
                if (x >= 2 && x <= 4 && z >= 2 && z <= 4)
                    cell.features = TerrainOp::Basin;
                if (x >= 5 && z >= 5) cell.land = int8_t(LandType::DEPRESSION);
                return cell;
            });
        request.sphere = sphere;
        if (sphere) request.wrap = {};
        request.outline = request.illustratedAtlas = true;
        for (bool smooth : {false, true}) {
            request.smoothSurface = smooth;
            // The finished small atlas refines the noisy coast against the
            // actual water footprint. Keep the test bank exactly two pixels
            // away.
            request.maxRefinedPixels = smooth ? 192 * 192 : 0;
            request.tileAt = [](int64_t x, int64_t z) {
                TileSample sample;
                sample.resolved = true;
                sample.wet = x / WorldWrap::RegionSize == 3 &&
                             z / WorldWrap::RegionSize == 3;
                return sample;
            };
            auto image = preview_raster::rasterize(request);
            CHECK(!image.empty());
            const auto bank = pixelColor(image, 70, 84);
            // A sub-sea lake bank classified as SHORE keeps the ordinary land
            // palette rather than borrowing the brown basin paint.
            CHECK(bank.g > bank.r);
            CHECK(bank.g > bank.b);
            const auto lake = pixelColor(image, 84, 84);
            CHECK(lake.b > lake.r);
            // Actual DEPRESSION regions remain brown.
            const auto basin = pixelColor(image, 156, 156);
            CHECK(basin.r > basin.g + 8);
            CHECK(basin.g > basin.b + 8);
            CHECK(basin.r < 160);
            CHECK(basin.b < 110);
        }
    }
}

TEST(preview_sphere_planet_thins_symbols_across_folds) {
    bool volcanoes = false;
    auto request =
        makeRequest(32, 32, 0, 0, 32, 32, 128, 128, [&](int x, int z) {
            auto cell = landCell(.75f);
            cell.landHeightM = 420;
            if (volcanoes && x == 0 && (z == 6 || z == 25))
                cell.features = TerrainOp::Cone;
            return cell;
        });
    request.wrap = {};
    request.sphere = request.illustratedAtlas = true;
    request.periodicAtlas = false;
    request.presentation = test::volcanoPresentation();
    request.featureContext = test::selectorContext(
        request.sphere ? WorldShape::SphereOctahedral : WorldShape::Torus,
        request.featureSeed);
    std::vector<uint8_t> terrain, planet;
    request.terrainRgba = &terrain;
    request.planetRgba = &planet;
    CHECK(!preview_raster::rasterize(request).empty());
    CHECK(terrain == planet);
    const auto terrainWithout = terrain;
    const auto planetWithout = planet;
    volcanoes = true;
    CHECK(!preview_raster::rasterize(request).empty());
    const auto mid = planet.size() / 2;
    const bool top =
        !std::equal(planet.begin(), planet.begin() + mid, terrain.begin());
    const bool bottom =
        !std::equal(planet.begin() + mid, planet.end(), terrain.begin() + mid);
    CHECK(top != bottom);
    CHECK(terrain == terrainWithout);
    CHECK(planet != planetWithout);
}

TEST(preview_regional_sphere_filters_snow_and_fold_lighting) {
    constexpr int size = WorldWrap::RegionSize;
    auto request = makeRequest(8, 8, 0, 0, 8, 8, 256, 256, [](int, int) {
        auto cell = landCell();
        cell.landHeightM = SEA_LEVEL_Y + 100;
        return cell;
    });
    request.wrap = {};
    request.sphere = request.regionalView = true;
    request.samplesPerRegion = 8;
    preview_surface::Source surface;
    surface.column = [](int x, int z) {
        GeneratedSurfaceSample sample;
        // Opposite banks of the fold have opposite chart gradients.
        sample.height = SEA_LEVEL_Y + 100.f + .6f * std::min(z, 8 * size - z);
        if ((x == 2 * size && z == 2 * size) ||
            (x >= 3 * size && x <= 5 * size))
            sample.snowDepth = 2.f;
        return sample;
    };
    request.surface = &surface;
    const auto image = preview_raster::rasterize(request);
    CHECK(!image.empty());
    // One drift should barely change the blue channel. A snowfield remains.
    const auto bare = pixelColor(image, 48, 64);
    const auto drift = pixelColor(image, 64, 64);
    CHECK(drift.b > bare.b && drift.b < bare.b + 16);
    CHECK(pixelColor(image, 128, 64).b > bare.b + 50);
    for (int x : {0, 255})
        expectPixelNear(image, x, 64, pixelColor(image, x, 191), 2,
                        "fold lighting");
}

TEST(preview_atlas_marks_depressions_as_brown_lowland) {
    constexpr int regions = 8;
    constexpr int pixels = 384;
    std::vector<PreviewCell> cells(size_t(regions) * regions, landCell(0.55f));
    for (auto& cell : cells) {
        cell.humidity = 0.45f;
        cell.temperatureC = 14.0f;
        cell.landHeightM = 80;
    }
    // A dry bowl centred on the four middle regions. The height and the sea
    // level both fall toward the centre, as a generated depression does.
    for (int z = 2; z < 6; ++z) {
        for (int x = 2; x < 6; ++x) {
            PreviewCell& cell = cells[size_t(z) * regions + size_t(x)];
            const float dx = (float(x) - 3.5f) / 2.0f;
            const float dz = (float(z) - 3.5f) / 2.0f;
            const float depth = std::min(1.0f, dx * dx + dz * dz);
            cell.land = int8_t(LandType::DEPRESSION);
            cell.height = 0.16f + 0.18f * depth;
            cell.landHeightM = int(-70.0f + 95.0f * depth);
            cell.humidity = 0.06f;
            cell.vegetation = int8_t(VegetationType::NONE);
        }
    }

    const auto cellAt = [&](int x, int z) {
        return cellAtCanonical(cells, regions, regions, x, z);
    };
    Request request = makeRequest(regions, regions, 0, 0, regions, regions,
                                  pixels, pixels, cellAt);
    request.smoothSurface = true;
    request.illustratedAtlas = true;
    request.outline = false;
    const Image image = preview_raster::rasterize(request);
    CHECK(!image.empty());

    const Color basin = pixelColor(image, 168, 168);
    // Brown, not the tan/yellow of a desert.
    CHECK(basin.r > basin.g + 8);
    CHECK(basin.g > basin.b + 8);
    CHECK(basin.r < 160);
    CHECK(basin.b < 110);

    const Color upland = pixelColor(image, 24, 24);
    CHECK(upland.g > upland.r);

    // Contours and directional shading leave the floor far from a flat
    // swatch, without drawing any icon on the lowland.
    int minimum = 255;
    int maximum = 0;
    for (int x = 100; x < 285; ++x) {
        const Color pixel = pixelColor(image, x, 168);
        const int luminance = (pixel.r + pixel.g + pixel.b) / 3;
        minimum = std::min(minimum, luminance);
        maximum = std::max(maximum, luminance);
    }
    CHECK(maximum - minimum > 12);
}

TEST(preview_atlas_ice_sheet_stays_white_and_interpolates) {
    constexpr int regions = 8;
    constexpr int pixels = 512;
    std::vector<PreviewCell> cells(size_t(regions) * regions, landCell(0.55f));
    for (int z = 0; z < regions; ++z) {
        for (int x = 0; x < regions; ++x) {
            PreviewCell& cell = cells[size_t(z) * regions + size_t(x)];
            cell.humidity = 0.5f;
            // Warm annual mean: the white cover must come from the stored
            // ice-sheet feature, not from the snow temperature field.
            cell.temperatureC = 18.0f;
            cell.landHeightM = 60;
            if (x >= regions / 2) cell.features = TerrainOp::Sheet;
            // Water inside the ice sheet must freeze to the white surface,
            // not punch a blue hole through it. The generator may leave both
            // SEA_ICE and ICE_SHEET on the same cold water region.
            if ((x == 4 || x == 6) && z == 4) {
                cell.flags |= PreviewCell::Wet;
                cell.features.operations.add(TerrainOp::ThinIce);
            }
            // A lake beside the ice keeps its normal blue water.
            if (x == 1 && z == 4) {
                cell.flags |= PreviewCell::Wet;
                cell.land = int8_t(LandType::DEEP_WATER);
            }
        }
    }

    const auto cellAt = [&](int x, int z) {
        return cellAtCanonical(cells, regions, regions, x, z);
    };
    preview_symbols::Data riverData;
    preview_symbols::RiverPath iceRiver;
    iceRiver.reach = 1;
    iceRiver.points = {{6.0f * 128.0f + 64.0f, 3.0f * 128.0f + 64.0f, 12.0f},
                       {6.0f * 128.0f + 64.0f, 5.0f * 128.0f + 64.0f, 12.0f}};
    riverData.rivers.push_back(iceRiver);
    preview_symbols::RiverPath landRiver;
    landRiver.reach = 2;
    landRiver.points = {{1.0f * 128.0f + 64.0f, 6.0f * 128.0f + 64.0f, 12.0f},
                        {1.0f * 128.0f + 64.0f, 7.0f * 128.0f + 64.0f, 12.0f}};
    riverData.rivers.push_back(landRiver);

    Request request = makeRequest(regions, regions, 0, 0, regions, regions,
                                  pixels, pixels, cellAt);
    request.smoothSurface = true;
    request.illustratedAtlas = true;
    request.drawSymbols = true;
    request.symbols = &riverData;
    request.outline = false;
    const Image image = preview_raster::rasterize(request);
    CHECK(!image.empty());

    const int step = pixels / regions;
    const Color ice =
        pixelColor(image, 6 * step + step / 2, 4 * step + step / 2);
    CHECK(ice.r > 205);
    CHECK(ice.g > 210);
    CHECK(ice.b > 215);

    // Water not covered by land ice keeps its blue atlas colour.
    const Color lake =
        pixelColor(image, 1 * step + step / 2, 4 * step + step / 2);
    CHECK(lake.b > lake.g);
    CHECK(lake.g > lake.r);

    // Rivers crossing the ice sheet are buried; the same reach over open
    // land still draws its blue stroke.
    bool hiddenIceRiver = false;
    for (int y = 240; y <= 340; ++y)
        for (int x = 400; x <= 432; ++x) {
            const Color pixel = pixelColor(image, x, y);
            if (pixel.b > pixel.r + 40 && pixel.b > pixel.g + 30)
                hiddenIceRiver = true;
        }
    CHECK(!hiddenIceRiver);
    bool visibleLandRiver = false;
    for (int y = 430; y <= 465; ++y)
        for (int x = 88; x <= 104; ++x) {
            const Color pixel = pixelColor(image, x, y);
            if (pixel.b > pixel.r + 40 && pixel.b > pixel.g + 30)
                visibleLandRiver = true;
        }
    CHECK(visibleLandRiver);

    // The ice border joins the same interpolated surface as the rest of the
    // atlas: no single pixel step jumps from green straight to white.
    const int row = 4 * step + step / 2;
    int largestJump = 0;
    for (int x = 4 * step - 8; x < 4 * step + 8; ++x) {
        const Color left = pixelColor(image, x, row);
        const Color right = pixelColor(image, x + 1, row);
        const int leftLuminance = (left.r + left.g + left.b) / 3;
        const int rightLuminance = (right.r + right.g + right.b) / 3;
        largestJump =
            std::max(largestJump, std::abs(leftLuminance - rightLuminance));
    }
    CHECK(largestJump < 24);
}

TEST(preview_sphere_atlas_mips_clamp_and_fold_symmetry) {
    constexpr int width = 16;
    constexpr int height = 16;
    std::vector<uint8_t> base(size_t(width) * height * 4, 0);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            auto* pixel = &base[(size_t(y) * width + x) * 4];
            pixel[0] = uint8_t(x * 14 + 8);
            pixel[1] = uint8_t(y * 14 + 8);
            pixel[2] = uint8_t((x + y) * 7);
            pixel[3] = 255;
        }
    }

    std::vector<uint8_t> pixels = base;
    CHECK(preview_raster::appendClampedMipmaps(pixels, width, height, {}));
    // Every mip level of the sphere atlas folds each square edge onto itself,
    // or the octahedral mesh shows a meridian seam where it sews the two
    // halves of that edge together.
    preview_raster::symmetrizeSphereAtlasEdges(pixels, width, height);
    size_t offset = 0;
    int levelWidth = width;
    int levelHeight = height;
    int levels = 0;
    while (offset + size_t(levelWidth) * size_t(levelHeight) * 4 <=
           pixels.size()) {
        for (int y = 0; y < levelHeight; ++y) {
            for (int x = 0; x < levelWidth; ++x) {
                int px = x;
                int py = y;
                if (x == 0 || x == levelWidth - 1) {
                    py = levelHeight - 1 - y;
                } else if (y == 0 || y == levelHeight - 1) {
                    px = levelWidth - 1 - x;
                } else {
                    continue;
                }
                const auto* a =
                    &pixels[offset + (size_t(y) * levelWidth + x) * 4];
                const auto* b =
                    &pixels[offset + (size_t(py) * levelWidth + px) * 4];
                EQUAL(int(a[0]), int(b[0]), "fold red");
                EQUAL(int(a[1]), int(b[1]), "fold green");
                EQUAL(int(a[2]), int(b[2]), "fold blue");
            }
        }
        ++levels;
        offset += size_t(levelWidth) * size_t(levelHeight) * 4;
        levelWidth = std::max(1, levelWidth / 2);
        levelHeight = std::max(1, levelHeight / 2);
        if (levelWidth == 1 && levelHeight == 1) break;
    }
    CHECK(levels > 1);

    // Symmetrizing must not disturb the interior of the chart.
    const size_t interior =
        (size_t(height / 2) * width + size_t(width / 2)) * 4;
    EQUAL(int(pixels[interior + 0]), int(base[interior + 0]), "interior red");
    EQUAL(int(pixels[interior + 1]), int(base[interior + 1]), "interior green");
    EQUAL(int(pixels[interior + 2]), int(base[interior + 2]), "interior blue");
}

TEST(preview_surface_sphere_columns_clamp_at_the_atlas_edge) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    World world{};
    world.width = 2;
    world.height = 2;
    world.genSettings = WorldGenSettings::fromSeed(90);
    world.generatorVersion = WorldMeta::GeneratorVersion;
    world.setShape(WorldShape::SphereOctahedral);
    world.regions.resize(4);
    for (int z = 0; z < 2; ++z) {
        for (int x = 0; x < 2; ++x) {
            auto& region = world.regions[size_t(z) * 2 + size_t(x)];
            region = test::regionAt(SEA_LEVEL_Y + 40);
            region.coord = {unsigned(x), unsigned(z)};
            region.land = LandType::PLAINS;
            region.humidity = .6f;
            region.temperature_c = 12.f;
            region.vegetation = VegetationType::GRASS;
        }
    }
    test::bindSelector(world);
    CHECK(world.isSphere());

    preview_surface::Sampler map(world, assets,
                                 std::make_shared<SurfaceInputCache>(16));
    const auto source = map.source();
    const int edge = 2 * WorldWrap::RegionSize - 1;
    // A sample one tile past the atlas edge repeats the edge column instead
    // of wrapping to the opposite edge and drawing a hard seam.
    bool sawOppositeDifference = false;
    for (int z = 8; z < edge; z += 24) {
        const auto inside = source.column(edge, z);
        const auto outside = source.column(edge + 1, z);
        EQUAL(outside.height, inside.height, "clamped height");
        EQUAL(outside.waterDepth, inside.waterDepth, "clamped water");
        EQUAL(outside.ice, inside.ice, "clamped ice");
        const auto opposite = source.column(0, z);
        if (opposite.height != inside.height ||
            opposite.waterDepth != inside.waterDepth)
            sawOppositeDifference = true;
    }
    CHECK(sawOppositeDifference);
}
