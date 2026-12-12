#pragma once

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <unordered_map>
#include <vector>

#include "world/preview/preview_raster.hpp"
#include "world/world_wrap.hpp"

// Streamed CPU tiles for the regional map.
//
// The streamer keeps one logical raster scale (24 pixels per region by
// default) and draws square world units, so wide and tall panels resolve the
// same area per pixel. Callers may magnify the resulting images through their
// own projection; the visible coverage shrinks but the cached tiles are
// reused. The visible area is cut into canonical tiles: each tile owns
// immutable images on the same world-aligned sample grid as its neighbours. A
// tile is cached by generation, its canonical tile coordinates and its pixel
// scale, so panning across a seam or returning after a full period reuses the
// same images. A tile may publish several coarse-to-fine passes; one job
// finishes a tile's passes before taking the next tile, and presenting them
// in order makes newly detailed ground unblur instead of popping in.
//
// Visible tiles are requested before the prefetch ring and the ring is ordered
// towards the direction of travel. The cache is byte-bounded and stale work for
// a replaced generation is discarded. The owner supplies the rasterizer as a
// builder callback, which lets this module stay free of bgfx and UI code and be
// driven synchronously in headless tests.
namespace preview_regional {

struct TileId {
    int64_t x = 0;  // canonical tile column
    int64_t z = 0;  // canonical tile row
    int scale = 1;  // pixels per region

    bool operator==(const TileId& other) const {
        return x == other.x && z == other.z && scale == other.scale;
    }
    bool operator<(const TileId& other) const {
        if (x != other.x) return x < other.x;
        if (z != other.z) return z < other.z;
        return scale < other.scale;
    }
    bool operator>(const TileId& other) const { return other < *this; }
};

struct TileIdHash {
    size_t operator()(const TileId& id) const noexcept {
        uint64_t h = uint64_t(id.x) * 0x9e3779b97f4a7c15ULL;
        h ^= uint64_t(id.z) * 0xbf58476d1ce4e5b9ULL;
        h ^= uint64_t(uint32_t(id.scale)) << 32;
        h ^= h >> 30;
        h *= 0xbf58476d1ce4e5b9ULL;
        h ^= h >> 27;
        return size_t(h);
    }
};

struct Config {
    // A tile covers this many regions on each axis. World dimensions produced
    // by the settings UI are multiples of eight, so the tile grid divides the
    // map exactly and a full-period pan lands on the same canonical tiles.
    int regionsPerTile = 8;
    // Terrain probes per axis inside one region for the finest pass. Earlier
    // progressive passes halve this lattice and the tile image resolution.
    int samplesPerRegion = 4;
    // Logical pixels per region at 1x UI scale.
    int logicalPixelsPerRegion = 24;
    // Every visible tile is published through this many detail passes, coarse
    // to fine. One keeps the original single-image behaviour; the regional map
    // uses three so a newly detailed rectangle unblurs instead of popping in.
    int detailLevels = 1;
    // Cached RGBA + masks, including a little bookkeeping slack.
    size_t maxCacheBytes = 48u << 20;
    // Extra tile ring kept warm around the visible rectangle.
    int prefetchRing = 1;
    // Async workers are used by the menu. Headless tests set this false and
    // call pump() to run the same plan on the calling thread.
    bool async = true;
    unsigned workers = 1;
    bool clockwiseVisible = false;
    size_t maxCacheEntries = 1024;
};

struct Source {
    int regionsX = 0;
    int regionsZ = 0;
    WorldWrap wrap{};
    uint64_t generation = 0;
    // A sphere square is unfolded into the signed chart: unwrapped tile
    // coordinates outside the atlas reflect with a 180-degree turn instead of
    // repeating the opposite edge. The streamer then plans an unbounded view.
    bool sphere = false;
};

// One cached image placed in the unwrapped view. `imageTileX/Z` may lie
// outside the canonical range after a seam crossing; `id` stays canonical.
// `sourceRegionX/Z` is the canonical window the image was built from, which
// differs from `regionX/Z` only when the placement is reflected.
struct Placement {
    TileId id;
    int64_t imageTileX = 0;
    int64_t imageTileZ = 0;
    double regionX = 0.0;
    double regionZ = 0.0;
    double sourceRegionX = 0.0;
    double sourceRegionZ = 0.0;
    int regionsW = 0;
    int regionsH = 0;
    int pixelWidth = 0;
    int pixelHeight = 0;
    bool prefetch = false;
    // The image is stored in the canonical chart; draw it rotated 180 degrees
    // in this signed block.
    bool rotated = false;
};

struct View {
    double centerRegionX = 0.0;
    double centerRegionZ = 0.0;
    int viewportWidth = 0;
    int viewportHeight = 0;
    float uiScale = 1.0f;
    std::optional<double> focusRegionX;
    std::optional<double> focusRegionZ;
    // Magnifies the visible region coverage without changing the cached tile
    // scale. Existing pixels are reused across zoom levels; the owner draws
    // them through its own projection.
    double zoom = 1.0;
};

struct Plan {
    int scale = 1;
    std::vector<Placement> visible;
    std::vector<Placement> prefetch;
};

struct BuildRequest {
    Placement placement;
    int samplesPerRegion = 4;
    std::function<bool()> cancelled;
    unsigned worker = 0;
    // Progressive pass index, 0 = coarsest. `levelCount` is the configured
    // number of passes and lets a builder label or test the progression.
    int level = 0;
    int levelCount = 1;
};

struct Stats {
    size_t cacheBytes = 0;
    size_t cacheEntries = 0;
    size_t highWaterBytes = 0;
    uint64_t builtTiles = 0;
    uint64_t visibleBuilt = 0;
    uint64_t prefetchBuilt = 0;
    uint64_t evictions = 0;
    uint64_t staleDrops = 0;
    uint64_t cacheHits = 0;
};

using Builder =
    std::function<bool(const BuildRequest& request, preview_raster::Image&)>;

class Streamer {
   public:
    Streamer();
    ~Streamer();

