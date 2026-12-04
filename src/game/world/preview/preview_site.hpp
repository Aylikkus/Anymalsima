#pragma once

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "world/preview/preview_raster.hpp"
#include "world/world_wrap.hpp"

// Progressive raster for the fixed start-site neighborhood.
//
// The site view stays on one unwrapped world tile, with a square footprint
// chosen when the visit opens (four regions, or smaller on a narrow panel so
// every tile keeps at least one logical pointer unit). The footprint and its
// centre never move while the player inspects it. A coarse first pass (16
// samples per region, 64 x 64 pixels for four regions) appears immediately;
// later levels double the sampling density and image size until display
// resolution or one sample per terrain tile is reached.
//
// The module owns no bgfx or UI code: the widget supplies a rasterizer
// callback, and headless tests drive the same plan synchronously. Each level
// is immutable once published, and a replaced view or source discards late
// work by its revision.
namespace preview_site {

struct Config {
    // Samples per axis inside one region for the quick first pass.
    int initialSamplesPerRegion = 16;
    // One sample per terrain tile: the finest level the site can use.
    int maxSamplesPerRegion = WorldWrap::RegionSize;
    // Bound for the display-resolution image side on large or high-DPI
    // windows. Four regions at one sample per tile already need 512 pixels.
    int maxImageSide = 2048;
    // Async workers are used by the menu. Headless tests set this false and
    // call pump() to run the same levels on the calling thread.
    bool async = true;
};

struct Source {
    int regionsX = 0;
    int regionsZ = 0;
    WorldWrap wrap{};
    uint64_t generation = 0;
};

// A fixed square around `centerTile` in unwrapped tiles. `panelWidth` and
// `panelHeight` are the logical map rectangle; the smaller side fits the
// square and `uiScale` controls drawable texture resolution.
struct View {
    double centerTileX = 0.0;
    double centerTileZ = 0.0;
    int footprintTiles = 4 * WorldWrap::RegionSize;
    int panelWidth = 0;
    int panelHeight = 0;
    float uiScale = 1.0f;
};

struct Level {
    int samplesPerRegion = 16;
    int pixelWidth = 0;
    int pixelHeight = 0;
};

struct Plan {
    bool valid = false;
    // Half-open region-space footprint. The site may be centred between
    // regions, so these are continuous values, not integer region columns.
    double x0 = 0.0;
    double z0 = 0.0;
    double x1 = 0.0;
    double z1 = 0.0;
    int footprintTiles = 0;
    // Drawable texture resolution of the final level.
    int pixelWidth = 0;
    int pixelHeight = 0;
    // Progressive passes from coarse to fine; the last one is the target.
    std::vector<Level> levels;
};

// The plan for one view. Returns an invalid plan for an empty panel or
// footprint. Exposed separately so tests can assert footprint, stage order
// and sample budgets without a worker.
Plan makePlan(const View& view, const Config& config);

// One level handed to the owner's rasterizer.
struct BuildRequest {
    double x0 = 0.0;
    double z0 = 0.0;
    double x1 = 0.0;
    double z1 = 0.0;
    int pixelWidth = 0;
    int pixelHeight = 0;
    int samplesPerRegion = 16;
    std::function<bool()> cancelled;
};

struct Progress {
    int level = 0;
    int levelCount = 0;
    int samplesPerRegion = 0;
};

struct Stats {
    uint64_t builtLevels = 0;
    uint64_t staleDrops = 0;
    uint64_t viewChanges = 0;
};

using Builder =
    std::function<bool(const BuildRequest& request, preview_raster::Image&)>;

class Streamer {
   public:
    Streamer();
    ~Streamer();

    Streamer(const Streamer&) = delete;
    Streamer& operator=(const Streamer&) = delete;

    // Replaces the policy. Stops any worker first; call before work.
    void configure(const Config& config);

    // Installs the rasterizer and restarts the worker. Safe across source
    // changes: a running build finishes on the old builder before this
    // returns.
    void setBuilder(Builder builder);

    // Starts a new generation. Stops the worker, clears the plan and image,
    // and returns once no old build can still use the previous source.
    void setSource(const Source& source);

    // Stops all work and forgets the source, plan and image.
    void clear();

    // Recomputes the plan. When the view changed, the coarse level is built
    // synchronously on the calling thread for an immediate first pass and the
    // worker starts refining. Repeat calls with the same quantized view are
    // free. Returns true when a new plan was installed.
    bool requestView(const View& view);

    // Runs remaining levels synchronously on the calling thread. Intended for
    // tests and owners that opt out of async. Returns the number built.
    int pump(int budget, const std::function<bool()>& cancelled = nullptr);

    // The latest immutable image, with its insertion serial and level.
    std::shared_ptr<const preview_raster::Image> image(
        uint64_t* serial = nullptr, Progress* progress = nullptr) const;

    const Plan& plan() const;
    bool busy() const;
    Stats stats() const;
    bool async() const { return config_.async; }

   private:
    void startWorker();
    void stopWorker();
    void workerLoop();
    bool nextLevelLocked(int& index, uint64_t& revision) const;
    bool buildLevel(int index, uint64_t revision);
    void publishLevel(int index, uint64_t revision,
                      preview_raster::Image image);

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::thread worker_;
    bool quit_ = false;

    Config config_{};
    Builder builder_;
    Source source_{};

    Plan plan_{};
    uint64_t revision_ = 0;
    int nextLevel_ = 0;

    std::shared_ptr<const preview_raster::Image> image_;
    uint64_t serial_ = 0;
    int publishedLevel_ = -1;
    uint64_t serialClock_ = 0;
    Stats stats_{};
};

}  // namespace preview_site
