#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

#include "flora_assets.hpp"
#include "test.hpp"
#include "test_assets.hpp"
#include "world/generation/features/context.hpp"
#include "world/generation/world_generation_task.hpp"
#include "world/generation/world_generator.hpp"
#include "world/preview/preview_stage.hpp"

namespace {
WorldGenSettings previewSettings(uint64_t seed, int regions = 4) {
    auto settings = WorldGenSettings::fromSeed(seed);
    settings.width = regions;
    settings.height = regions;
    return settings;
}

std::string cellContext(size_t index, const char* field) {
    return "region " + std::to_string(index) + " " + field;
}

void compareRegionToCell(const Region& region, const PreviewCell& cell,
                         size_t index, bool publishedWater) {
    EQUAL(cell.height, region.height, cellContext(index, "height"));
    EQUAL(cell.humidity, region.humidity, cellContext(index, "humidity"));
    EQUAL(cell.temperatureC, region.temperature_c,
          cellContext(index, "temperature"));
    EQUAL(cell.landHeightSeaM, region.land_height_sea_m,
          cellContext(index, "land height"));
    EQUAL(cell.landHeightM, region.land_height_m,
          cellContext(index, "land height metres"));
    EQUAL(cell.features, uint32_t(region.features),
          cellContext(index, "features"));
    EQUAL(cell.biome, int8_t(region.biome), cellContext(index, "biome"));
    EQUAL(cell.land, int8_t(region.land), cellContext(index, "land"));
    EQUAL(cell.vegetation, int8_t(region.vegetation),
          cellContext(index, "vegetation"));
    EQUAL(cell.riverFlow, int8_t(region.river.flow),
          cellContext(index, "river flow"));
    if (publishedWater) {
        EQUAL(cell.wet(),
              region.land == LandType::DEEP_WATER ||
                  region.land == LandType::WATER ||
                  region.land == LandType::SHORE,
              cellContext(index, "relief water"));
    }
}

std::vector<PreviewStageKind> expectedStages() {
    return {PreviewStageKind::Water,   PreviewStageKind::Relief,
            PreviewStageKind::Climate, PreviewStageKind::Waterways,
            PreviewStageKind::Biomes,  PreviewStageKind::Hydrology,
            PreviewStageKind::Final};
}

bool waitForFinish(WorldGenTask& task, const std::atomic<bool>& done,
                   std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        task.update();
        if (done.load()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}
}  // namespace

TEST(preview_stage_publishes_coherent_milestones) {
    test::Assets assets;
    const auto settings = previewSettings(90);
    std::vector<PreviewStage> stages;
    PreviewStageSink sink;
    sink.generationId = 42;
    sink.publish = [&](PreviewStage&& stage) {
        stages.push_back(std::move(stage));
    };

    WorldGenerator generator;
    const World world = generator.generate(
        settings, &assets, [] { return false; }, std::move(sink));
    CHECK(!world.regions.empty());

    std::vector<PreviewStageKind> kinds;
    for (const auto& stage : stages) {
        kinds.push_back(stage.kind);
        EQUAL(stage.generationId, uint64_t(42), "stage generation id");
        if (stage.hasCells() || stage.isWaterFrame()) {
            EQUAL(stage.width, settings.width, "stage width");
            EQUAL(stage.height, settings.height, "stage height");
        }
        if (stage.hasCells())
            EQUAL(stage.featureSeed, uint32_t(settings.feature_seed),
                  "stage feature seed");
    }
    EQUAL(kinds.size(), expectedStages().size(), "stage count");
    for (size_t i = 0; i < kinds.size(); ++i)
        CHECK(kinds[i] == expectedStages()[i]);

    CHECK(stages.front().isWaterFrame());
    CHECK(!stages.front().hasCells());
    for (size_t i = 1; i < stages.size(); ++i) {
        if (stages[i].isMilestoneOnly()) {
            CHECK(!stages[i].hasCells());
            continue;
        }
        EQUAL(stages[i].cells.size(), world.regions.size(), "stage cell count");
    }

    const PreviewStage& finalStage = stages.back();
    CHECK(finalStage.kind == PreviewStageKind::Final);
    for (size_t i = 0; i < world.regions.size(); ++i) {
        compareRegionToCell(world.regions[i], finalStage.cells[i], i, false);
        EQUAL(finalStage.cells[i].wet(), world.previewWater[i] != 0,
              cellContext(i, "final water"));
    }

    // Earlier stages own their pixels: a later generation cannot rewrite them.
    const PreviewStage relief = stages[1];
    const float savedHeight = relief.cells.front().height;
    WorldGenerator second;
    const World again =
        second.generate(settings, &assets, [] { return false; });
    CHECK(!again.regions.empty());
    EQUAL(relief.cells.front().height, savedHeight,
          "earlier relief stays immutable");
}

TEST(preview_stage_screen_bounded_summary_keeps_world_coordinates) {
    test::Assets assets;
    const auto settings = previewSettings(97);
    constexpr int maxX = 3;
    constexpr int maxY = 2;
    std::vector<PreviewStage> stages;
    PreviewStageSink sink;
    sink.generationId = 12;
    sink.maxCellsX = maxX;
    sink.maxCellsY = maxY;
    sink.publish = [&](PreviewStage&& stage) {
        stages.push_back(std::move(stage));
    };

    WorldGenerator generator;
    const World world = generator.generate(
        settings, &assets, [] { return false; }, std::move(sink));
    CHECK(!world.regions.empty());

    for (const auto& stage : stages) {
        if (!stage.hasCells()) continue;
        EQUAL(stage.width, settings.width, "world width stays exact");
        EQUAL(stage.height, settings.height, "world height stays exact");
        CHECK(stage.sampleWidth <= maxX);
        CHECK(stage.sampleHeight <= maxY);
        EQUAL(stage.cells.size(),
              size_t(stage.sampleWidth) * size_t(stage.sampleHeight),
              "bounded cell grid");
        // Every published sample maps back to the canonical region it was
        // copied from, and the accessor accepts full world coordinates.
        for (int sz = 0; sz < stage.sampleHeight; ++sz) {
            const int rz = stage.regionZForSample(sz);
            for (int sx = 0; sx < stage.sampleWidth; ++sx) {
                const int rx = stage.regionXForSample(sx);
                const PreviewCell& cell = stage.cellAt(rx, rz);
                const Region& region =
                    world.regions[size_t(rz) * size_t(settings.width) +
                                  size_t(rx)];
                EQUAL(cell.landHeightM, region.land_height_m,
                      cellContext(size_t(rz) * settings.width + rx,
                                  "bounded land height"));
            }
        }
    }

    const PreviewStage& finalStage = stages.back();
    CHECK(finalStage.hasCells());
    CHECK(finalStage.cells.size() < world.regions.size());
}

TEST(preview_stage_barrier_pauses_and_resumes) {
    test::Assets assets;
    const auto settings = previewSettings(91);
    std::mutex mutex;
    std::condition_variable cv;
    bool reachedRelief = false;
    bool resume = false;
    PreviewStage relief;
    std::vector<PreviewStageKind> order;

    PreviewStageSink sink;
    sink.generationId = 7;
    sink.publish = [&](PreviewStage&& stage) {
        std::unique_lock lock(mutex);
        order.push_back(stage.kind);
        if (stage.kind != PreviewStageKind::Relief) return;
        relief = std::move(stage);
        reachedRelief = true;
        cv.notify_all();
        cv.wait(lock, [&] { return resume; });
    };

    World world;
    std::thread worker([&] {
        WorldGenerator generator;
        world = generator.generate(
            settings, &assets, [] { return false; }, std::move(sink));
    });

    {
        std::unique_lock lock(mutex);
        CHECK(cv.wait_for(lock, std::chrono::seconds(10),
                          [&] { return reachedRelief; }));
        CHECK(relief.kind == PreviewStageKind::Relief);
        EQUAL(relief.cells.size(), size_t(settings.width) * settings.height,
              "published relief cells");
        resume = true;
    }
    cv.notify_all();
    worker.join();

    CHECK(!world.regions.empty());
    CHECK(!order.empty());
    CHECK(order.back() == PreviewStageKind::Final);
}

TEST(preview_stage_cancels_during_hydrology) {
    test::Assets assets;
    const auto settings = previewSettings(92);
    std::atomic<bool> cancel{false};
    std::vector<PreviewStageKind> order;
    PreviewStageSink sink;
    sink.generationId = 3;
    sink.publish = [&](PreviewStage&& stage) {
        order.push_back(stage.kind);
        if (stage.kind == PreviewStageKind::Hydrology) cancel = true;
    };

    WorldGenerator generator;
    const World world = generator.generate(
        settings, &assets, [&] { return cancel.load(); }, std::move(sink));

    CHECK(world.regions.empty());
    CHECK(order.size() >= 6);
    CHECK(order.back() == PreviewStageKind::Hydrology);
    for (auto kind : order) CHECK(kind != PreviewStageKind::Final);
}

TEST(preview_stage_generation_matches_without_sink) {
    test::Assets assets;
    const auto settings = previewSettings(93);

    std::vector<PreviewStage> stages;
    PreviewStageSink sink;
    sink.generationId = 11;
    sink.publish = [&](PreviewStage&& stage) {
        stages.push_back(std::move(stage));
    };
    WorldGenerator withProgress;
    const World observed = withProgress.generate(
        settings, &assets, [] { return false; }, std::move(sink));
    WorldGenerator headless;
    const World plain =
        headless.generate(settings, &assets, [] { return false; });

    CHECK(!observed.regions.empty());
    EQUAL(plain.regions.size(), observed.regions.size(), "region count");
    CHECK(plain.previewWater == observed.previewWater);
    EQUAL(plain.rivers.size(), observed.rivers.size(), "river count");
    for (size_t i = 0; i < observed.regions.size(); ++i) {
        const Region& a = observed.regions[i];
        const Region& b = plain.regions[i];
        EQUAL(a.height, b.height, cellContext(i, "height parity"));
        EQUAL(a.humidity, b.humidity, cellContext(i, "humidity parity"));
        EQUAL(a.temperature_c, b.temperature_c,
              cellContext(i, "temperature parity"));
        EQUAL(uint32_t(a.features), uint32_t(b.features),
              cellContext(i, "features parity"));
        EQUAL(int(a.land), int(b.land), cellContext(i, "land parity"));
    }
    CHECK(!stages.empty());
}

TEST(preview_stage_task_delivers_on_the_update_thread) {
    test::Assets assets;
    const auto settings = previewSettings(94);
    WorldGenTask task;
    const std::thread::id caller = std::this_thread::get_id();
    std::atomic<bool> finished{false};
    std::atomic<bool> failed{false};
    bool wrongThread = false;
    std::vector<PreviewStageKind> order;
    uint64_t stageId = 0;

    task.onStage.connect([&](std::shared_ptr<const PreviewStage> stage) {
        if (std::this_thread::get_id() != caller) wrongThread = true;
        stageId = stage->generationId;
        order.push_back(stage->kind);
    });
    task.onFinished.connect([&] { finished = true; });
    task.onFailed.connect([&] { failed = true; });

    const uint64_t id = task.start(settings, &assets);
    CHECK(id > 0);
    CHECK(waitForFinish(task, finished, std::chrono::seconds(15)));
    CHECK(!failed.load());
    CHECK(!wrongThread);
    EQUAL(stageId, id, "stage identity");
    CHECK(!order.empty());
    CHECK(order.front() == PreviewStageKind::Water);
    CHECK(order.back() == PreviewStageKind::Final);
    auto result = task.takeResult();
    CHECK(result != nullptr);
    CHECK(!result->regions.empty());
}

TEST(preview_stage_task_rejects_stale_run) {
    test::Assets assets;
    WorldGenTask task;
    std::atomic<bool> finished{false};
    std::atomic<bool> failed{false};
    bool stale = false;
    uint64_t expectedId = 0;

    task.onStage.connect([&](std::shared_ptr<const PreviewStage> stage) {
        if (stage->generationId != expectedId) stale = true;
    });
    task.onFinished.connect([&] { finished = true; });
    task.onFailed.connect([&] { failed = true; });

    const auto first = previewSettings(95);
    const auto second = previewSettings(96);
    task.start(first, &assets);
    expectedId = task.start(second, &assets);
    CHECK(expectedId > 0);
    CHECK(waitForFinish(task, finished, std::chrono::seconds(15)));
    CHECK(!failed.load());
    CHECK(!stale);
    auto result = task.takeResult();
    CHECK(result != nullptr);
}

TEST(preview_stage_task_context_replacement) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    WorldGenTask task;
    std::atomic<bool> done{false};
    std::weak_ptr<const features::Catalog> retired;
    std::shared_ptr<const features::Context> delivered;
    task.onStage.connect([&](auto stage) {
        CHECK(stage->featureContext);
        if (delivered) CHECK(delivered == stage->featureContext);
        delivered = stage->featureContext;
    });
    task.onFinished.connect([&] { done = true; });
    task.onFailed.connect(
        [&] { throw std::runtime_error(task.failureMessage()); });
    assets.registerCatalog(features::compile({}));
    retired = assets.getCatalog<features::Catalog>();
    task.start(previewSettings(123), &assets, 0, 0, false,
               assets.getCatalog<features::Catalog>());
    // start joins the old worker and discards any undelivered frames.
    assets.registerCatalog(features::compile({}));
    auto second = assets.getCatalog<features::Catalog>();
    auto settings = previewSettings(456);
    settings.setShape(WorldShape::SphereOctahedral);
    task.start(settings, &assets, 0, 0, false, second);
    CHECK(retired.expired());
    // Registration after launch must not affect the new worker either.
    assets.registerCatalog(features::compile({}));
    CHECK(waitForFinish(task, done, std::chrono::seconds(5)));
    auto result = task.takeResult();
    CHECK(result && delivered && delivered == result->featureContext);
    CHECK(delivered->catalog == second);
    CHECK(delivered->shape == settings.shape);
    EQUAL(delivered->seed, uint32_t(settings.feature_seed), "replacement seed");
}

TEST(preview_stage_task_cancel_before_delivery) {
    test::FloraAssets assets;
    test::loadAllContent(assets);
    WorldGenTask task;
    int cancellations = 0, stale = 0;
    task.onStage.connect([&](auto) { ++stale; });
    task.onFinished.connect([&] { ++stale; });
    task.onCancelled.connect([&] { ++cancellations; });
    auto catalog = features::compile({});
    std::weak_ptr<const features::Catalog> retired = catalog;
    task.start(previewSettings(789), &assets, 0, 0, false, std::move(catalog));
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!task.isFinished() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    CHECK(task.isFinished());
    CHECK(!retired.expired());
    task.cancelTask();
    task.update();
    task.update();
    EQUAL(cancellations, 1, "one cancellation");
    EQUAL(stale, 0, "no retired callbacks");
    CHECK(!task.takeResult());
    CHECK(retired.expired());
}
