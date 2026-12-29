#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <vector>

#include "core/color.hpp"
#include "core/geometry.hpp"
#include "world/generation/surface_sampler.hpp"
#include "world/preview/preview_stage.hpp"

class IAssets;

namespace preview_river_clip {

constexpr int FramesPerSecond = 30;
constexpr int MaxSide = 768;
// Site-view raster density. The captured field and the rasterizer must use
// the same samples-per-region value so each lattice node reads one sample.
constexpr int SiteSamplesPerRegion = 64;
inline constexpr Color Water{54, 108, 162, 255};
using Cancel = std::shared_ptr<std::atomic<bool>>;
using Clock = std::chrono::steady_clock;
inline constexpr int ClipSeconds = 5;
inline constexpr int FrameCount = ClipSeconds * FramesPerSecond;
inline constexpr auto FrameDuration =
    std::chrono::duration_cast<Clock::duration>(
        std::chrono::duration<double>(1.0 / FramesPerSecond));

// One point of an unwrapped river centreline. `width` is the full wetted
// width in tiles and follows the same runoff-driven profile as the finished
// wide-river map so the clip and the later site view show the same channel.
struct Point {
    double x, z;
    float strength;
    float width = 0.f;
};

// A bounded grid of real generated surface samples. It is sampled at the
// Hydrology barrier so the worker can draw the most detailed site palette
// without reading the generator's live World.
struct SurfaceField {
    int x0 = 0, z0 = 0;
    int step = 1;
    int width = 0, height = 0;
    std::vector<GeneratedSurfaceSample> samples;

    const GeneratedSurfaceSample& at(int x, int z) const;
    size_t byteSize() const;
};

struct Crop {
    size_t river = 0;
    Rect bounds;
    std::vector<Point> route;
    int cellX = 0, cellZ = 0, cellWidth = 0, cellHeight = 0;
    std::vector<PreviewCell> cells;
    SurfaceField surface;
};

struct Inputs {
    uint64_t generation = 0;
    Cancel cancel;
    int pixelWidth = 0, pixelHeight = 0;
    int worldWidth = 0, worldHeight = 0;
    int generatorVersion = 0;
    // A sphere atlas is a bounded folded square, not a repeating rectangle.
    // Its routes are already unwrapped and its crops stay inside the atlas.
    bool sphere = false;
    WorldWrap wrap;
    uint32_t seed = 0;
    const IAssets* assets = nullptr;
    std::vector<Crop> crops;
    std::shared_ptr<const features::Context> featureContext;

    bool stopped() const {
        return cancel && cancel->load(std::memory_order_relaxed);
    }
    size_t byteSize() const;
};

// Select routes and keep their local marine classification while drainage
// still owns it. Fill the remaining fields at the Hydrology barrier.
void select(Inputs& inputs, const World& world, int panelWidth, int panelHeight,
            const std::function<bool(size_t)>& sea);
void captureTerrain(Inputs& inputs, const World& world, const IAssets& assets);

struct RevealPixel {
    uint32_t index;
    std::array<uint8_t, 3> rgb;
    uint8_t frame;
};

struct Clip {
    uint64_t generation = 0;
    int width = 0, height = 0;
    std::vector<uint8_t> rgba;
    std::vector<RevealPixel> river;
    size_t byteSize() const;
    bool complete() const;
    bool advance(int frame);

    size_t revealed = 0;
};

Clip bake(const Inputs& inputs, size_t crop);

// Called on the owning thread. The async job owns its inputs and never
// publishes directly to the widget. An injected baker lets tests gate it.
class Baker {
   public:
    using Build = std::function<Clip(const Inputs&, size_t)>;
    ~Baker();
    void start(std::shared_ptr<const Inputs> next, Build build = bake);
    std::optional<Clip> take();
    void request();
    void stop();
    bool active() const { return bool(inputs); }

   private:
    std::shared_ptr<const Inputs> inputs;
    Build build;
    std::future<Clip> pending;
    size_t nextCrop = 0;
    bool firstBake = true;
};

// Time starts at the first presentation. Slow draws skip reveal steps while
// successive uploads stay at least one frame interval apart.
class Playback {
   public:
    void overviewDrawn(Clock::time_point now);
    bool next(Clock::time_point now, bool ready);
    void presented(Clock::time_point now, int index);
    int frame(Clock::time_point now) const;
    int shown() const { return shownFrame; }

   private:
    std::optional<Clock::time_point> overview;
    Clock::time_point startedAt{};
    Clock::time_point shownAt{};
    int shownFrame = -1;
};

}  // namespace preview_river_clip
