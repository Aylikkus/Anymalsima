#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

#include "test.hpp"
#include "world/generation/features/context.hpp"
#include "world/preview/preview_atlas.hpp"
#include "world/preview/preview_build.hpp"
#include "world/preview/preview_raster.hpp"
#include "world/preview/preview_symbols.hpp"
#include "world/world_wrap.hpp"

namespace {

using preview_atlas::Config;
using preview_atlas::Input;
using preview_atlas::Output;
using preview_atlas::Streamer;
using preview_symbols::Data;
using preview_symbols::LandmarkTree;
using preview_symbols::RiverPath;
using preview_symbols::RiverPoint;
using preview_symbols::RiverSegmentInput;
using preview_symbols::RiverSegmentSink;
using preview_symbols::RiverSegmentSource;
using preview_symbols::RiverSpanRef;
using preview_symbols::StitchStats;

preview_raster::Image solidImage(int width, int height, uint8_t value) {
    preview_raster::Image image;
    image.width = width;
    image.height = height;
    image.rgba.assign(size_t(width) * size_t(height) * 4, value);
    image.wet.assign(size_t(width) * size_t(height), 0);
    image.families.assign(size_t(width) * size_t(height), 0);
    return image;
}

PreviewCell landCell() {
    PreviewCell cell;
    cell.height = 0.55f;
    cell.humidity = 0.4f;
    cell.temperatureC = 12.0f;
    cell.land = int8_t(LandType::PLAINS);
    cell.vegetation = int8_t(VegetationType::GRASS);
    return cell;
}

RiverSegmentSource generatedReaches(uint32_t reaches, uint32_t spansPerReach) {
    return [reaches, spansPerReach](const RiverSegmentSink& sink) {
        for (uint32_t reach = 1; reach <= reaches; ++reach) {
            const int z = int(reach) * 12;
            for (uint32_t span = 0; span < spansPerReach; ++span) {
                sink({int(span), z, int(span + 1), z, 1.0f, 1.0f, reach});
            }
        }
    };
}

void waitUntil(const std::function<bool()>& predicate, double seconds) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::duration<double>(seconds);
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

}  // namespace

TEST(preview_sphere_stage_atlas_keeps_temperature_snow) {
    constexpr int regions = 8;
    auto stage = std::make_shared<PreviewStage>();
    stage->kind = PreviewStageKind::Climate;
    stage->width = stage->height = regions;
    stage->shape = WorldShape::SphereOctahedral;
    stage->wrapZ = true;
    stage->sampleWidth = stage->sampleHeight = regions;
    stage->minTempC = -40.f;
    stage->maxTempC = 50.f;
    stage->cells.resize(size_t(regions) * regions);
    for (auto& cell : stage->cells) {
        cell.height = 0.52f;
        cell.humidity = 0.4f;
        cell.temperatureC = -24.0f;
        cell.landHeightSeaM = 40;
        cell.landHeightM = SEA_LEVEL_Y + 40;
        cell.land = int8_t(LandType::PLAINS);
        cell.vegetation = int8_t(VegetationType::GRASS);
    }
    preview_build::AtlasInput source;
    source.stage = stage;
    source.featureSeed = 7;
    preview_atlas::Input build;
    build.pixelWidth = build.pixelHeight = 64;
    const auto output =
        preview_build::buildAtlasFrame(source, build, [] { return false; });
    CHECK(output.success);
    CHECK(output.image && !output.image->empty());
    const auto& rgba = output.image->rgba;
    const size_t center = (size_t(32) * 64 + 32) * 4;
    CHECK(rgba[center] > 200);
    CHECK(rgba[center + 1] > 205);
    CHECK(rgba[center + 2] > 205);
}

