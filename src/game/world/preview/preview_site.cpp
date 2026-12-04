#include "world/preview/preview_site.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace preview_site {
namespace {

int clampInt(int value, int low, int high) {
    return std::clamp(value, low, high);
}

int levelPixels(int targetPixels, int samples, int targetSamples) {
    if (targetSamples <= 0) return std::max(1, targetPixels);
    const double scale = double(samples) / double(std::max(1, targetSamples));
    return clampInt(int(std::lround(double(targetPixels) * scale)), 1,
                    std::max(1, targetPixels));
}

bool samePlan(const Plan& a, const Plan& b) {
    if (a.valid != b.valid) return false;
    if (!a.valid) return true;
    if (a.x0 != b.x0 || a.z0 != b.z0 || a.x1 != b.x1 || a.z1 != b.z1)
        return false;
    if (a.footprintTiles != b.footprintTiles || a.pixelWidth != b.pixelWidth ||
        a.pixelHeight != b.pixelHeight)
        return false;
    if (a.levels.size() != b.levels.size()) return false;
    for (size_t i = 0; i < a.levels.size(); ++i) {
        if (a.levels[i].samplesPerRegion != b.levels[i].samplesPerRegion ||
            a.levels[i].pixelWidth != b.levels[i].pixelWidth ||
            a.levels[i].pixelHeight != b.levels[i].pixelHeight)
            return false;
    }
    return true;
}

}  // namespace

Plan makePlan(const View& view, const Config& config) {
    Plan plan;
    if (view.panelWidth <= 0 || view.panelHeight <= 0 ||
        view.footprintTiles <= 0)
        return plan;

    const double uiScale = double(std::max(view.uiScale, 0.01f));
    const int panelSide = std::min(view.panelWidth, view.panelHeight);
    const int targetPixels =
        clampInt(int(std::lround(double(panelSide) * uiScale)), 1,
                 std::max(1, config.maxImageSide));

    plan.valid = true;
    plan.footprintTiles = view.footprintTiles;
    plan.pixelWidth = targetPixels;
    plan.pixelHeight = targetPixels;

    const double half = double(view.footprintTiles) * 0.5;
    const double tileX0 = view.centerTileX - half;
    const double tileZ0 = view.centerTileZ - half;
    plan.x0 = tileX0 / double(WorldWrap::RegionSize);
    plan.z0 = tileZ0 / double(WorldWrap::RegionSize);
    plan.x1 =
        (tileX0 + double(view.footprintTiles)) / double(WorldWrap::RegionSize);
    plan.z1 =
        (tileZ0 + double(view.footprintTiles)) / double(WorldWrap::RegionSize);

    const int maxSamples =
        clampInt(config.maxSamplesPerRegion, 1, WorldWrap::RegionSize);
    const int initial = clampInt(config.initialSamplesPerRegion, 1, maxSamples);

    // Match the sample lattice to the drawable resolution, but never spend
    // more than one probe per terrain tile. A four-region site at 512 pixels
    // with no high-DPI scaling therefore stops at 128 samples per region.
    const double tilesPerPixel =
        double(view.footprintTiles) / double(targetPixels);
    const int required = clampInt(int(std::ceil(double(WorldWrap::RegionSize) /
                                                std::max(tilesPerPixel, 1e-9))),
                                  1, maxSamples);
    const int target = std::max(initial, required);

    int samples = initial;
    for (;;) {
        const int pixels = levelPixels(targetPixels, samples, target);
        plan.levels.push_back({samples, pixels, pixels});
        if (samples >= target) break;
        const int next = std::min(samples * 2, target);
        if (next <= samples) break;
        samples = next;
    }
    return plan;
}

Streamer::Streamer() = default;

Streamer::~Streamer() { clear(); }

void Streamer::configure(const Config& config) {
    stopWorker();
    std::lock_guard lock(mutex_);
    config_ = config;
    config_.initialSamplesPerRegion =
        std::clamp(config_.initialSamplesPerRegion, 1, WorldWrap::RegionSize);
    config_.maxSamplesPerRegion =
        std::clamp(config_.maxSamplesPerRegion, 1, WorldWrap::RegionSize);
    config_.maxImageSide = std::max(1, config_.maxImageSide);
    image_.reset();
    plan_ = {};
    nextLevel_ = 0;
    publishedLevel_ = -1;
    serial_ = 0;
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
        ++revision_;
        plan_ = {};
        nextLevel_ = 0;
        publishedLevel_ = -1;
        image_.reset();
        serial_ = 0;
        stats_ = {};
    }
    startWorker();
}

