#include "world/preview/preview_regional.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "core/measurement.hpp"

namespace preview_regional {
namespace {

int64_t floorDiv(int64_t value, int64_t divisor) {
    if (divisor <= 0) return 0;
    const int64_t quotient = value / divisor;
    const int64_t remainder = value % divisor;
    return remainder < 0 ? quotient - 1 : quotient;
}

size_t imageBytes(const preview_raster::Image& image) {
    return image.rgba.capacity() + image.wet.capacity() +
           image.families.capacity();
}

double squaredDistance(double ax, double az, double bx, double bz) {
    const double dx = ax - bx;
    const double dz = az - bz;
    return dx * dx + dz * dz;
}

Placement atDetailLevel(const Placement& source, int level, int levelCount) {
    Placement result = source;
    const int shift = std::max(0, levelCount - 1 - level);
    const int factor = 1 << shift;
    result.pixelWidth = std::max(1, (source.pixelWidth + factor / 2) >> shift);
    result.pixelHeight =
        std::max(1, (source.pixelHeight + factor / 2) >> shift);
    return result;
}

int samplesAtLevel(int samplesPerRegion, int level, int levelCount) {
    const int shift = std::max(0, levelCount - 1 - level);
    return std::max(1, samplesPerRegion >> shift);
}

}  // namespace

Streamer::Streamer() = default;

Streamer::~Streamer() { clear(); }

void Streamer::configure(const Config& config) {
    stopWorker();
    std::lock_guard lock(mutex_);
    config_ = config;
    config_.regionsPerTile = std::max(1, config_.regionsPerTile);
    config_.samplesPerRegion =
        std::clamp(config_.samplesPerRegion, 1, WorldWrap::RegionSize);
    config_.logicalPixelsPerRegion =
        std::max(1, config_.logicalPixelsPerRegion);
    config_.detailLevels = std::clamp(config_.detailLevels, 1, 4);
    config_.prefetchRing = std::max(0, config_.prefetchRing);
    config_.workers = std::clamp(config_.workers, 1u, 4u);
    stats_ = {};
}

void Streamer::setBuilder(Builder builder) {
    stopWorker();
    {
        std::lock_guard lock(mutex_);
        builder_ = std::move(builder);
    }
    startWorker();
}

void Streamer::setSource(const Source& source) {
    stopWorker();
    {
        std::lock_guard lock(mutex_);
        source_ = source;
        ++sourceEpoch_;
        plan_ = {};
        visibleIds_.clear();
        prefetchIds_.clear();
        cache_.clear();
        failed_.clear();
        cacheBytes_ = 0;
        hasView_ = false;
        lastView_ = {};
        stats_ = {};
    }
    startWorker();
}

void Streamer::clear() {
    stopWorker();
    std::lock_guard lock(mutex_);
    ++sourceEpoch_;
    source_ = {};
    plan_ = {};
    visibleIds_.clear();
    prefetchIds_.clear();
    cache_.clear();
    failed_.clear();
    cacheBytes_ = 0;
    hasView_ = false;
    lastView_ = {};
    builder_ = nullptr;
    stats_ = {};
}

void Streamer::startWorker() {
    if (!config_.async) return;
    std::lock_guard lock(mutex_);
    if (!workers_.empty() || !builder_) return;
    quit_ = false;
    for (unsigned i = 0; i < config_.workers; ++i)
        workers_.emplace_back([this, i]() { workerLoop(i); });
}

void Streamer::stopWorker() {
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    wake_.notify_all();
    for (auto& worker : workers_) worker.join();
    workers_.clear();
    std::lock_guard lock(mutex_);
    inFlight_.clear();
    quit_ = false;
}

void Streamer::workerLoop(unsigned worker) {
    for (;;) {
        Placement base;
        int firstLevel = 0;
        int levelCount = 1;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this]() { return quit_ || hasWorkLocked(); });
            if (quit_) return;
            if (!nextTileLocked(base, firstLevel)) continue;
            inFlight_.insert(base.id);
            levelCount = config_.detailLevels;
        }

        bool abandoned = false;
        for (int level = firstLevel; level < levelCount; ++level) {
            const Placement placement = atDetailLevel(base, level, levelCount);
            Builder builder;
            uint64_t epoch = 0;
            int samplesPerRegion = 4;
            {
                std::lock_guard lock(mutex_);
                if (quit_ || abandoned) break;
                builder = builder_;
                epoch = sourceEpoch_;
                samplesPerRegion =
                    samplesAtLevel(config_.samplesPerRegion, level, levelCount);
            }

            preview_raster::Image image;
            bool built = false;
            if (builder) {
                anym::measure::ScopedPhase buildPhase(
                    placement.prefetch ? "Regional/prefetch tile build"
                                       : "Regional/visible tile build",
                    size_t(std::max(placement.pixelWidth, 0)) *
                        size_t(std::max(placement.pixelHeight, 0)));
                try {
                    const auto cancelled = [&, this] {
                        std::lock_guard lock(mutex_);
                        if (config_.clockwiseVisible &&
                            !visibleIds_.contains(base.id) &&
                            !prefetchIds_.contains(base.id))
                            abandoned = true;
                        return abandoned || quit_ || epoch != sourceEpoch_;
                    };
                    built = builder(
                        BuildRequest{placement, samplesPerRegion, cancelled,
                                     worker, level, levelCount},
                        image);
                } catch (...) {
                    built = false;
                }
            }
            {
                std::lock_guard lock(mutex_);
                if (quit_ || epoch != sourceEpoch_) {
                    ++stats_.staleDrops;
                    break;
                }
                if (abandoned) break;
                if (!built || image.empty()) {
                    // This tile stops at the last complete pass.
                    failed_.insert(base.id);
                    break;
                }
                if (insertLocked(base.id, level, std::move(image))) {
                    ++stats_.builtTiles;
                    anym::measure::count("regional tiles built");
                    if (placement.prefetch)
                        ++stats_.prefetchBuilt;
                    else
                        ++stats_.visibleBuilt;
                }
            }
        }
        {
            std::lock_guard lock(mutex_);
            inFlight_.erase(base.id);
        }
    }
}

