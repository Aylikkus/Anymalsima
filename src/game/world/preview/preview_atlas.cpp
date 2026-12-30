#include "world/preview/preview_atlas.hpp"

#include <algorithm>
#include <utility>

#include "core/measurement.hpp"

namespace preview_atlas {
namespace {

size_t imageBytes(const preview_raster::Image& image) {
    return image.rgba.capacity() + image.wet.capacity() +
           image.families.capacity();
}

}  // namespace

Streamer::Streamer() = default;

Streamer::~Streamer() { clear(); }

void Streamer::configure(const Config& config) {
    stopWorker();
    std::lock_guard lock(mutex_);
    config_ = config;
    config_.maxPendingBytes = std::max<size_t>(config_.maxPendingBytes, 1);
    stats_ = {};
}

void Streamer::setBuilder(Builder builder) {
    stopWorker();
    std::lock_guard lock(mutex_);
    builder_ = std::move(builder);
    startWorkerLocked();
}

void Streamer::invalidate(uint64_t generation) {
    stopWorker();
    std::lock_guard lock(mutex_);
    ++revision_;
    generation_ = generation;
    hasPending_ = false;
    pending_ = {};
    inFlight_ = {};
    inFlightActive_ = false;
    result_.reset();
    hasFailure_ = false;
    stats_ = {};
}

void Streamer::clear() {
    stopWorker();
    std::lock_guard lock(mutex_);
    ++revision_;
    generation_ = 0;
    hasPending_ = false;
    pending_ = {};
    inFlight_ = {};
    inFlightActive_ = false;
    result_.reset();
    builder_ = nullptr;
    hasFailure_ = false;
    stats_ = {};
}

bool Streamer::request(uint64_t generation, int width, int height,
                       uint64_t presentationRevision) {
    if (width <= 0 || height <= 0) return false;
    if (generation != this->generation()) {
        // A new run must join the old builder before its inputs disappear.
        invalidate(generation);
    }

    std::lock_guard lock(mutex_);
    if (result_ && result_->generation == generation &&
        result_->presentationRevision == presentationRevision &&
        result_->width == width && result_->height == height)
        return false;
    if (inFlightActive_ && inFlight_.generation == generation &&
        inFlight_.presentationRevision == presentationRevision &&
        inFlight_.pixelWidth == width && inFlight_.pixelHeight == height)
        return false;
    if (hasPending_ && pending_.generation == generation &&
        pending_.presentationRevision == presentationRevision &&
        pending_.pixelWidth == width && pending_.pixelHeight == height)
        return false;
    if (hasFailure_ && failedGeneration_ == generation &&
        failedPresentationRevision_ == presentationRevision &&
        failedWidth_ == width && failedHeight_ == height)
        return false;
    hasFailure_ = false;

    Input input;
    input.generation = generation;
    input.presentationRevision = presentationRevision;
    input.pixelWidth = width;
    input.pixelHeight = height;
    if (result_ && result_->generation == generation &&
        result_->presentationRevision == presentationRevision) {
        input.symbols = result_->symbols;
        input.landmarks = result_->landmarks;
    }
    pending_ = std::move(input);
    hasPending_ = true;
    ++revision_;
    ++stats_.requests;
    stats_.state = State::Working;
    startWorkerLocked();
    wake_.notify_one();
    return true;
}

int Streamer::pump(int budget, const std::function<bool()>& cancelled) {
    int built = 0;
    for (int iteration = 0; iteration < budget; ++iteration) {
        Input input;
        uint64_t revision = 0;
        Builder builder;
        {
            std::lock_guard lock(mutex_);
            if (!hasPending_ || quit_) break;
            input = std::move(pending_);
            pending_ = {};
            hasPending_ = false;
            revision = revision_;
            inFlight_ = input;
            inFlightActive_ = true;
            builder = builder_;
            ++stats_.builds;
            stats_.state = State::Working;
        }

        Output output;
        bool ok = false;
        const auto stop = [&]() {
            if (cancelled && cancelled()) return true;
            std::lock_guard lock(mutex_);
            return quit_ || revision != revision_;
        };
        input.sourceCancelled = [&] {
            if (cancelled && cancelled()) return true;
            std::lock_guard lock(mutex_);
            return quit_ || generation_ != input.generation;
        };
        if (builder) {
            try {
                output = builder(input, stop);
                ok = output.success;
            } catch (...) {
                ok = false;
            }
        }

        {
            std::lock_guard lock(mutex_);
            inFlightActive_ = false;
            inFlight_ = {};
            if (quit_) break;
            if (revision != revision_) {
                ++stats_.staleDrops;
                continue;
            }
            if (!ok || !publishLocked(input, revision, std::move(output)))
                recordFailureLocked(input);
            else
                ++built;
        }
    }
    return built;
}

void Streamer::startWorkerLocked() {
    if (!config_.async || worker_.joinable() || !builder_) return;
    quit_ = false;
    worker_ = std::thread([this]() { workerLoop(); });
}

void Streamer::stopWorker() {
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
        ++revision_;
    }
    wake_.notify_all();
    if (worker_.joinable()) worker_.join();
    std::lock_guard lock(mutex_);
    quit_ = false;
    inFlightActive_ = false;
    inFlight_ = {};
}

