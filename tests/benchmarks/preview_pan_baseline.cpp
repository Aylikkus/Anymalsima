// Dev tool: repeatable regional-preview pan latency at the production scale.
// Generates a world, then replays a drag, a reversal and a wrapped seam
// crossing through preview_regional. Cold and warm runs report how long the
// first visible tile takes to appear after a view request.
//
//   preview_pan_baseline [seed] [widthRegions] [heightRegions]
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

#include "core/measurement.hpp"
#include "test_assets.hpp"
#include "world/generation/world_generator.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/preview/preview_raster.hpp"
#include "world/preview/preview_regional.hpp"
#include "world/preview/preview_symbols.hpp"
#include "world/save/world_meta.hpp"

namespace {

void addBaselineRocks(test::Assets& assets) {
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

preview_raster::Request makeRequest(
    const World& world, const preview_symbols::Data& symbols,
    const preview_regional::Placement& placement) {
    preview_raster::Request request;
    request.regionsX = world.width;
    request.regionsZ = world.height;
    request.wrap = world.wrap();
    request.x0 = placement.regionX;
    request.z0 = placement.regionZ;
    request.x1 = placement.regionX + double(placement.regionsW);
    request.z1 = placement.regionZ + double(placement.regionsH);
    request.pixelWidth = placement.pixelWidth;
    request.pixelHeight = placement.pixelHeight;
    const int pixelsPerRegion =
        std::max(1, (placement.pixelWidth + placement.regionsW - 1) /
                        std::max(1, placement.regionsW));
    request.samplesPerRegion = std::clamp((pixelsPerRegion + 1) / 2, 6, 96);
    request.outline = true;
    request.drawSymbols = true;
    request.overheadSymbols = true;
    request.minimumRiverPixels = 1.25;
    request.featureSeed = world.genSettings.feature_seed;
    request.symbols = &symbols;
    request.spatialSymbols = true;

    const World* source = &world;
    const bool publishedWater =
        source->previewWater.size() == source->regions.size();
    request.cellAt = [source, publishedWater](int x, int z) {
        PreviewCell cell;
        const Region& region =
            source->regions[size_t(z) * size_t(source->width) + size_t(x)];
        cell.height = region.height;
        cell.humidity = region.humidity;
        cell.temperatureC = region.temperature_c;
        cell.landHeightSeaM = region.land_height_sea_m;
        cell.landHeightM = region.land_height_m;
        cell.features = uint32_t(region.features);
        cell.biome = int8_t(region.biome);
        cell.land = int8_t(region.land);
        cell.vegetation = int8_t(region.vegetation);
        cell.riverFlow = int8_t(region.river.flow);
        cell.riverStrength = region.river.strength;
        const bool wet =
            publishedWater
                ? source->previewWater[size_t(z) * size_t(source->width) +
                                       size_t(x)] != 0
                : region.land == LandType::DEEP_WATER ||
                      region.land == LandType::WATER ||
                      region.land == LandType::SHORE;
        if (wet) cell.flags |= PreviewCell::Wet;
        return cell;
    };

    if (!source->hydrology) return request;
    const WorldWrap wrap = source->wrap();
    request.tileAt = [source, wrap](int64_t x, int64_t z) {
        preview_raster::TileSample sample;
        const int64_t regionX = x / WorldWrap::RegionSize;
        const int64_t regionZ = z / WorldWrap::RegionSize;
        const size_t index =
            size_t(regionZ) * size_t(source->width) + size_t(regionX);
        if (index >= source->regions.size()) return sample;
        const Region& region = source->regions[index];
        sample.groundY = region.land_height_m;
        const auto water =
            source->hydrology->previewWaterAt(int(x), int(z), sample.groundY);
        sample.wet = water.wet();
        sample.waterSurfaceY = water.wet() ? water.surfaceY : -1;
        if (!sample.wet) return sample;

        const auto heightAt = [source, wrap](int64_t rx, int64_t rz) {
            if (wrap.enabled())
                rx = wrap.wrapRegion(rx);
            else
                rx = std::clamp<int64_t>(rx, 0, source->width - 1);
            if (wrap.wrapsZ())
                rz = wrap.wrapRegionZ(rz);
            else
                rz = std::clamp<int64_t>(rz, 0, source->height - 1);
            return source
                ->regions[size_t(rz) * size_t(source->width) + size_t(rx)]
                .land_height_m;
        };
        const double gx = double(x) / double(WorldWrap::RegionSize) - 0.5;
        const double gz = double(z) / double(WorldWrap::RegionSize) - 0.5;
        const int64_t ix = int64_t(std::floor(gx));
        const int64_t iz = int64_t(std::floor(gz));
        const double fx = gx - double(ix);
        const double fz = gz - double(iz);
        const double top = double(heightAt(ix, iz)) * (1.0 - fx) +
                           double(heightAt(ix + 1, iz)) * fx;
        const double bottom = double(heightAt(ix, iz + 1)) * (1.0 - fx) +
                              double(heightAt(ix + 1, iz + 1)) * fx;
        sample.depthGroundY = int(std::lround(top * (1.0 - fz) + bottom * fz));
        return sample;
    };
    return request;
}

double percentile(std::vector<double> values, double fraction) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const size_t index = std::min(
        values.size() - 1,
        size_t(std::clamp(fraction, 0.0, 1.0) * double(values.size() - 1)));
    return values[index];
}

struct Latency {
    std::vector<double> cold;
    std::vector<double> warm;