bool Streamer::requestView(const View& view) {
    if (view.viewportWidth <= 0 || view.viewportHeight <= 0) return false;

    const double viewScale =
        double(config_.logicalPixelsPerRegion) * std::max(view.uiScale, 0.01f);
    const double zoom = std::max(view.zoom, 0.01);
    const int scale = std::max(1, int(std::lround(viewScale)));
    std::lock_guard lock(mutex_);
    if (source_.regionsX <= 0 || source_.regionsZ <= 0) return false;
    const bool sameViewport = hasView_ && view.uiScale == lastView_.uiScale &&
                              view.zoom == lastView_.zoom &&
                              view.viewportWidth == lastView_.viewportWidth &&
                              view.viewportHeight == lastView_.viewportHeight &&
                              view.centerRegionX == lastView_.centerRegionX &&
                              view.centerRegionZ == lastView_.centerRegionZ;
    if (sameViewport && view.focusRegionX == lastView_.focusRegionX &&
        view.focusRegionZ == lastView_.focusRegionZ)
        return false;

    const double dx =
        hasView_ ? view.centerRegionX - lastView_.centerRegionX : 0.0;
    const double dz =
        hasView_ ? view.centerRegionZ - lastView_.centerRegionZ : 0.0;
    lastView_ = view;
    hasView_ = true;
    if (!sameViewport) failed_.clear();

    const int rpt = config_.regionsPerTile;
    // Tiles keep the base raster scale. Zoom only narrows the coverage that
    // has to be visible, so cached pixels are reused at every zoom level.
    const double coverageScale = viewScale * zoom;
    const double halfW = view.viewportWidth / (2 * coverageScale);
    const double halfH = view.viewportHeight / (2 * coverageScale);
    const double left = view.centerRegionX - halfW;
    const double right = view.centerRegionX + halfW;
    const double top = view.centerRegionZ - halfH;
    const double bottom = view.centerRegionZ + halfH;

    const auto tileAt = [rpt, this](double position, int regions,
                                    bool wrapped) {
        // A sphere unfolds into an unbounded signed chart, so the visible
        // rectangle is never clamped to the atlas square.
        if (source_.sphere) return int64_t(std::floor(position / rpt));
        if (!wrapped) return int64_t(std::floor(position / rpt));
        const int64_t copies = int64_t(std::floor(position / regions));
        const auto tiles = (int64_t(regions) + rpt - 1) / rpt;
        const int64_t local =
            int64_t(std::floor((position - copies * regions) / rpt));
        return copies * tiles + std::clamp(local, int64_t(0), tiles - 1);
    };
    const int64_t firstX =
        tileAt(left, source_.regionsX, source_.wrap.enabled());
    const int64_t firstZ = tileAt(top, source_.regionsZ, source_.wrap.wrapsZ());
    const int64_t lastX = tileAt(std::nextafter(right, left), source_.regionsX,
                                 source_.wrap.enabled());
    const int64_t lastZ = tileAt(std::nextafter(bottom, top), source_.regionsZ,
                                 source_.wrap.wrapsZ());

    Plan plan;
    plan.scale = scale;
    visibleIds_.clear();

    for (int64_t tz = firstZ; tz <= lastZ; ++tz) {
        for (int64_t tx = firstX; tx <= lastX; ++tx) {
            const Placement placement = placeTile(tx, tz, scale, false);
            if (placement.regionsW <= 0 || placement.regionsH <= 0) continue;
            visibleIds_.insert(placement.id);
            plan.visible.push_back(placement);
        }
    }

    // The backdrop and prefetch ring keep following the direction of travel.
    const auto ahead = [&](const Placement& a, const Placement& b) {
        const double ax = a.regionX + a.regionsW * .5;
        const double az = a.regionZ + a.regionsH * .5;
        const double bx = b.regionX + b.regionsW * .5;
        const double bz = b.regionZ + b.regionsH * .5;
        const double leadA = ax * dx + az * dz;
        const double leadB = bx * dx + bz * dz;
        if (leadA != leadB) return leadA > leadB;
        return squaredDistance(ax, az, view.centerRegionX, view.centerRegionZ) <
               squaredDistance(bx, bz, view.centerRegionX, view.centerRegionZ);
    };
    if (config_.clockwiseVisible) {
        const int64_t centerX =
            tileAt(view.focusRegionX.value_or(view.centerRegionX),
                   source_.regionsX, source_.wrap.enabled());
        const int64_t centerZ =
            tileAt(view.focusRegionZ.value_or(view.centerRegionZ),
                   source_.regionsZ, source_.wrap.wrapsZ());
        const auto order = [&](const Placement& placement) {
            const int64_t x = placement.imageTileX - centerX;
            const int64_t z = placement.imageTileZ - centerZ;
            const int64_t ring = std::max(std::abs(x), std::abs(z));
            // Walk the square perimeter clockwise, starting due north.
            int64_t step = 0;
            if (z == -ring && x >= 0)
                step = x;
            else if (x == ring)
                step = 2 * ring + z;
            else if (z == ring)
                step = 4 * ring - x;
            else if (x == -ring)
                step = 6 * ring - z;
            else
                step = 8 * ring + x;
            return std::pair{ring, step};
        };
        std::sort(
            plan.visible.begin(), plan.visible.end(),
            [&](const auto& a, const auto& b) { return order(a) < order(b); });
    } else {
        std::stable_sort(plan.visible.begin(), plan.visible.end(), ahead);
    }

    prefetchIds_.clear();
    const int ring = config_.prefetchRing;
    if (ring > 0) {
        for (int64_t tz = firstZ - ring; tz <= lastZ + ring; ++tz) {
            for (int64_t tx = firstX - ring; tx <= lastX + ring; ++tx) {
                if (tx >= firstX && tx <= lastX && tz >= firstZ && tz <= lastZ)
                    continue;
                const Placement placement = placeTile(tx, tz, scale, true);
                if (placement.regionsW <= 0 || placement.regionsH <= 0)
                    continue;
                if (visibleIds_.count(placement.id) ||
                    !prefetchIds_.insert(placement.id).second)
                    continue;
                plan.prefetch.push_back(placement);
            }
        }
        std::stable_sort(plan.prefetch.begin(), plan.prefetch.end(), ahead);
    }

    plan_ = std::move(plan);
    if (!sameViewport) planStartNanos_ = anym::measure::nowNanos();
    wake_.notify_all();
    return true;
}

