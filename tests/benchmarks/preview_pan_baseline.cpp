// CPU replay of the creation menu's atlas, regional and site builders.
// preview_pan_baseline [seed] [width] [height] [atlas [sphere|torus]]
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include "core/measurement.hpp"
#include "flora_assets.hpp"
#include "states/world_entry.hpp"
#include "world/generation/world_generator.hpp"
#include "world/preview/preview_build.hpp"
#include "world/save/save_catalog.hpp"
#include "world/trees/tree_generator.hpp"

namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

double ms(Clock::duration elapsed) {
    return std::chrono::duration<double, std::milli>(elapsed).count();
}

void report(const char* label, std::vector<double> values) {
    if (values.empty()) return;
    std::sort(values.begin(), values.end());
    const auto percentile = [&](double fraction) {
        return values[size_t(fraction * double(values.size() - 1))];
    };
    std::printf("%-31s p50 %8.3f p95 %8.3f p99 %8.3f max %8.3f ms (n=%zu)\n",
                label, percentile(.5), percentile(.95), percentile(.99),
                values.back(), values.size());
}

uint64_t hashPixels(const preview_raster::Image& image) {
    uint64_t hash = 14695981039346656037ull;
    for (uint8_t byte : image.rgba) {
        hash ^= byte;
        hash *= 1099511628211ull;
    }
    return hash;
}
}  // namespace