TEST(preview_river_stitch_indexes_open_endpoints) {
    StitchStats one;
    const auto single = preview_symbols::stitchRiverPathsFrom(
        generatedReaches(1, 64), WorldWrap{}, &one);
    CHECK(single.size() == 1);
    CHECK(single[0].points.size() == 65);
    CHECK(one.spans == 64);
    CHECK(one.paths == 1);
    CHECK(one.endpointComparisons <= one.spans * 4);

    StitchStats doubled;
    const auto many = preview_symbols::stitchRiverPathsFrom(
        generatedReaches(128, 64), WorldWrap{}, &doubled);
    CHECK(many.size() == 128);
    CHECK(doubled.spans == 128 * 64);
    CHECK(doubled.paths == 128);
    // Unrelated reaches occupy separate buckets: doubling the reach count must
    // not double the endpoint work per span the way a full scan did.
    const double singlePerSpan =
        double(one.endpointComparisons) / double(one.spans);
    const double doubledPerSpan =
        double(doubled.endpointComparisons) / double(doubled.spans);
    CHECK(doubledPerSpan <= singlePerSpan * 2.0 + 2.0);
    CHECK(doubled.endpointComparisons < doubled.spans * 8);
}

TEST(preview_river_stitch_preserves_forks_mouths_and_seams) {
    // A trunk and two separate tributary reaches stay separate paths. The
    // shared reach is stored once even though both tributaries feed it.
    std::vector<RiverSegmentInput> segments{
        {0, 0, 10, 0, 1.0f, 1.0f, 1},
        {10, 0, 20, 0, 1.0f, 1.0f, 1},
        {5, -5, 10, 0, 0.5f, 0.5f, 2},
        {15, 5, 10, 0, 0.5f, 0.5f, 3},
    };
    const auto fork = preview_symbols::stitchRiverPaths(segments, WorldWrap{});
    CHECK(fork.size() == 3);
    CHECK(fork[0].reach == 1);
    CHECK(fork[0].points.size() == 3);
    CHECK(fork[1].reach == 2);
    CHECK(fork[2].reach == 3);

    // Two distributaries in one reach split at the same fork. The first
    // continues the trunk; the second cannot join an interior point, so it
    // starts a separate mouth instead of doubling back to the fork.
    std::vector<RiverSegmentInput> delta{
        {0, 0, 10, 0, 1.0f, 1.0f, 7},
        {10, 0, 20, 5, 1.0f, 0.7f, 7},
        {10, 0, 20, -5, 1.0f, 0.7f, 7},
    };
    const auto mouths = preview_symbols::stitchRiverPaths(delta, WorldWrap{});
    CHECK(mouths.size() == 2);
    CHECK(mouths[0].points.size() == 3);
    CHECK(mouths[1].points.size() == 2);

    // A reach crossing the X seam joins through its wrapped image.
    std::vector<RiverSegmentInput> seam{
        {510, 0, 512, 0, 1.0f, 1.0f, 9},
        {0, 0, 2, 0, 1.0f, 1.0f, 9},
    };
    const auto joined =
        preview_symbols::stitchRiverPaths(seam, WorldWrap::fromRegions(4, 4));
    CHECK(joined.size() == 1);
    CHECK(joined[0].points.size() == 3);
    CHECK(std::abs(joined[0].points.back().x - 514.0f) < 1e-4f);
}

TEST(preview_symbol_index_queries_only_the_visible_window) {
    Data data;
    RiverPath near;
    near.reach = 1;
    near.points = {{10.0f, 10.0f, 4.0f}, {11.0f, 10.0f, 4.0f}};
    RiverPath far;
    far.reach = 2;
    far.points = {{500.0f, 500.0f, 4.0f}, {501.0f, 500.0f, 4.0f}};
    RiverPath seam;
    seam.reach = 3;
    seam.points = {{510.0f, 10.0f, 4.0f}, {514.0f, 10.0f, 4.0f}};
    data.rivers = {near, far, seam};
    data.landmarkTrees = {
        {10.0, 10.0, 2.0f}, {500.0, 500.0, 2.0f}, {511.0, 10.0, 2.0f}};
    const WorldWrap wrap = WorldWrap::fromRegions(4, 4);
    data.buildSpatialIndex(wrap);
    CHECK(data.riverIndex.valid());
    CHECK(data.landmarkIndex.valid());

    std::vector<RiverSpanRef> refs;
    data.queryRivers(9.0, 9.0, 12.0, 12.0, 0.0, refs);
    CHECK(refs.size() == 1);
    CHECK(refs[0].path == 0);

    // The seam path is canonically near tile zero too, so a window on the
    // left edge must find the unwrapped copy.
    data.queryRivers(0.0, 9.0, 4.0, 12.0, 0.0, refs);
    CHECK(refs.size() == 1);
    CHECK(refs[0].path == 2);

    std::vector<uint32_t> marks;
    data.landmarkIndex.query(0.0, 9.0, 4.0, 12.0, marks);
    CHECK(marks.size() == 1);
    CHECK(marks[0] == 2);
    data.landmarkIndex.query(9.0, 9.0, 12.0, 12.0, marks);
    CHECK(marks.size() == 1);
    CHECK(marks[0] == 0);
}