Placement Streamer::placeTile(int64_t imageTileX, int64_t imageTileZ, int scale,
                              bool prefetch) const {
    Placement placement;
    placement.imageTileX = imageTileX;
    placement.imageTileZ = imageTileZ;
    placement.prefetch = prefetch;

    const int rpt = config_.regionsPerTile;
    const int64_t tileColumns = (int64_t(source_.regionsX) + rpt - 1) / rpt;
    const int64_t tileRows = (int64_t(source_.regionsZ) + rpt - 1) / rpt;
    if (tileColumns <= 0 || tileRows <= 0) return placement;

    int64_t canonicalX = 0;
    int64_t canonicalZ = 0;
    int64_t periodX = 0;
    int64_t periodZ = 0;
    int64_t regionX0 = 0;
    int64_t regionZ0 = 0;
    int64_t displayX0 = 0;
    int64_t displayZ0 = 0;
    const bool sphereTiles = source_.sphere && source_.regionsX % rpt == 0 &&
                             source_.regionsZ % rpt == 0;
    if (sphereTiles) {
        // Unfold the square into the signed chart. An odd atlas block is
        // reflected in both axes and rotated 180 degrees, which is the same
        // seam rule gameplay uses; the display cell stays where the caller
        // asked for it.
        const int64_t periodRegionsX = source_.regionsX;
        const int64_t periodRegionsZ = source_.regionsZ;
        const int64_t unwrappedX = imageTileX * rpt;
        const int64_t unwrappedZ = imageTileZ * rpt;
        const int64_t blockX = floorDiv(unwrappedX, periodRegionsX);
        const int64_t blockZ = floorDiv(unwrappedZ, periodRegionsZ);
        const int64_t localX = unwrappedX - blockX * periodRegionsX;
        const int64_t localZ = unwrappedZ - blockZ * periodRegionsZ;
        const bool rotate = ((blockX + blockZ) & 1) != 0;
        regionX0 = rotate ? periodRegionsX - localX - rpt : localX;
        regionZ0 = rotate ? periodRegionsZ - localZ - rpt : localZ;
        displayX0 = unwrappedX;
        displayZ0 = unwrappedZ;
        placement.rotated = rotate;
        canonicalX = regionX0 / rpt;
        canonicalZ = regionZ0 / rpt;
    } else {
        if (source_.wrap.enabled()) {
            canonicalX = WorldWrap::mod(imageTileX, tileColumns);
            periodX = floorDiv(imageTileX, tileColumns);
        } else {
            if (imageTileX < 0 || imageTileX >= tileColumns) return placement;
            canonicalX = imageTileX;
        }
        if (source_.wrap.wrapsZ()) {
            canonicalZ = WorldWrap::mod(imageTileZ, tileRows);
            periodZ = floorDiv(imageTileZ, tileRows);
        } else {
            if (imageTileZ < 0 || imageTileZ >= tileRows) return placement;
            canonicalZ = imageTileZ;
        }
        regionX0 = canonicalX * rpt;
        regionZ0 = canonicalZ * rpt;
        displayX0 = regionX0 + periodX * source_.regionsX;
        displayZ0 = regionZ0 + periodZ * source_.regionsZ;
    }

    const int64_t regionX1 =
        std::min(regionX0 + rpt, int64_t(source_.regionsX));
    const int64_t regionZ1 =
        std::min(regionZ0 + rpt, int64_t(source_.regionsZ));
    if (regionX1 <= regionX0 || regionZ1 <= regionZ0) return Placement{};

    placement.id = TileId{canonicalX, canonicalZ, scale};
    placement.regionX = double(displayX0);
    placement.regionZ = double(displayZ0);
    placement.sourceRegionX = double(regionX0);
    placement.sourceRegionZ = double(regionZ0);
    placement.regionsW = int(regionX1 - regionX0);
    placement.regionsH = int(regionZ1 - regionZ0);
    placement.pixelWidth = std::max(
        1, int(std::lround(double(placement.regionsW) * double(scale))));
    placement.pixelHeight = std::max(
        1, int(std::lround(double(placement.regionsH) * double(scale))));
    return placement;
}

