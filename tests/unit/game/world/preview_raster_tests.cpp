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
#include "world/generation/surface_sampler.hpp"
#include "world/generation/world_generator.hpp"
#include "world/preview/preview_raster.hpp"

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
                                 region.hasFeature(FeatureMask::MARSH) ||
                                 region.previewRiver;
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
        if (region.previewRiver) cell.flags |= PreviewCell::PreviewRiver;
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
