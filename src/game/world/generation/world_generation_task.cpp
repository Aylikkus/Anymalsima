#include "world/generation/world_generation_task.hpp"

#include <iostream>

#include "core/profiling.hpp"

void WorldGenTask::start(const WorldGenSettings& settings, IAssets* assets) {
    if (worker.joinable()) {
        cancel = true;
        worker.join();
    }

    cancel = false;
    finished = false;

    {
        std::lock_guard lock(mtx);
        result.reset();
    }

    worker = std::thread([this, settings, assets]() {
        ANYM_PROFILE_THREAD_NAME("World generation");
        ANYM_PROFILE_ZONE_NAMED("World generation/Worker task");
        try {
            WorldGenerator gen;
            auto localResult = gen.generate(settings, assets, [this]() {
                return cancel.load(std::memory_order_relaxed);
            });
            if (cancel.load(std::memory_order_relaxed)) return;

            if (!localResult.regions.empty()) {
                std::lock_guard lock(mtx);
                result = std::make_unique<World>(std::move(localResult));
            }
        } catch (const std::exception& error) {
            std::cerr << "World generation failed: " << error.what() << '\n';
        }

        finished.store(true, std::memory_order_release);
    });
}

WorldGenTask::~WorldGenTask() {
    cancel = true;
    if (worker.joinable()) worker.join();
}

bool WorldGenTask::isFinished() const { return finished; }

float WorldGenTask::getProgress() const { return progress; }

void WorldGenTask::update() {
    if (finished.exchange(false)) {
        onFinished.emit();
    }
}

void WorldGenTask::cancelTask() { cancel = true; }

std::unique_ptr<World> WorldGenTask::takeResult() {
    std::lock_guard lock(mtx);
    return std::move(result);
}