    void report(const char* label) const {
        auto line = [&](const char* kind, const std::vector<double>& values) {
            std::printf(
                "%-22s %-5s p50 %7.1f  p95 %7.1f  p99 %7.1f  "
                "max %7.1f ms (n=%zu)\n",
                label, kind, percentile(values, 0.50), percentile(values, 0.95),
                percentile(values, 0.99),
                values.empty()
                    ? 0.0
                    : *std::max_element(values.begin(), values.end()),
                values.size());
        };
        line("cold", cold);
        line("warm", warm);
    }
};

}  // namespace

int main(int argc, char** argv) {
    const uint64_t seed = argc > 1 ? std::stoull(argv[1]) : 90;
    WorldGenSettings settings = WorldGenSettings::fromSeed(seed);
    if (argc > 2) settings.width = std::stoi(argv[2]);
    if (argc > 3) settings.height = std::stoi(argv[3]);

    std::printf("seed %llu dimensions %dx%d regions\n",
                (unsigned long long)seed, settings.width, settings.height);
    test::Assets assets;
    addBaselineRocks(assets);
    WorldGenerator generator;
    World world = generator.generate(settings, &assets, [] { return false; });
    if (world.regions.empty()) {
        std::cerr << "generation produced no world\n";
        return 1;
    }

    preview_symbols::Data symbols;
    if (world.hydrology) {
        const GeneratedHydrology* hydrology = world.hydrology.get();
        const preview_symbols::RiverSegmentSource source =
            [hydrology](const preview_symbols::RiverSegmentSink& sink) {
                hydrology->forEachPreviewRiverSegment([&](const auto& span) {
                    sink({span.fromX, span.fromZ, span.toX, span.toZ,
                          span.radius0, span.radius1, span.reach});
                });
            };
        symbols.rivers =
            preview_symbols::stitchRiverPathsFrom(source, world.wrap());
        {
            anym::measure::ScopedPhase indexPhase("Preview atlas/river index");
            symbols.buildSpatialIndex(world.wrap());
        }
        anym::measure::noteScalar(
            "preview river index bytes",
            double(symbols.riverIndex.bytes() + symbols.landmarkIndex.bytes()));
    }

    preview_regional::Config config;
    config.async = false;
    config.regionsPerTile = 8;
    config.samplesPerRegion = 4;
    config.logicalPixelsPerRegion = 24;
    config.maxCacheBytes = 96u << 20;
    config.prefetchRing = 1;

    preview_regional::Streamer streamer;
    streamer.configure(config);
    streamer.setBuilder([&](const preview_regional::BuildRequest& build,
                            preview_raster::Image& image) {
        preview_raster::Request request =
            makeRequest(world, symbols, build.placement);
        image = preview_raster::rasterize(request);
        return !image.empty();
    });
    streamer.setSource({world.width, world.height, world.wrap(), 1});

    const int viewportW = 800;
    const int viewportH = 700;
    const double startX = double(world.width) * 0.5;
    const double startZ = double(world.height) * 0.5;

    auto requestAndWait = [&](double x, double z) {
        std::vector<preview_regional::TileId> pending;
        for (const auto& placement : streamer.plan().visible)
            if (!streamer.hasTile(placement.id))
                pending.push_back(placement.id);
        const auto start = std::chrono::steady_clock::now();
        streamer.requestView({x, z, viewportW, viewportH, 1.0f});
        for (const auto& placement : streamer.plan().visible)
            if (!streamer.hasTile(placement.id))
                pending.push_back(placement.id);
        if (pending.empty()) return 0.0;
        const auto settle = [&]() {
            for (const auto& id : pending)
                if (!streamer.hasTile(id)) return false;
            return true;
        };
        while (!settle()) {
            if (streamer.pump(1) == 0) break;
        }
        return std::chrono::duration<double, std::milli>(
                   std::chrono::steady_clock::now() - start)
            .count();
    };

    // Drag: ten steps right, then ten steps back over the same path.
    Latency drag;
    double x = startX;
    for (int i = 0; i < 10; ++i) {
        x += 2.0;
        drag.cold.push_back(requestAndWait(x, startZ));
    }
    for (int i = 0; i < 10; ++i) {
        x -= 2.0;
        drag.cold.push_back(requestAndWait(x, startZ));
    }
    // Warm pass over the same route.
    for (int i = 0; i < 10; ++i) {
        x += 2.0;
        drag.warm.push_back(requestAndWait(x, startZ));
    }
    for (int i = 0; i < 10; ++i) {
        x -= 2.0;
        drag.warm.push_back(requestAndWait(x, startZ));
    }
    drag.report("drag/reversal");

    // Seam: cross the wrapped X boundary from both sides.
    Latency seam;
    const double seamX = 2.0;
    for (int i = 0; i < 8; ++i) {
        seam.cold.push_back(requestAndWait(seamX - double(i), startZ));
    }
    for (int i = 0; i < 8; ++i) {
        seam.cold.push_back(requestAndWait(seamX + double(i), startZ));
    }
    for (int i = 0; i < 8; ++i) {
        seam.warm.push_back(requestAndWait(seamX - double(i), startZ));
    }
    for (int i = 0; i < 8; ++i) {
        seam.warm.push_back(requestAndWait(seamX + double(i), startZ));
    }
    seam.report("seam crossing");

    const auto stats = streamer.stats();
    std::printf(
        "cache bytes %zu high water %zu entries %zu built %llu hits %llu\n",
        stats.cacheBytes, stats.highWaterBytes, stats.cacheEntries,
        (unsigned long long)stats.builtTiles,
        (unsigned long long)stats.cacheHits);
    anym::measure::dump();
    return 0;
}