void Streamer::clear() {
    stopWorker();
    std::lock_guard lock(mutex_);
    ++revision_;
    source_ = {};
    builder_ = nullptr;
    plan_ = {};
    nextLevel_ = 0;
    publishedLevel_ = -1;
    image_.reset();
    serial_ = 0;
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
        int index = 0;
        uint64_t revision = 0;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this]() {
                return quit_ || (builder_ && source_.regionsX > 0 &&
                                 source_.regionsZ > 0 && plan_.valid &&
                                 nextLevel_ < int(plan_.levels.size()));
            });
            if (quit_) return;
            if (!nextLevelLocked(index, revision)) continue;
        }

        if (!buildLevel(index, revision)) {
            std::lock_guard lock(mutex_);
            if (revision == revision_ && nextLevel_ <= index && plan_.valid)
                nextLevel_ = int(plan_.levels.size());
        }
    }
}

bool Streamer::requestView(const View& view) {
    Plan next;
    {
        std::lock_guard lock(mutex_);
        if (source_.regionsX <= 0 || source_.regionsZ <= 0 || !builder_)
            return false;
        next = makePlan(view, config_);
        if (!next.valid) return false;
        if (samePlan(next, plan_)) return false;
        plan_ = std::move(next);
        ++revision_;
        nextLevel_ = 0;
        publishedLevel_ = -1;
        image_.reset();
        serial_ = 0;
        ++stats_.viewChanges;
    }

    // The interactive stream samples the terrain on its worker at every
    // level. Headless callers still receive the coarse pass synchronously.
    if (!config_.async) {
        uint64_t revision;
        {
            std::lock_guard lock(mutex_);
            revision = revision_;
        }
        if (!buildLevel(0, revision)) {
            std::lock_guard lock(mutex_);
            if (revision == revision_ && plan_.valid)
                nextLevel_ = int(plan_.levels.size());
        }
    }
    wake_.notify_all();
    startWorker();
    return true;
}

int Streamer::pump(int budget, const std::function<bool()>& cancelled) {
    if (budget <= 0 || config_.async) return 0;
    int built = 0;
    while (built < budget) {
        if (cancelled && cancelled()) break;
        int index = 0;
        uint64_t revision = 0;
        {
            std::lock_guard lock(mutex_);
            if (!nextLevelLocked(index, revision)) break;
        }
        if (!buildLevel(index, revision)) break;
        ++built;
    }
    return built;
}

std::shared_ptr<const preview_raster::Image> Streamer::image(
    uint64_t* serial, Progress* progress) const {
    std::lock_guard lock(mutex_);
    if (serial) *serial = serial_;
    if (progress) {
        progress->level = publishedLevel_;
        progress->levelCount = int(plan_.levels.size());
        progress->samplesPerRegion =
            publishedLevel_ >= 0 && publishedLevel_ < int(plan_.levels.size())
                ? plan_.levels[size_t(publishedLevel_)].samplesPerRegion
                : 0;
    }
    return image_;
}

const Plan& Streamer::plan() const {
    std::lock_guard lock(mutex_);
    return plan_;
}

bool Streamer::busy() const {
    std::lock_guard lock(mutex_);
    return builder_ && source_.regionsX > 0 && source_.regionsZ > 0 &&
           plan_.valid && nextLevel_ < int(plan_.levels.size());
}

Stats Streamer::stats() const {
    std::lock_guard lock(mutex_);
    return stats_;
}

bool Streamer::nextLevelLocked(int& index, uint64_t& revision) const {
    if (!builder_ || source_.regionsX <= 0 || source_.regionsZ <= 0 ||
        !plan_.valid || nextLevel_ >= int(plan_.levels.size()))
        return false;
    index = nextLevel_;
    revision = revision_;
    return true;
}

bool Streamer::buildLevel(int index, uint64_t revision) {
    BuildRequest request;
    Builder builder;
    {
        std::lock_guard lock(mutex_);
        if (revision != revision_ || !plan_.valid || index < 0 ||
            index >= int(plan_.levels.size()) || !builder_)
            return false;
        const Level& level = plan_.levels[size_t(index)];
        request.x0 = plan_.x0;
        request.z0 = plan_.z0;
        request.x1 = plan_.x1;
        request.z1 = plan_.z1;
        request.pixelWidth = level.pixelWidth;
        request.pixelHeight = level.pixelHeight;
        request.samplesPerRegion = level.samplesPerRegion;
        request.cancelled = [this, revision] {
            std::lock_guard lock(mutex_);
            return quit_ || revision != revision_;
        };
        builder = builder_;
    }

    preview_raster::Image image;
    bool built = false;
    try {
        built = builder(request, image);
    } catch (...) {
        built = false;
    }
    if (!built || image.empty()) return false;

    publishLevel(index, revision, std::move(image));
    return true;
}

void Streamer::publishLevel(int index, uint64_t revision,
                            preview_raster::Image image) {
    std::lock_guard lock(mutex_);
    if (quit_ || revision != revision_) {
        ++stats_.staleDrops;
        return;
    }
    image_ = std::make_shared<const preview_raster::Image>(std::move(image));
    serial_ = ++serialClock_;
    publishedLevel_ = std::max(publishedLevel_, index);
    nextLevel_ = std::max(nextLevel_, index + 1);
    ++stats_.builtLevels;
}

}  // namespace preview_site