bool Streamer::nextTileLocked(Placement& placement, int& firstLevel) const {
    const auto missingLevel = [&](const Placement& candidate, int levels) {
        if (failed_.contains(candidate.id) || inFlight_.contains(candidate.id))
            return -1;
        const auto it = cache_.find(candidate.id);
        for (int level = 0; level < levels; ++level) {
            if (it == cache_.end() || level >= int(it->second.levels.size()) ||
                !it->second.levels[size_t(level)].image)
                return level;
        }
        return -1;
    };

    // One worker owns one tile and publishes all its passes in order before
    // claiming the next tile. A partly cached tile resumes at its next missing
    // pass. Visible tiles finish before the prefetch ring starts a coarse pass.
    for (const auto& entry : plan_.visible) {
        const int level = missingLevel(entry, config_.detailLevels);
        if (level < 0) continue;
        placement = entry;
        firstLevel = level;
        return true;
    }
    for (const auto& entry : plan_.prefetch) {
        if (missingLevel(entry, 1) != 0) continue;
        placement = entry;
        firstLevel = 0;
        return true;
    }
    return false;
}

bool Streamer::hasWorkLocked() const {
    if (!builder_ || source_.regionsX <= 0 || source_.regionsZ <= 0)
        return false;
    Placement placement;
    int level = 0;
    return nextTileLocked(placement, level);
}