    Streamer(const Streamer&) = delete;
    Streamer& operator=(const Streamer&) = delete;

    // Replaces the cache policy. Stops any worker first; call before work.
    void configure(const Config& config);

    // Installs the rasterizer and restarts the worker. Safe across source
    // changes: a running build finishes on the old builder before this returns.
    void setBuilder(Builder builder);

    // Starts a new generation. Stops the worker, clears the plan and cache, and
    // returns once no old build can still be using the previous source.
    void setSource(const Source& source);

    // Stops all work and forgets the source and cache.
    void clear();

    // Recomputes the visible rectangle and prefetch ring. Returns true when the
    // plan changed; repeat calls with the same view are free.
    bool requestView(const View& view);

    // Runs the plan synchronously on the calling thread. Intended for tests and
    // owners that opt out of async. Returns the number of built images.
    int pump(int budget, const std::function<bool()>& cancelled = nullptr);

    // Returns the finest published image for a tile and, optionally, its
    // insertion serial and detail level.
    std::shared_ptr<const preview_raster::Image> tile(
        const TileId& id, uint64_t* serial = nullptr, int* level = nullptr);
    // Returns one specific progressive pass, or null while it is pending.
    std::shared_ptr<const preview_raster::Image> tileAtLevel(
        const TileId& id, int level, uint64_t* serial = nullptr);
    bool hasTile(const TileId& id) const;
    // Used by ordered presentation to skip a tile that failed in this plan.
    bool unavailable(const TileId& id) const;

    const Plan& plan() const { return plan_; }
    Stats stats() const;
    bool async() const { return config_.async; }
    int detailLevels() const;

   private:
    struct LevelEntry {
        std::shared_ptr<const preview_raster::Image> image;
        size_t bytes = 0;
        uint64_t serial = 0;
    };
    struct Entry {
        std::vector<LevelEntry> levels;
        uint64_t lastUse = 0;
    };

    void startWorker();
    void stopWorker();
    void workerLoop(unsigned worker);
    bool nextTileLocked(Placement& placement, int& firstLevel) const;
    bool hasWorkLocked() const;
    Placement placeTile(int64_t imageTileX, int64_t imageTileZ, int scale,
                        bool prefetch) const;
    bool insertLocked(const TileId& id, int level,
                      preview_raster::Image&& image);
    size_t entryBytes(const Entry& entry) const;
    void evictLocked();

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::vector<std::thread> workers_;
    std::set<TileId> inFlight_;
    bool quit_ = false;

    Config config_{};
    Builder builder_;
    Source source_{};
    Plan plan_{};
    std::set<TileId> visibleIds_;
    std::set<TileId> prefetchIds_;

    View lastView_{};
    bool hasView_ = false;
    uint64_t planStartNanos_ = 0;
    uint64_t sourceEpoch_ = 0;

    std::unordered_map<TileId, Entry, TileIdHash> cache_;
    std::set<TileId> failed_;
    size_t cacheBytes_ = 0;
    uint64_t useClock_ = 0;
    uint64_t serialClock_ = 0;
    Stats stats_{};
};

}  // namespace preview_regional
