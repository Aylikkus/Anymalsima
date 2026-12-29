#include "world/generation/world_generation_task.hpp"

#include <iostream>

#include "core/measurement.hpp"
#include "core/profiling.hpp"

std::atomic<uint64_t> WorldGenTask::nextId{0};

namespace {
float stageProgress(PreviewStageKind kind) {
    switch (kind) {
        case PreviewStageKind::Water:
            return 0.02f;
        case PreviewStageKind::Relief:
            return 0.18f;
        case PreviewStageKind::Climate:
            return 0.38f;
        case PreviewStageKind::Waterways:
            return 0.52f;
        case PreviewStageKind::Biomes:
            return 0.62f;
        case PreviewStageKind::Hydrology:
            return 0.68f;
        case PreviewStageKind::Final:
            return 1.0f;
    }
    return 0.0f;
}
}  // namespace

uint64_t WorldGenTask::start(const WorldGenSettings& settings, IAssets* assets,
                             int stageCellsX, int stageCellsY, bool riverClips,
                             std::shared_ptr<const features::Catalog> catalog) {
    if (worker.joinable()) {
        cancelTask();
        worker.join();
    }

    {
        std::lock_guard lock(mtx);
        pendingStages.clear();
        pendingStageBytes = 0;
        pendingClips.reset();
        result.reset();
        failure.clear();
    }

    clipCancel =
        riverClips ? std::make_shared<std::atomic<bool>>(false) : nullptr;
    cancel = false;
    cancelled = false;
    failed = false;
    finished = false;
    const uint64_t run = ++nextId;
    id.store(run);
    progress.store(stageProgress(PreviewStageKind::Water));

    worker = std::thread([this, settings, assets, run, stageCellsX, stageCellsY,
                          catalog = std::move(catalog)]() mutable {
        // Resolve shape-owned dimensions before generation so preview
        // stages describe the atlas the generator will build.
        WorldGenSettings resolved = settings;
        resolved.applyShape();
        anym::measure::ScopedPhase totalPhase(
            "World generation/worker total",
            size_t(resolved.width) * size_t(resolved.height));
        ANYM_PROFILE_THREAD_NAME("World generation");
        ANYM_PROFILE_ZONE_NAMED("World generation/Worker task");
        bool runFailed = false;
        std::string message;
        try {
            WorldGenerator gen;
            PreviewStageSink sink;
            sink.generationId = run;
            sink.maxCellsX = stageCellsX;
            sink.maxCellsY = stageCellsY;
            sink.publish = [this](PreviewStage&& stage) {
                publishStage(std::move(stage));
            };
            if (clipCancel) {
                sink.riverClipCancel = clipCancel;
                sink.publishRiverClips = [this,
                                          run](preview_river_clip::Inputs&&
                                                   clips) {
                    std::lock_guard lock(mtx);
                    if (clips.generation == run && !clips.stopped())
                        pendingClips =
                            std::make_shared<const preview_river_clip::Inputs>(
                                std::move(clips));
                };
            }
            auto localResult = gen.generate(
                resolved, assets,
                [this]() { return cancel.load(std::memory_order_relaxed); },
                std::move(sink), std::move(catalog));

            if (!cancel.load(std::memory_order_relaxed)) {
                if (!localResult.regions.empty()) {
                    std::lock_guard lock(mtx);
                    if (!cancel.load())
                        result =
                            std::make_unique<World>(std::move(localResult));
                } else {
                    runFailed = true;
                    message = "World generation produced no regions";
                }
            }
        } catch (const std::exception& error) {
            runFailed = true;
            message = error.what();
        } catch (...) {
            runFailed = true;
            message = "World generation failed";
        }

        if (runFailed) {
            if (clipCancel) clipCancel->store(true, std::memory_order_relaxed);
            std::lock_guard lock(mtx);
            if (run == id.load()) {
                failure = message;
                failed = true;
            }
        }
        finished.store(true, std::memory_order_release);
    });
    return run;
}

WorldGenTask::~WorldGenTask() {
    cancelTask();
    if (worker.joinable()) {
        anym::measure::ScopedPhase phase("World generation/owner join");
        worker.join();
    }
}

bool WorldGenTask::isFinished() const {
    return finished.load(std::memory_order_acquire);
}

float WorldGenTask::getProgress() const { return progress; }

uint64_t WorldGenTask::generationId() const { return id; }

void WorldGenTask::publishStage(PreviewStage&& stage) {
    auto owned = std::make_shared<const PreviewStage>(std::move(stage));
    const size_t bytes = owned->byteSize();
    anym::measure::noteScalar("stage cells", double(owned->cells.size()));
    std::lock_guard lock(mtx);
    if (cancel.load() || owned->generationId == 0 ||
        owned->generationId != id.load())
        return;

    // A final stage supersedes anything still waiting; the rest of the queue
    // only keeps the newest whole stages within a bounded byte budget.
    if (owned->kind == PreviewStageKind::Final) {
        pendingStages.clear();
        pendingStageBytes = 0;
    } else {
        while (!pendingStages.empty() &&
               pendingStageBytes + bytes > MaxPendingStageBytes) {
            pendingStageBytes -= pendingStages.front()->byteSize();
            pendingStages.pop_front();
        }
    }
    pendingStageBytes += bytes;
    pendingStages.push_back(std::move(owned));
    anym::measure::noteScalar("stage queue bytes", double(pendingStageBytes));
    progress.store(stageProgress(pendingStages.back()->kind));
}

void WorldGenTask::update() {
    // Sample completion before draining. If the worker finishes during this
    // update, the next update can still deliver everything it just published.
    const bool complete = finished.exchange(false, std::memory_order_acquire);
    const uint64_t run = id.load();
    std::deque<std::shared_ptr<const PreviewStage>> stages;
    std::shared_ptr<const preview_river_clip::Inputs> clips;
    {
        std::lock_guard lock(mtx);
        stages.swap(pendingStages);
        clips.swap(pendingClips);
        pendingStageBytes = 0;
    }
    // Completion delivery and all consumer callbacks stay on this thread.
    for (auto& stage : stages)
        if (!cancelled.load() && stage->generationId == id.load())
            onStage.emit(std::move(stage));

    if (clips && clips->generation == id.load() && !clips->stopped())
        onRiverClips.emit(std::move(clips));

    if (!complete || run != id.load()) return;
    if (cancelled.load()) {
        onCancelled.emit();
    } else if (failed.load()) {
        onFailed.emit();
    } else {
        onFinished.emit();
    }
}

void WorldGenTask::cancelTask() {
    cancelled = true;
    cancel = true;
    if (clipCancel) clipCancel->store(true, std::memory_order_relaxed);
    // Cancellation can arrive after the worker completed but before the
    // owning thread drained the queue. Retire these snapshots as well.
    std::lock_guard lock(mtx);
    pendingStages.clear();
    pendingStageBytes = 0;
    pendingClips.reset();
    result.reset();
}

std::unique_ptr<World> WorldGenTask::takeResult() {
    std::lock_guard lock(mtx);
    return std::move(result);
}

std::string WorldGenTask::failureMessage() const {
    std::lock_guard lock(mtx);
    return failure;
}