int main(int argc, char** argv) {
    const uint64_t seed = argc > 1 ? std::stoull(argv[1]) : 2296655828246361127;
    WorldGenSettings settings = WorldGenSettings::fromSeed(seed);
    settings.width = argc > 2 ? std::stoi(argv[2]) : 128;
    settings.height = argc > 3 ? std::stoi(argv[3]) : settings.width;
    const bool planet = argc > 5 && std::string_view(argv[4]) == "atlas";
    if (planet && std::string_view(argv[5]) != "sphere" &&
        std::string_view(argv[5]) != "torus") {
        std::fprintf(stderr, "Expected sphere or torus\n");
        return 1;
    }
    if (planet) std::printf("Planet %s, 1536 px long edge\n", argv[5]);
    if (planet)
        settings.setShape(std::string_view(argv[5]) == "sphere"
                              ? WorldShape::SphereOctahedral
                              : WorldShape::Torus);
    const auto running = [] { return false; };
    std::printf("seed %llu dimensions %dx%d regions\n",
                static_cast<unsigned long long>(seed), settings.width,
                settings.height);
    test::FloraAssets assets;
    test::loadAllContent(assets);
    WorldGenerator generator;
    const auto generationStart = Clock::now();
    World world = generator.generate(settings, &assets, running);
    if (world.regions.empty()) return 1;
    std::printf("Generation %.3f ms\n", ms(Clock::now() - generationStart));

    preview_build::AtlasInput atlasInput;
    atlasInput.world = &world;
    atlasInput.assets = &assets;
    atlasInput.featureSeed = settings.feature_seed;
    preview_atlas::Input atlasRequest;
    atlasInput.planet = planet;
    const int pixels = planet ? 1536 : 800;
    const int longSide = std::max(world.width, world.height);
    atlasRequest.pixelWidth = pixels * world.width / longSide;
    atlasRequest.pixelHeight = pixels * world.height / longSide;
    const auto atlasStart = Clock::now();
    const auto atlas =
        preview_build::buildAtlasFrame(atlasInput, atlasRequest, running);
    std::printf("Generation + atlas %.3f ms\n",
                ms(Clock::now() - generationStart));
    if (!atlas.success || !atlas.symbols) return 1;
    std::printf(
        "Final atlas %.3f ms, RGBA %016llx, %zu ordinary / %zu landmark "
        "trees\n",
        ms(Clock::now() - atlasStart),
        static_cast<unsigned long long>(hashPixels(*atlas.image)),
        atlas.symbols->trees.size(), atlas.symbols->landmarkTrees.size());
    anym::measure::snapshot(
        "after final atlas",
        atlas.image->rgba.capacity() + atlas.terrainRgba.capacity() +
            atlas.image->wet.capacity() + atlas.image->families.capacity() +
            atlas.symbols->riverIndex.bytes() +
            atlas.symbols->landmarkIndex.bytes());
    if (argc > 4 && std::string_view(argv[4]) == "atlas") {
        anym::measure::dump();
        return 0;
    }

    const auto inputs = std::make_shared<SurfaceInputCache>(256);
    auto input = [&] {
        preview_build::RegionalInput result;
        result.world = &world;
        result.assets = &assets;
        result.featureSeed = settings.feature_seed;
        result.symbols = atlas.symbols;
        result.landmarks = atlas.landmarks;
        result.surfaceInputs = inputs;
        return result;
    };
    auto backdropInput = input();
    std::array detailInputs{input(), input()};
    preview_regional::Config config;
    config.workers = detailInputs.size();
    config.regionsPerTile = 2;
    config.clockwiseVisible = true;
    config.samplesPerRegion = 8;
    config.maxCacheBytes = 24u << 20;
    preview_regional::Streamer detail;
    detail.configure(config);
    detail.setBuilder([&](const auto& build, auto& image) {
        return preview_build::buildRegionalTile(detailInputs[build.worker],
                                                build, image);
    });
    detail.setSource({world.width, world.height, world.wrap(), 1});

    config = {};
    config.workers = 1;
    config.logicalPixelsPerRegion = 8;
    config.maxCacheBytes = 4u << 20;
    preview_regional::Streamer backdrop;
    backdrop.configure(config);
    backdrop.setBuilder([&](const auto& build, auto& image) {
        return preview_build::buildRegionalBackdrop(backdropInput, build,
                                                    image);
    });
    backdrop.setSource({world.width, world.height, world.wrap(), 1});

    using Uploaded = std::unordered_set<preview_regional::TileId,
                                        preview_regional::TileIdHash>;
    Uploaded detailed, coarse;
    size_t peakBytes = 0;
    size_t totalBytes = 0;
    auto upload = [&] {
        unsigned count = 0;
        size_t bytes = 0;
        const auto collect = [&](auto& streamer, auto& uploaded, bool prefetch,
                                 bool ordered = false) {
            const auto& plan = streamer.plan();
            for (const auto& p : prefetch ? plan.prefetch : plan.visible) {
                if (count == 8) break;
                if (uploaded.contains(p.id)) continue;
                const auto image = streamer.tile(p.id);
                if (!image ||
                    (count && bytes + image->rgba.size() > 512u << 10)) {
                    if (ordered && !streamer.unavailable(p.id)) break;
                    continue;
                }
                uploaded.insert(p.id);
                bytes += image->rgba.size();
                ++count;
            }
        };
        std::erase_if(detailed, [&](auto id) { return !detail.hasTile(id); });
        std::erase_if(coarse, [&](auto id) { return !backdrop.hasTile(id); });
        collect(backdrop, coarse, false);
        collect(detail, detailed, false, true);
        collect(backdrop, coarse, true);
        collect(detail, detailed, true);
        totalBytes += bytes;
        peakBytes = std::max(peakBytes, bytes);
    };

    auto request = [&](double x, double z) {
        detail.requestView({x, z, 800, 700, 1.f});
        backdrop.requestView({x, z, 267, 234, 1.f});
    };
    auto settle = [&] {
        const auto until = Clock::now() + 30s;
        const auto filled = [](const auto& plan, const auto& uploaded) {
            return std::all_of(
                plan.visible.begin(), plan.visible.end(),
                [&](const auto& p) { return uploaded.contains(p.id); });
        };
        while (Clock::now() < until) {
            upload();
            if (filled(detail.plan(), detailed) &&
                filled(backdrop.plan(), coarse))
                return true;
            std::this_thread::sleep_for(1ms);
        }
        return false;
    };

    auto replay = [&](const char* label, double x, double z, double dz) {
        for (const bool warm : {false, true}) {
            if (warm) {
                for (double dx : {20., 12., 4., 0.}) {
                    request(x + dx, z + dz * dx);
                    CHECK(settle());
                }
            }
            const size_t beginBytes = totalBytes;
            std::vector<double> frameCpu, frameCadence, firstStrip;
            std::unordered_map<preview_regional::TileId, Clock::time_point,
                               preview_regional::TileIdHash>
                waiting;
            Uploaded previousVisible;
            auto previousFrame = Clock::now();
            auto nextFrame = previousFrame;
            for (int frame = 0; frame < 120; ++frame) {
                const auto start = Clock::now();
                if (frame) frameCadence.push_back(ms(start - previousFrame));
                previousFrame = start;
                // Rightward drag, reversal, and diagonal crossing of both
                // wrapped axes. Keep the production 24 px/region projection.
                const int offset = std::min(frame, 119 - frame);
                const double dx = offset * .34;
                request(x + dx, z + dz * dx);
                Uploaded visible;
                bool entered = false;
                for (const auto& placement : detail.plan().visible) {
                    visible.insert(placement.id);
                    if (!previousVisible.contains(placement.id)) entered = true;
                }
                std::erase_if(waiting, [&](const auto& entry) {
                    return !visible.contains(entry.first);
                });
                if (entered)
                    for (auto id : visible)
                        if (!previousVisible.contains(id))
                            waiting.try_emplace(id, start);
                previousVisible = std::move(visible);
                upload();
                auto oldest = Clock::time_point::max();
                std::erase_if(waiting, [&](const auto& entry) {
                    if (!detailed.contains(entry.first)) return false;
                    oldest = std::min(oldest, entry.second);
                    return true;
                });
                if (oldest != Clock::time_point::max())
                    firstStrip.push_back(ms(Clock::now() - oldest));
                frameCpu.push_back(ms(Clock::now() - start));
                nextFrame += 16667us;
                std::this_thread::sleep_until(nextFrame);
            }
            const std::string prefix =
                std::string(label) + (warm ? " warm" : " cold");
            report((prefix + " frame CPU").c_str(), frameCpu);
            report((prefix + " frame cadence").c_str(), frameCadence);
            report((prefix + " arriving strip").c_str(), firstStrip);
            if (firstStrip.empty())
                std::printf("%s no newly visible tile arrived in motion\n",
                            prefix.c_str());
            std::printf("%s modelled upload bytes %zu\n", prefix.c_str(),
                        totalBytes - beginBytes);
        }
    };
    const auto initial = Clock::now();
    const double x = double(world.width) * .5;
    const double z = double(world.height) * .5;
    request(x, z);
    while (detailed.empty() && Clock::now() - initial < 30s) {
        upload();
        std::this_thread::sleep_for(1ms);
    }
    CHECK(!detailed.empty());
    std::printf("First detailed tile %.3f ms\n", ms(Clock::now() - initial));
    replay("drag/reversal", x, z, 0.0);
    replay("diagonal seam", -10.0, -10.0, 1.0);

    auto startSite = Clock::now();
    auto siteInput = input();
    preview_raster::Image siteImage;
    if (!preview_build::buildSiteImage(
            siteInput, {x - 2, z - 2, x + 2, z + 2, 64, 64, 16, running},
            siteImage))
        return 1;
    std::printf("First sampled site %.3f ms\n", ms(Clock::now() - startSite));

    WorldMeta meta;
    meta.setStartTile({unsigned(x * WorldWrap::RegionSize),
                       unsigned(z * WorldWrap::RegionSize)});
    meta.worldDays = save_catalog::NewWorldStartDay;
    const auto choose = Clock::now();
    const auto entry =
        prepareWorldEntry(world, assets, meta, atlas.landmarks.get());
    std::printf("Choose CPU preparation %.3f ms, %zu reused landmarks\n",
                ms(Clock::now() - choose), entry.landmarks.size());
    const auto stats = detail.stats();
    const auto baseStats = backdrop.stats();
    std::printf(
        "Cache bytes detail %zu / backdrop %zu, peaks %zu / %zu, "
        "modelled peak upload %zu B/frame\n",
        stats.cacheBytes, baseStats.cacheBytes, stats.highWaterBytes,
        baseStats.highWaterBytes, peakBytes);
    anym::measure::snapshot("after pan replay",
                            stats.cacheBytes + baseStats.cacheBytes);
    anym::measure::dump();
    return 0;
}