TEST(preview_raster_honours_worker_cancellation) {
    const PreviewCell land = landCell();
    const auto cellAt = [land](int, int) { return land; };
    preview_raster::Request request;
    request.regionsX = 64;
    request.regionsZ = 64;
    request.wrap = WorldWrap::fromRegions(64, 64);
    request.x0 = 0.0;
    request.z0 = 0.0;
    request.x1 = 64.0;
    request.z1 = 64.0;
    request.pixelWidth = 512;
    request.pixelHeight = 512;
    request.samplesPerRegion = 4;
    request.outline = true;
    request.cellAt = cellAt;
    request.cancelled = []() { return true; };

    const auto sampled = preview_raster::rasterize(request);
    CHECK(sampled.empty());

    request.samplesPerRegion = 0;
    request.maxRefinedPixels = 4096;
    request.refineSamplesPerAxis = 3;
    request.drawSymbols = true;
    const auto atlas = preview_raster::rasterize(request);
    CHECK(atlas.empty());
}

TEST(preview_spatial_symbols_match_the_full_symbol_pass) {
    Data data;
    RiverPath path;
    path.reach = 5;
    path.points = {{140.0f, 150.0f, 6.0f}, {260.0f, 160.0f, 3.0f}};
    data.rivers.push_back(path);
    data.landmarkTrees.push_back({190.0, 190.0, 12.0f});
    const WorldWrap wrap = WorldWrap::fromRegions(8, 8);
    data.buildSpatialIndex(wrap);

    const PreviewCell land = landCell();
    const auto cellAt = [land](int, int) { return land; };
    preview_raster::Request request;
    request.regionsX = 8;
    request.regionsZ = 8;
    request.wrap = wrap;
    request.x0 = 0.5;
    request.z0 = 0.5;
    request.x1 = 2.5;
    request.z1 = 2.5;
    request.pixelWidth = 192;
    request.pixelHeight = 192;
    request.outline = false;
    request.drawSymbols = true;
    request.overheadSymbols = true;
    request.symbols = &data;
    request.cellAt = cellAt;

    request.spatialSymbols = false;
    const auto full = preview_raster::rasterize(request);
    request.spatialSymbols = true;
    const auto indexed = preview_raster::rasterize(request);
    CHECK(!full.empty());
    CHECK(full.width == indexed.width);
    CHECK(full.rgba.size() == indexed.rgba.size());
    size_t changed = 0;
    for (size_t i = 0; i < full.rgba.size(); ++i)
        if (full.rgba[i] != indexed.rgba[i]) ++changed;
    // The indexed query returns the same local geometry, so only antialiasing
    // bookkeeping should differ (and in practice none does).
    CHECK(changed <= full.rgba.size() / 200);
}

