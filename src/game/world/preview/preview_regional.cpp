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
    config_.prefetchRing = std::max(0, config_.prefetchRing);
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
    if (worker_.joinable() || !builder_) return;
    quit_ = false;
    worker_ = std::thread([this]() { workerLoop(); });
}

void Streamer::stopWorker() {
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    wake_.notify_all();
    if (worker_.joinable()) worker_.join();
    std::lock_guard lock(mutex_);
    quit_ = false;
}

void Streamer::workerLoop() {
    for (;;) {
        Placement placement;
        Builder builder;
        uint64_t epoch = 0;
        int samplesPerRegion = 4;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this]() { return quit_ || hasWorkLocked(); });
            if (quit_) return;
            if (!nextBuildLocked(placement)) continue;
            builder = builder_;
            epoch = sourceEpoch_;
            samplesPerRegion = config_.samplesPerRegion;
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
                built = builder(BuildRequest{placement, samplesPerRegion,
                                             [this, epoch] {
                                                 std::lock_guard lock(mutex_);
                                                 return quit_ ||
                                                        epoch != sourceEpoch_;
                                             }},
                                image);
            } catch (...) {
                built = false;
            }
        }
        if (!built || image.empty()) {
            std::lock_guard lock(mutex_);
            if (!quit_ && epoch == sourceEpoch_) failed_.insert(placement.id);
            continue;
        }

        {
            std::lock_guard lock(mutex_);
            if (quit_ || epoch != sourceEpoch_) {
                ++stats_.staleDrops;
                continue;
            }
            if (insertLocked(placement.id, std::move(image))) {
                ++stats_.builtTiles;
                anym::measure::count("regional tiles built");
                if (placement.prefetch)
                    ++stats_.prefetchBuilt;
                else
                    ++stats_.visibleBuilt;
            }
        }
    }
}

bool Streamer::requestView(const View& view) {
    if (view.viewportWidth <= 0 || view.viewportHeight <= 0) return false;

    const int scale =
        std::max(1, int(std::lround(double(config_.logicalPixelsPerRegion) *
                                    double(std::max(view.uiScale, 0.01f)))));
    std::lock_guard lock(mutex_);
    if (source_.regionsX <= 0 || source_.regionsZ <= 0) return false;
    if (hasView_ && scale == plan_.scale &&
        view.viewportWidth == lastView_.viewportWidth &&
        view.viewportHeight == lastView_.viewportHeight &&
        std::abs(view.centerRegionX - lastView_.centerRegionX) < 0.01 &&
        std::abs(view.centerRegionZ - lastView_.centerRegionZ) < 0.01)
        return false;

    const double dx =
        hasView_ ? view.centerRegionX - lastView_.centerRegionX : 0.0;
    const double dz =
        hasView_ ? view.centerRegionZ - lastView_.centerRegionZ : 0.0;
    lastView_ = view;
    hasView_ = true;
    failed_.clear();

    const int rpt = config_.regionsPerTile;
    const double halfW = double(view.viewportWidth) / double(2 * scale);
    const double halfH = double(view.viewportHeight) / double(2 * scale);
    const double left = view.centerRegionX - halfW;
    const double right = view.centerRegionX + halfW;
    const double top = view.centerRegionZ - halfH;
    const double bottom = view.centerRegionZ + halfH;

    const int64_t firstX = int64_t(std::floor(left / rpt));
    const int64_t lastX = int64_t(std::ceil(right / rpt)) - 1;
    const int64_t firstZ = int64_t(std::floor(top / rpt));
    const int64_t lastZ = int64_t(std::ceil(bottom / rpt)) - 1;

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

    // Build the middle of the view first. Drawing order is irrelevant because
    // the images tile the view without overlapping.
    std::stable_sort(
        plan.visible.begin(), plan.visible.end(),
        [&](const Placement& a, const Placement& b) {
            return squaredDistance(a.regionX, a.regionZ, view.centerRegionX,
                                   view.centerRegionZ) <
                   squaredDistance(b.regionX, b.regionZ, view.centerRegionX,
                                   view.centerRegionZ);
        });

    const int ring = config_.prefetchRing;
    if (ring > 0) {
        std::set<TileId> added;
        for (int64_t tz = firstZ - ring; tz <= lastZ + ring; ++tz) {
            for (int64_t tx = firstX - ring; tx <= lastX + ring; ++tx) {
                if (tx >= firstX && tx <= lastX && tz >= firstZ && tz <= lastZ)
                    continue;
                const Placement placement = placeTile(tx, tz, scale, true);
                if (placement.regionsW <= 0 || placement.regionsH <= 0)
                    continue;
                if (visibleIds_.count(placement.id) ||
                    !added.insert(placement.id).second)
                    continue;
                plan.prefetch.push_back(placement);
            }
        }
        const double directionLength = std::hypot(dx, dz);
        std::stable_sort(
            plan.prefetch.begin(), plan.prefetch.end(),
            [&](const Placement& a, const Placement& b) {
                const double ax =
                    a.regionX + a.regionsW * 0.5 - view.centerRegionX;
                const double az =
                    a.regionZ + a.regionsH * 0.5 - view.centerRegionZ;
                const double bx =
                    b.regionX + b.regionsW * 0.5 - view.centerRegionX;
                const double bz =
                    b.regionZ + b.regionsH * 0.5 - view.centerRegionZ;
                if (directionLength > 1e-6) {
                    const double leadA = (ax * dx + az * dz) / directionLength;
                    const double leadB = (bx * dx + bz * dz) / directionLength;
                    if (std::abs(leadA - leadB) > 1e-9) return leadA > leadB;
                }
                return ax * ax + az * az < bx * bx + bz * bz;
            });
    }

    plan_ = std::move(plan);
    planStartNanos_ = anym::measure::nowNanos();
    ++planRevision_;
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

    const int64_t regionX0 = canonicalX * rpt;
    const int64_t regionZ0 = canonicalZ * rpt;
    const int64_t regionX1 =
        std::min(regionX0 + rpt, int64_t(source_.regionsX));
    const int64_t regionZ1 =
        std::min(regionZ0 + rpt, int64_t(source_.regionsZ));

    placement.id = TileId{canonicalX, canonicalZ, scale};
    placement.regionX = double(regionX0 + periodX * source_.regionsX);
    placement.regionZ = double(regionZ0 + periodZ * source_.regionsZ);
    placement.regionsW = int(regionX1 - regionX0);
    placement.regionsH = int(regionZ1 - regionZ0);
    placement.pixelWidth = std::max(
        1, int(std::lround(double(placement.regionsW) * double(scale))));
    placement.pixelHeight = std::max(
        1, int(std::lround(double(placement.regionsH) * double(scale))));
    return placement;
}

