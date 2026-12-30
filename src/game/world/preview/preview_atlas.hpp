#pragma once

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "world/preview/preview_raster.hpp"
#include "world/preview/preview_symbols.hpp"

struct TreeLandmark;

// One worker for the fitted world atlas.
//
// Building the image includes landmark placement, river stitching and the
// raster pass, which used to run inside the first draw after generation
// finished. The worker owns immutable inputs, publishes only the latest
// coherent image, and drops late frames by their run/size revision. Texture
// upload still belongs to the render thread; this module never touches bgfx.
//
// Only one build runs and only the latest request is retained, so a resize or
// a new generation coalesces instead of queueing work. The previous image stays
// published until a newer one is ready.
namespace preview_atlas {

struct Config {
    bool async = true;
    // Bound on one published/in-flight frame (RGBA, water and family masks).
    size_t maxPendingBytes = 128u << 20;
};

struct Input {
    uint64_t generation = 0;
    uint64_t presentationRevision = 0;
    int pixelWidth = 0;
    int pixelHeight = 0;
    // Reused when the generation is unchanged and a previous result holds the
    // same world's symbols.
    std::shared_ptr<const preview_symbols::Data> symbols;
    std::shared_ptr<const std::vector<TreeLandmark>> landmarks;
    // Source data can finish across a size-only revision. It must still stop
    // before the World/PreviewStage backing the builder is destroyed.
    std::function<bool()> sourceCancelled;
};

struct Output {
    bool success = false;
    std::shared_ptr<const preview_symbols::Data> symbols;
    std::shared_ptr<const std::vector<TreeLandmark>> landmarks;
    std::shared_ptr<const preview_raster::Image> image;
    std::vector<uint8_t> terrainRgba;
    std::vector<uint8_t> planetRgba;
    std::vector<uint8_t> planetReliefRgba;
};

using Builder =
    std::function<Output(const Input&, const std::function<bool()>& cancelled)>;

struct Result {
    uint64_t generation = 0;
    uint64_t presentationRevision = 0;
    int width = 0;
    int height = 0;
    uint64_t serial = 0;
    std::shared_ptr<const preview_symbols::Data> symbols;
    std::shared_ptr<const std::vector<TreeLandmark>> landmarks;
    std::shared_ptr<const preview_raster::Image> image;
    std::vector<uint8_t> terrainRgba;
    std::vector<uint8_t> planetRgba;
    std::vector<uint8_t> planetReliefRgba;

    bool matches(uint64_t source, int requestedWidth, int requestedHeight,
                 uint64_t presentation = 0) const {
        return generation == source && presentationRevision == presentation &&
               width == requestedWidth && height == requestedHeight && image &&
               !image->empty();
    }
};

enum class State { Idle, Working, Ready, Failed };

struct Stats {
    State state = State::Idle;
    uint64_t requests = 0;
    uint64_t builds = 0;
    uint64_t completed = 0;
    uint64_t failed = 0;
    uint64_t refused = 0;
    uint64_t staleDrops = 0;
    size_t publishedBytes = 0;
};

class Streamer {
   public:
    Streamer();
    ~Streamer();

    Streamer(const Streamer&) = delete;
    Streamer& operator=(const Streamer&) = delete;

    // Replaces the policy. Stops any worker first.
    void configure(const Config& config);
    // Installs the builder and starts the worker when async is enabled.
    void setBuilder(Builder builder);

    // Drops the published image and any in-flight or pending work, then joins
    // the worker. Call before releasing the world/stage the builder reads.
    void invalidate(uint64_t generation);

    // Requests one frame. Reuses published symbols for the same generation.
    // Returns true when this installed a new target.
    bool request(uint64_t generation, int width, int height,
                 uint64_t presentationRevision = 0);

    // Runs pending work synchronously on the calling thread. Tests and owners
    // that opt out of async use this.
    int pump(int budget, const std::function<bool()>& cancelled = nullptr);

    std::shared_ptr<const Result> result(uint64_t* serial = nullptr) const;
    Stats stats() const;
    bool busy() const;
    bool async() const { return config_.async; }
    uint64_t generation() const;

    // Stops all work and forgets inputs, builder and published image.
    void clear();

   private:
    void startWorkerLocked();
    void stopWorker();
    void workerLoop();
    bool publishLocked(const Input& input, uint64_t revision, Output output);
    void recordFailureLocked(const Input& input);

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::thread worker_;
    bool quit_ = false;

    Config config_{};
    Builder builder_;
    uint64_t generation_ = 0;

    bool hasPending_ = false;
    Input pending_{};
    Input inFlight_{};
    bool inFlightActive_ = false;
    uint64_t revision_ = 0;

    std::shared_ptr<const Result> result_;
    uint64_t serialClock_ = 0;
    bool hasFailure_ = false;
    uint64_t failedGeneration_ = 0;
    uint64_t failedPresentationRevision_ = 0;
    int failedWidth_ = 0;
    int failedHeight_ = 0;
    Stats stats_{};
};

}  // namespace preview_atlas