void Streamer::workerLoop() {
    for (;;) {
        Input input;
        uint64_t revision = 0;
        Builder builder;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this]() { return quit_ || hasPending_; });
            if (quit_) return;
            input = std::move(pending_);
            pending_ = {};
            hasPending_ = false;
            revision = revision_;
            inFlight_ = input;
            inFlightActive_ = true;
            builder = builder_;
            ++stats_.builds;
            stats_.state = State::Working;
        }

        Output output;
        bool ok = false;
        const auto stop = [&]() {
            std::lock_guard lock(mutex_);
            return quit_ || revision != revision_;
        };
        input.sourceCancelled = [&] {
            std::lock_guard lock(mutex_);
            return quit_ || generation_ != input.generation;
        };
        if (builder) {
            anym::measure::ScopedPhase buildPhase(
                "Preview atlas/worker build",
                size_t(std::max(input.pixelWidth, 0)) *
                    size_t(std::max(input.pixelHeight, 0)));
            try {
                output = builder(input, stop);
                ok = output.success;
            } catch (...) {
                ok = false;
            }
        }

        {
            std::lock_guard lock(mutex_);
            inFlightActive_ = false;
            inFlight_ = {};
            if (quit_) return;
            if (revision != revision_) {
                ++stats_.staleDrops;
                continue;
            }
            if (!ok || !publishLocked(input, revision, std::move(output))) {
                recordFailureLocked(input);
                continue;
            }
        }
    }
}

bool Streamer::publishLocked(const Input& input, uint64_t revision,
                             Output output) {
    (void)revision;
    if (!output.success || !output.image || output.image->empty()) return false;
    if (imageBytes(*output.image) + output.terrainRgba.capacity() +
            output.planetRgba.capacity() + output.planetReliefRgba.capacity() >
        config_.maxPendingBytes) {
        ++stats_.refused;
        return false;
    }
    auto result = std::make_shared<Result>();
    result->generation = input.generation;
    result->presentationRevision = input.presentationRevision;
    result->width = input.pixelWidth;
    result->height = input.pixelHeight;
    result->serial = ++serialClock_;
    result->symbols = std::move(output.symbols);
    result->landmarks = std::move(output.landmarks);
    result->image = std::move(output.image);
    result->terrainRgba = std::move(output.terrainRgba);
    result->planetRgba = std::move(output.planetRgba);
    result->planetReliefRgba = std::move(output.planetReliefRgba);
    result_ = std::move(result);
    hasFailure_ = false;
    ++stats_.completed;
    stats_.state = State::Ready;
    anym::measure::count("preview atlas frames published");
    return true;
}

void Streamer::recordFailureLocked(const Input& input) {
    hasFailure_ = true;
    failedGeneration_ = input.generation;
    failedPresentationRevision_ = input.presentationRevision;
    failedWidth_ = input.pixelWidth;
    failedHeight_ = input.pixelHeight;
    ++stats_.failed;
    stats_.state = State::Failed;
}

std::shared_ptr<const Result> Streamer::result(uint64_t* serial) const {
    std::lock_guard lock(mutex_);
    if (serial && result_)
        *serial = result_->serial;
    else if (serial)
        *serial = 0;
    return result_;
}

Stats Streamer::stats() const {
    std::lock_guard lock(mutex_);
    Stats copy = stats_;
    copy.publishedBytes = result_ && result_->image
                              ? imageBytes(*result_->image) +
                                    result_->terrainRgba.capacity() +
                                    result_->planetRgba.capacity() +
                                    result_->planetReliefRgba.capacity()
                              : 0;
    return copy;
}

bool Streamer::busy() const {
    std::lock_guard lock(mutex_);
    return hasPending_ || inFlightActive_;
}

uint64_t Streamer::generation() const {
    std::lock_guard lock(mutex_);
    return generation_;
}

}  // namespace preview_atlas