bool Streamer::nextBuildLocked(Placement& placement) const {
    for (const auto& entry : plan_.visible) {
        if (failed_.count(entry.id)) continue;
        if (cache_.find(entry.id) == cache_.end()) {
            placement = entry;
            return true;
        }
    }
    for (const auto& entry : plan_.prefetch) {
        if (failed_.count(entry.id)) continue;
        if (cache_.find(entry.id) == cache_.end()) {
            placement = entry;
            return true;
        }
    }
    return false;
}

bool Streamer::hasWorkLocked() const {
    if (!builder_ || source_.regionsX <= 0 || source_.regionsZ <= 0)
        return false;
    for (const auto& entry : plan_.visible)
        if (!failed_.count(entry.id) && cache_.find(entry.id) == cache_.end())
            return true;
    for (const auto& entry : plan_.prefetch)
        if (!failed_.count(entry.id) && cache_.find(entry.id) == cache_.end())
            return true;
    return false;
}

int Streamer::pump(int budget, const std::function<bool()>& cancelled) {
    if (budget <= 0 || config_.async) return 0;
    int built = 0;
    while (built < budget) {
        if (cancelled && cancelled()) break;
        Placement placement;
        Builder builder;
        uint64_t epoch = 0;
        int samplesPerRegion = 4;
        {
            std::lock_guard lock(mutex_);
            if (!nextBuildLocked(placement)) break;
            builder = builder_;
            epoch = sourceEpoch_;
            samplesPerRegion = config_.samplesPerRegion;
        }
        if (!builder) break;

        preview_raster::Image image;
        bool ok = false;
        try {
            ok = builder(BuildRequest{placement, samplesPerRegion, cancelled},
                         image);
        } catch (...) {
            ok = false;
        }
        if (!ok || image.empty()) break;

        {
            std::lock_guard lock(mutex_);
            if (epoch != sourceEpoch_) {
                ++stats_.staleDrops;
                continue;
            }
            if (insertLocked(placement.id, std::move(image))) {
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
    return built;
}

bool Streamer::insertLocked(const TileId& id, preview_raster::Image&& image) {
    Entry entry;
    entry.image = std::shared_ptr<const preview_raster::Image>(
        std::make_shared<preview_raster::Image>(std::move(image)));
    entry.bytes = imageBytes(*entry.image);
    entry.serial = ++serialClock_;
    entry.lastUse = ++useClock_;

    auto existing = cache_.find(id);
    if (existing != cache_.end()) {
        cacheBytes_ -= existing->second.bytes;
        cache_.erase(existing);
    }
    failed_.erase(id);
    cacheBytes_ += entry.bytes;
    cache_.emplace(id, std::move(entry));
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

void Streamer::evictLocked() {
    const size_t budget = config_.maxCacheBytes;
    while (cacheBytes_ > budget && !cache_.empty()) {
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
        // A prefetched tile that does not fit the byte budget is not rebuilt
        // for this view revision; it becomes useful only when a pan makes it
        // visible, which clears the skip set.
        if (!visibleIds_.count(victim->first)) failed_.insert(victim->first);
        cacheBytes_ -= victim->second.bytes;
        cache_.erase(victim);
        ++stats_.evictions;
    }
}

std::shared_ptr<const preview_raster::Image> Streamer::tile(const TileId& id,
                                                            uint64_t* serial) {
    std::lock_guard lock(mutex_);
    const auto it = cache_.find(id);
    if (it == cache_.end()) return {};
    it->second.lastUse = ++useClock_;
    ++stats_.cacheHits;
    anym::measure::count("regional cache hits");
    if (serial) *serial = it->second.serial;
    return it->second.image;
}

bool Streamer::hasTile(const TileId& id) const {
    std::lock_guard lock(mutex_);
    return cache_.find(id) != cache_.end();
}

Stats Streamer::stats() const {
    std::lock_guard lock(mutex_);
    Stats out = stats_;
    out.cacheBytes = cacheBytes_;
    out.cacheEntries = cache_.size();
    return out;
}

}  // namespace preview_regional