TEST(preview_atlas_publishes_latest_and_reuses_symbols) {
    Streamer atlas;
    atlas.configure(Config{false, 8u << 20});
    std::vector<Input> builds;
    atlas.setBuilder([&](const Input& input, const std::function<bool()>&) {
        builds.push_back(input);
        Output output;
        output.success = true;
        output.symbols =
            input.symbols ? input.symbols : std::make_shared<Data>();
        output.image = std::make_shared<preview_raster::Image>(
            solidImage(input.pixelWidth, input.pixelHeight, 90));
        output.terrainRgba = output.image->rgba;
        return output;
    });

    CHECK(atlas.request(1, 64, 64));
    CHECK(atlas.pump(4) == 1);
    CHECK(builds.size() == 1);
    CHECK(!builds.back().symbols);

    CHECK(!atlas.request(1, 64, 64));
    CHECK(atlas.pump(4) == 0);

    CHECK(atlas.request(1, 128, 64));
    CHECK(atlas.pump(1) == 1);
    CHECK(builds.size() == 2);
    CHECK(builds.back().symbols != nullptr);
    CHECK(atlas.stats().completed == 2);

    // A new generation drops the old symbols and image before building.
    CHECK(atlas.request(2, 64, 64));
    CHECK(atlas.pump(1) == 1);
    CHECK(builds.size() == 3);
    CHECK(builds.back().generation == 2);
    CHECK(!builds.back().symbols);
    uint64_t serial = 0;
    const auto result = atlas.result(&serial);
    CHECK(result != nullptr);
    CHECK(result->generation == 2);
    CHECK(result->width == 64);
    CHECK(result->terrainRgba == result->image->rgba);

    CHECK(serial == result->serial);
}

TEST(preview_atlas_coalesces_rapid_size_changes) {
    Streamer atlas;
    atlas.configure(Config{false, 8u << 20});
    int builds = 0;
    std::vector<Input> seen;
    atlas.setBuilder([&](const Input& input, const std::function<bool()>&) {
        ++builds;
        seen.push_back(input);
        Output output;
        output.success = true;
        output.image = std::make_shared<preview_raster::Image>(
            solidImage(input.pixelWidth, input.pixelHeight, 30));
        return output;
    });
    atlas.request(7, 64, 64);
    atlas.request(7, 96, 96);
    atlas.request(7, 160, 160);
    CHECK(atlas.pump(4) == 1);
    CHECK(builds == 1);
    CHECK(seen.back().pixelWidth == 160);
    const auto result = atlas.result();
    CHECK(result != nullptr);
    CHECK(result->width == 160);
}

TEST(preview_atlas_failed_target_stays_terminal) {
    Streamer atlas;
    atlas.configure(Config{false, 8u << 20});
    int builds = 0;
    atlas.setBuilder([&](const Input&, const std::function<bool()>&) {
        ++builds;
        Output failed;
        failed.success = false;
        return failed;
    });
    CHECK(atlas.request(1, 32, 32));
    CHECK(atlas.pump(1) == 0);
    CHECK(builds == 1);
    CHECK(atlas.stats().state == preview_atlas::State::Failed);
    // The same failed target is terminal and does not rebuild every frame.
    CHECK(!atlas.request(1, 32, 32));
    CHECK(atlas.pump(4) == 0);
    CHECK(builds == 1);
    // A different viewport target is still attempted once.
    CHECK(atlas.request(1, 64, 64));
    CHECK(atlas.pump(1) == 0);
    CHECK(builds == 2);
}

TEST(preview_atlas_cancels_slow_worker_and_drops_late_frames) {
    Streamer atlas;
    atlas.configure(Config{true, 8u << 20});
    std::atomic<bool> firstStarted{false};
    std::atomic<bool> firstCancelled{false};
    std::atomic<bool> sourceCancelledOnResize{true};
    std::atomic<int> calls{0};
    atlas.setBuilder(
        [&](const Input& input, const std::function<bool()>& cancelled) {
            const int call = ++calls;
            if (call == 1) {
                firstStarted = true;
                while (!cancelled()) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                sourceCancelledOnResize = input.sourceCancelled();
                firstCancelled = true;
                Output failed;
                failed.success = false;
                return failed;
            }
            // Later builds complete quickly with the latest requested size.
            Output output;
            output.success = true;
            output.image = std::make_shared<preview_raster::Image>(
                solidImage(input.pixelWidth, input.pixelHeight, 40));
            return output;
        });

    atlas.request(10, 64, 64);
    waitUntil([&]() { return firstStarted.load(); }, 2.0);
    CHECK(firstStarted.load());
    // A viewport replacement cancels the old frame and coalesces to the new
    // size instead of queueing both.
    atlas.request(10, 128, 96);
    waitUntil(
        [&]() {
            const auto result = atlas.result();
            return result && result->generation == 10 && result->width == 128;
        },
        4.0);
    const auto result = atlas.result();
    CHECK(result != nullptr);
    CHECK(result->generation == 10);
    CHECK(result->width == 128);
    CHECK(result->height == 96);
    CHECK(firstCancelled.load());
    CHECK(!sourceCancelledOnResize.load());
    CHECK(atlas.stats().staleDrops >= 1);

    // Back/regeneration joins the worker before releasing its inputs.
    atlas.request(11, 32, 32);
    waitUntil(
        [&]() {
            const auto next = atlas.result();
            return next && next->generation == 11;
        },
        4.0);
    const auto next = atlas.result();
    CHECK(next != nullptr);
    CHECK(next->generation == 11);
    atlas.invalidate(12);
    CHECK(atlas.result() == nullptr);
}

