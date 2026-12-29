#pragma once

#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "core/signal.hpp"
#include "world/generation/world_generator.hpp"
#include "world/preview/preview_river_clip.hpp"
#include "world/preview/preview_stage.hpp"

class WorldGenTask {
   public:
    // Assigns a new run identity, clears earlier pending stages and starts the
    // worker. Returns the identity used to tag that run's stages. The optional
    // catalog is captured on the owning thread before launch. The
    // cell limits bound each published stage summary to the creation map's
    // display size; zero keeps full per-region resolution for headless runs.
    uint64_t start(const WorldGenSettings& settings, IAssets* assets,
                   int stageCellsX = 0, int stageCellsY = 0,
                   bool riverClips = false,
                   std::shared_ptr<const features::Catalog> catalog = {});

    ~WorldGenTask();

    bool isFinished() const;
    float getProgress() const;
    uint64_t generationId() const;

    // Drains published stages and completion on the owning (UI) thread.
    void update();
    void cancelTask();

    Signal<std::shared_ptr<const PreviewStage>> onStage;
    Signal<std::shared_ptr<const preview_river_clip::Inputs>> onRiverClips;
    Signal<> onFinished;
    Signal<> onFailed;
    Signal<> onCancelled;

    std::unique_ptr<World> takeResult();
    // Only meaningful after onFailed. Guarded by the task mutex.
    std::string failureMessage() const;

   private:
    static constexpr size_t MaxPendingStageBytes = 64u << 20;

    void publishStage(PreviewStage&& stage);

    std::thread worker;
    mutable std::mutex mtx;

    std::deque<std::shared_ptr<const PreviewStage>> pendingStages;
    size_t pendingStageBytes = 0;
    std::shared_ptr<const preview_river_clip::Inputs> pendingClips;
    preview_river_clip::Cancel clipCancel;
    std::string failure;
    std::unique_ptr<World> result = nullptr;

    std::atomic<bool> finished = false;
    std::atomic<bool> failed = false;
    std::atomic<bool> cancelled = false;
    std::atomic<bool> cancel = false;
    std::atomic<float> progress = 0.0f;
    std::atomic<uint64_t> id = 0;

    static std::atomic<uint64_t> nextId;
};