int Streamer::pump(int budget, const std::function<bool()>& cancelled) {
    if (budget <= 0 || config_.async) return 0;
    int built = 0;
    while (built < budget) {
        if (cancelled && cancelled()) break;
        Placement base;
        int firstLevel = 0;
        int levelCount = 1;
        {
            std::lock_guard lock(mutex_);
            if (!nextTileLocked(base, firstLevel)) break;
            levelCount = config_.detailLevels;
        }

        for (int level = firstLevel; level < levelCount && built < budget;
             ++level) {
            if (cancelled && cancelled()) return built;
            Placement placement = atDetailLevel(base, level, levelCount);
            Builder builder;
            uint64_t epoch = 0;
            int samplesPerRegion = 4;
            {
                std::lock_guard lock(mutex_);
                builder = builder_;
                epoch = sourceEpoch_;
                samplesPerRegion =
                    samplesAtLevel(config_.samplesPerRegion, level, levelCount);
            }
            if (!builder) return built;

            preview_raster::Image image;
            bool ok = false;
            try {
                BuildRequest request;
                request.placement = placement;
                request.samplesPerRegion = samplesPerRegion;
                request.cancelled = cancelled;
                request.level = level;
                request.levelCount = levelCount;
                ok = builder(request, image);
            } catch (...) {
                ok = false;
            }
            if (!ok || image.empty()) return built;

            {
                std::lock_guard lock(mutex_);
                if (epoch != sourceEpoch_) {
                    ++stats_.staleDrops;
                    return built;
                }
                if (insertLocked(base.id, level, std::move(image))) {
                    ++stats_.builtTiles;
                    if (placement.prefetch)
                        ++stats_.prefetchBuilt;
                    else
                        ++stats_.visibleBuilt;
                    anym::measure::count("regional tiles built");
                    ++built;
                }
            }
        }
    }
    return built;
}