TEST(preview_feature_snapshot) {
    World world{};
    world.genSettings = WorldGenSettings::fromSeed(42);
    world.featureContext = features::bindContext(
        features::compile({}), world.shape, world.genSettings.feature_seed);
    std::weak_ptr<const features::Context> held = world.featureContext;
    preview_build::AtlasInput atlas;
    preview_build::RegionalInput regional;
    atlas.capture(&world, {});
    regional.capture(&world, {});
    CHECK(atlas.featureContext == world.featureContext);
    CHECK(regional.featureContext == world.featureContext);
    EQUAL(regional.featureSeed, uint32_t(world.genSettings.feature_seed),
          "completed world");
    auto stage = std::make_shared<PreviewStage>(
        preview_stage::milestone(PreviewStageKind::Hydrology));
    stage->featureContext =
        features::bindContext(features::compile({}), world.shape, -1);
    world.featureContext.reset();
    CHECK(!held.expired());
    atlas.capture(nullptr, stage);
    CHECK(!held.expired());
    regional.capture(nullptr, stage);
    CHECK(held.expired());
    CHECK(atlas.featureContext == stage->featureContext);
    CHECK(regional.featureContext == stage->featureContext);
    EQUAL(atlas.featureSeed, UINT32_MAX, "milestone keeps seed");
    CHECK(!atlas.world && !regional.world);
}

TEST(preview_atlas_rebuilds_on_presentation_revision) {
    Streamer atlas;
    atlas.configure(Config{false, 8u << 20});
    std::vector<Input> builds;
    atlas.setBuilder([&](const Input& input, const std::function<bool()>&) {
        builds.push_back(input);
        Output output;
        output.success = true;
        output.symbols =
            input.symbols ? input.symbols : std::make_shared<Data>();
        output.image = std::make_shared<preview_raster::Image>(
            solidImage(input.pixelWidth, input.pixelHeight, 70));
        return output;
    });
    CHECK(atlas.request(5, 64, 64, 11));
    CHECK(atlas.pump(1) == 1);
    CHECK(builds.size() == 1);
    CHECK(builds.back().presentationRevision == 11);
    CHECK(!atlas.request(5, 64, 64, 11));
    CHECK(atlas.pump(1) == 0);
    const auto first = atlas.result();
    CHECK(first && first->matches(5, 64, 64, 11));
    CHECK(!first->matches(5, 64, 64, 12));

    CHECK(atlas.request(5, 64, 64, 12));
    CHECK(atlas.pump(1) == 1);
    CHECK(builds.size() == 2);
    CHECK(builds.back().presentationRevision == 12);
    CHECK(!builds.back().symbols);
    const auto second = atlas.result();
    CHECK(second && second->presentationRevision == 12);
    CHECK(second->symbols != first->symbols);

    CHECK(atlas.request(5, 96, 96, 12));
    CHECK(atlas.pump(1) == 1);
    CHECK(builds.size() == 3);
    CHECK(builds.back().symbols == second->symbols);
    CHECK(atlas.result()->matches(5, 96, 96, 12));
}