bool Streamer::insertLocked(const TileId& id, int level,
                            preview_raster::Image&& image) {
    Entry& entry = cache_[id];
    if (entry.levels.empty()) entry.levels.resize(config_.detailLevels);
    if (level < 0 || level >= int(entry.levels.size())) return false;
    LevelEntry& slot = entry.levels[size_t(level)];
    if (slot.image) cacheBytes_ -= slot.bytes;
    slot.image = std::shared_ptr<const preview_raster::Image>(
        std::make_shared<preview_raster::Image>(std::move(image)));
    slot.bytes = imageBytes(*slot.image);
    slot.serial = ++serialClock_;
    entry.lastUse = ++useClock_;

    failed_.erase(id);
    cacheBytes_ += slot.bytes;
    evictLocked();
    stats_.highWaterBytes = std::max(stats_.highWaterBytes, cacheBytes_);
    anym::measure::noteScalar("regional cache bytes", double(cacheBytes_));
    anym::measure::noteScalar("regional cache high water",
                              double(stats_.highWaterBytes));
    if (visibleIds_.count(id)) {
        const double latencyMs =
            double(anym::measure::nowNanos() - planStartNanos_) / 1e6;
        anym::measure::noteScalar("regional visible tile latency ms",
                                  latencyMs);
        anym::measure::count("regional visible tiles ready");
    }
    return true;
}

size_t Streamer::entryBytes(const Entry& entry) const {
    size_t bytes = 0;
    for (const auto& level : entry.levels) bytes += level.bytes;
    return bytes;
}

void Streamer::evictLocked() {
    const size_t budget = config_.maxCacheBytes;
    while (!cache_.empty() &&
           (cacheBytes_ > budget || cache_.size() > config_.maxCacheEntries)) {
        auto victim = cache_.end();
        for (auto it = cache_.begin(); it != cache_.end(); ++it) {
            if (visibleIds_.count(it->first)) continue;
            if (victim == cache_.end() ||
                it->second.lastUse < victim->second.lastUse)
                victim = it;
        }
        if (victim == cache_.end()) {
            for (auto it = cache_.begin(); it != cache_.end(); ++it) {
                if (victim == cache_.end() ||
                    it->second.lastUse < victim->second.lastUse)
                    victim = it;
            }
        }
        if (victim == cache_.end()) break;
        // Retry evicted tiles on a new plan, avoiding a rebuild loop if
        // the current viewport alone exceeds the byte budget.
        failed_.insert(victim->first);
        cacheBytes_ -= entryBytes(victim->second);
        cache_.erase(victim);
        ++stats_.evictions;
    }
}

std::shared_ptr<const preview_raster::Image> Streamer::tile(const TileId& id,
                                                            uint64_t* serial,
                                                            int* level) {
    std::lock_guard lock(mutex_);
    const auto it = cache_.find(id);
    if (it == cache_.end()) return {};
    int finest = -1;
    for (int i = 0; i < int(it->second.levels.size()); ++i)
        if (it->second.levels[size_t(i)].image) finest = i;
    if (finest < 0) return {};
    it->second.lastUse = ++useClock_;
    ++stats_.cacheHits;
    anym::measure::count("regional cache hits");
    const LevelEntry& entry = it->second.levels[size_t(finest)];
    if (serial) *serial = entry.serial;
    if (level) *level = finest;
    return entry.image;
}

std::shared_ptr<const preview_raster::Image> Streamer::tileAtLevel(
    const TileId& id, int level, uint64_t* serial) {
    std::lock_guard lock(mutex_);
    const auto it = cache_.find(id);
    if (it == cache_.end() || level < 0 ||
        level >= int(it->second.levels.size()))
        return {};
    const LevelEntry& entry = it->second.levels[size_t(level)];
    if (!entry.image) return {};
    it->second.lastUse = ++useClock_;
    ++stats_.cacheHits;
    anym::measure::count("regional cache hits");
    if (serial) *serial = entry.serial;
    return entry.image;
}

bool Streamer::hasTile(const TileId& id) const {
    std::lock_guard lock(mutex_);
    const auto it = cache_.find(id);
    if (it == cache_.end()) return false;
    for (const auto& level : it->second.levels)
        if (level.image) return true;
    return false;
}

int Streamer::detailLevels() const {
    std::lock_guard lock(mutex_);
    return config_.detailLevels;
}

bool Streamer::unavailable(const TileId& id) const {
    std::lock_guard lock(mutex_);
    return failed_.contains(id);
}

Stats Streamer::stats() const {
    std::lock_guard lock(mutex_);
    Stats out = stats_;
    out.cacheBytes = cacheBytes_;
    out.cacheEntries = cache_.size();
    return out;
}

}  // namespace preview_regional
