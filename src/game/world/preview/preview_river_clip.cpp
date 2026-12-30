#include "world/preview/preview_river_clip.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <numeric>
#include <random>

#include "core/measurement.hpp"
#include "world/generation/soil_generator.hpp"
#include "world/preview/preview_raster.hpp"
#include "world/preview/preview_surface.hpp"
#include "world/save/world_meta.hpp"
#include "world/world.hpp"

namespace preview_river_clip {
namespace {
using namespace std::chrono_literals;

constexpr double LongSideRegions = 4.0;
constexpr double MinVisibleRegions = 1.0;
constexpr int MaxCrops = 4;
constexpr int MaxCandidates = 256;
// Points per region along a coarse drainage segment. The shape itself comes
// from the natural-river cubic, so this only controls how smoothly the
// animated front and the clipped exit are sampled.
constexpr double RouteSamplesPerRegion = 32.0;
constexpr int ClipSampleStep = WorldWrap::RegionSize / SiteSamplesPerRegion;
constexpr int ClipSurfaceHaloNodes = 4;
constexpr float MaxRunoff = 8192.f;
static_assert(ClipSampleStep > 0);

float discharge(float strength) {
    return std::isfinite(strength) ? std::clamp(strength, 0.f, MaxRunoff) : 0.f;
}

std::vector<Point> unwrapRoute(const RiverPolyline& river,
                               const Inputs& inputs) {
    std::vector<Point> route;
    if (river.path.empty()) return route;
    route.reserve(river.path.size());
    const auto& [start, strength] = river.path.front();
    Point last{start.x + .5, start.y + .5, strength, 0.f};
    route.push_back(last);
    for (size_t i = 1; i < river.path.size(); ++i) {
        const auto& [point, runoff] = river.path[i];
        const double x = last.x + WorldWrap::deltaf(point.x + .5, last.x,
                                                    inputs.wrap.regions());
        const double z = last.z + WorldWrap::deltaf(point.y + .5, last.z,
                                                    inputs.wrap.regionsZ());
        if (x == last.x && z == last.z) continue;
        last = {x, z, runoff, 0.f};
        route.push_back(last);
    }
    return route;
}

// Visit a natural-looking centreline built from the coarse drainage route.
// It follows the same seeded meander and discharge-driven width as the
// finished wide-river map, but uses symmetric Catmull-Rom tangents so the
// closer view has no cusp at every region-centre bend. The callback may stop
// early when a clip has left its fixed crop.
template <typename Emit>
bool visitNaturalRoute(const std::vector<Point>& route, const Inputs& inputs,
                       Emit&& emit) {
    if (route.size() < 2) return false;
    const bool wide = inputs.generatorVersion >= WorldMeta::WideRiverVersion;
    constexpr double side = WorldWrap::RegionSize;
    constexpr double twoPi = 2.0 * std::numbers::pi;
    const double maxRadius = wide ? side * .5 : 7.0;

    for (size_t i = 1; i < route.size(); ++i) {
        if (inputs.stopped()) return false;
        const Point& a = route[i - 1];
        const Point& b = route[i];
        const double dx = b.x - a.x;
        const double dz = b.z - a.z;
        if (dx == 0.0 && dz == 0.0) continue;

        // Symmetric Catmull-Rom tangents arrive and leave every junction at
        // the same angle. The two curves therefore meet smoothly instead of
        // leaving the sharp region-centre corners visible at this zoom.
        const double tangentX0 = i >= 2 ? .5 * (b.x - route[i - 2].x) : dx;
        const double tangentZ0 = i >= 2 ? .5 * (b.z - route[i - 2].z) : dz;
        const double tangentX1 =
            i + 1 < route.size() ? .5 * (route[i + 1].x - a.x) : dx;
        const double tangentZ1 =
            i + 1 < route.size() ? .5 * (route[i + 1].z - a.z) : dz;

        const int samples =
            std::max(4, int(std::ceil(std::max(std::abs(dx), std::abs(dz)) *
                                      RouteSamplesPerRegion)));
        int64_t tileX = int64_t(std::llround(a.x * side));
        int64_t tileZ = int64_t(std::llround(a.z * side));
        if (inputs.wrap.enabled()) tileX = inputs.wrap.wrapTile(tileX);
        if (inputs.wrap.wrapsZ()) tileZ = inputs.wrap.wrapTileZ(tileZ);
        const double phase =
            SoilGenerator::unit(tileX, tileZ, inputs.seed) * twoPi;
        const float from = discharge(a.strength);
        const float to = discharge(b.strength);

        for (int step = 0; step <= samples; ++step) {
            if ((step & 31) == 0 && inputs.stopped()) return false;
            if (step == 0 && i > 1) continue;
            const double t = double(step) / samples;
            const double t2 = t * t;
            const double ease = t2 * (3.0 - 2.0 * t);
            const double h0 = t * (1.0 - t) * (1.0 - t);
            const double h1 = -t2 * (1.0 - t);
            const double wave = .085 * std::sin(twoPi * t + phase) * 16.0 * t2 *
                                (1.0 - t) * (1.0 - t);
            const double x =
                a.x + ease * dx + h0 * tangentX0 + h1 * tangentX1 - dz * wave;
            const double z =
                a.z + ease * dz + h0 * tangentZ0 + h1 * tangentZ1 + dx * wave;
            const float scale = float(std::sqrt(std::lerp(from, to, float(t))));
            float radiusBase = wide ? 2.f + .88f * scale : 1.25f + .24f * scale;
            radiusBase +=
                .55f * float(std::sin(phase + t * 9.0) * 4.0 * t * (1.0 - t));
            const float radius = std::clamp(std::round(radiusBase * 4.f) / 4.f,
                                            1.25f, float(maxRadius));
            const Point point{x, z, std::lerp(from, to, float(t)),
                              2.f * radius};
            if (!emit(point)) return false;
        }
    }
    return true;
}

bool inside(const Rect& rect, const Point& point) {
    return point.x >= rect.x && point.x <= rect.x + rect.width &&
           point.z >= rect.y && point.z <= rect.y + rect.height;
}

// Leave the crop through the first edge the segment touches. The caller only
// calls this for a segment that starts inside and ends outside.
Point exitPoint(const Point& from, const Point& to, const Rect& rect) {
    const double x1 = rect.x + rect.width;
    const double z1 = rect.y + rect.height;
    double t = 1.0;
    const double stepX = to.x - from.x;
    const double stepZ = to.z - from.z;
    if (stepX != 0.0) {
        if (to.x < rect.x) t = std::min(t, (rect.x - from.x) / stepX);
        if (to.x > x1) t = std::min(t, (x1 - from.x) / stepX);
    }
    if (stepZ != 0.0) {
        if (to.z < rect.y) t = std::min(t, (rect.y - from.z) / stepZ);
        if (to.z > z1) t = std::min(t, (z1 - from.z) / stepZ);
    }
    t = std::clamp(t, 0.0, 1.0);
    return {std::lerp(from.x, to.x, t), std::lerp(from.z, to.z, t),
            std::lerp(from.strength, to.strength, float(t)),
            std::lerp(from.width, to.width, float(t))};
}

double distance(const Point& a, const Point& b) {
    return std::hypot(b.x - a.x, b.z - a.z);
}

bool buildCrop(const RiverPolyline& river, const Inputs& inputs, Crop& crop,
               double& visibleLength) {
    const auto route = unwrapRoute(river, inputs);
    if (route.size() < 2) return false;
    const Point& source = route.front();
    // Follow the first downstream segment: it is the direction the player
    // should read as the river leaving its headwater. A later point can
    // already belong to a sharp bend and would rotate the whole crop away
    // from the visible channel.
    Point direction = route[1];
    double dx = direction.x - source.x;
    double dz = direction.z - source.z;
    double length = std::hypot(dx, dz);
    if (length == 0.0) {
        direction = route.back();
        dx = direction.x - source.x;
        dz = direction.z - source.z;
        length = std::hypot(dx, dz);
        if (length == 0.0) return false;
    }

    const int longSide = std::max(inputs.pixelWidth, inputs.pixelHeight);
    const double width = LongSideRegions * inputs.pixelWidth / longSide;
    const double height = LongSideRegions * inputs.pixelHeight / longSide;
    double x0 = source.x + width * (.28 * dx / length - .5);
    double z0 = source.z + height * (.28 * dz / length - .5);
    // A sphere clip is bounded inside its canonical atlas square; its folds
    // are not periodic repeats of the opposite edge.
    if (!inputs.wrap.enabled() && width <= inputs.worldWidth)
        x0 = std::clamp(x0, 0., inputs.worldWidth - width);
    if (!inputs.wrap.wrapsZ() && height <= inputs.worldHeight)
        z0 = std::clamp(z0, 0., inputs.worldHeight - height);
    crop.bounds = {float(x0), float(z0), float(width), float(height)};

    crop.route.clear();
    crop.route.reserve(size_t(LongSideRegions * RouteSamplesPerRegion) + 8);
    crop.route.push_back(source);
    Point last = source;
    visibleLength = 0.0;
    bool stopped = false;
    const bool finished =
        visitNaturalRoute(route, inputs, [&](const Point& point) {
            if (inside(crop.bounds, point)) {
                visibleLength += distance(last, point);
                last = point;
                crop.route.push_back(point);
                return true;
            }
            const Point exit = exitPoint(last, point, crop.bounds);
            if (inside(crop.bounds, exit) && distance(last, exit) > 0.0) {
                visibleLength += distance(last, exit);
                crop.route.push_back(exit);
            }
            stopped = true;
            return false;
        });
    if (!finished && !stopped) return false;
    if (inputs.stopped()) return false;
    return crop.route.size() >= 2 && visibleLength >= MinVisibleRegions;
}

float localRelief(const Inputs& inputs, const World& world, const Crop& crop) {
    constexpr int Grid = 5;
    int low = std::numeric_limits<int>::max();
    int high = std::numeric_limits<int>::min();
    for (int z = 0; z < Grid; ++z) {
        for (int x = 0; x < Grid; ++x) {
            const double rx =
                crop.bounds.x + (x + .5) * crop.bounds.width / Grid;
            const double rz =
                crop.bounds.y + (z + .5) * crop.bounds.height / Grid;
            int64_t ix = int64_t(std::floor(rx));
            int64_t iz = int64_t(std::floor(rz));
            if (inputs.wrap.enabled())
                ix = inputs.wrap.wrapRegion(ix);
            else
                ix = std::clamp<int64_t>(ix, 0, inputs.worldWidth - 1);
            if (inputs.wrap.wrapsZ())
                iz = inputs.wrap.wrapRegionZ(iz);
            else
                iz = std::clamp<int64_t>(iz, 0, inputs.worldHeight - 1);
            const auto& region =
                world.regions[size_t(iz) * inputs.worldWidth + size_t(ix)];
            low = std::min(low, region.land_height_sea_m);
            high = std::max(high, region.land_height_sea_m);
        }
    }
    return float(std::max(0, high - low));
}

size_t regionIndex(const Inputs& inputs, const Crop& crop, int x, int z) {
    const auto cx =
        inputs.wrap.enabled()
            ? inputs.wrap.wrapRegion(crop.cellX + x)
            : std::clamp<int64_t>(crop.cellX + x, 0, inputs.worldWidth - 1);
    const auto rz = inputs.wrap.wrapRegionZ(crop.cellZ + z);
    const auto cz = std::clamp<int64_t>(rz, 0, inputs.worldHeight - 1);
    return size_t(cz) * inputs.worldWidth + size_t(cx);
}

struct Pixel {
    float distance = std::numeric_limits<float>::infinity();
    float water = 0.f;
    float bank = 0.f;
};

double pixelRadius(const Point& point, const Crop& crop, const Inputs& inputs) {
    const double pixelsPerTileX =
        inputs.pixelWidth / (crop.bounds.width * WorldWrap::RegionSize);
    const double pixelsPerTileZ =
        inputs.pixelHeight / (crop.bounds.height * WorldWrap::RegionSize);
    const double radius =
        .5 * point.width * .5 * (pixelsPerTileX + pixelsPerTileZ);
    return std::max(.6, radius);
}

bool traceStroke(const Inputs& inputs, const Crop& crop,
                 std::vector<Pixel>& stroke, double& length) {
    const auto project = [&](const Point& point) {
        return Point{
            (point.x - crop.bounds.x) * inputs.pixelWidth / crop.bounds.width,
            (point.z - crop.bounds.y) * inputs.pixelHeight / crop.bounds.height,
            point.strength, point.width};
    };
    Point a = project(crop.route.front());
    for (size_t i = 1; i < crop.route.size(); ++i) {
        if (inputs.stopped()) return false;
        const Point b = project(crop.route[i]);
        const double dx = b.x - a.x;
        const double dz = b.z - a.z;
        const double span = std::hypot(dx, dz);
        if (span == 0.0) continue;
        const double r0 = pixelRadius(a, crop, inputs);
        const double r1 = pixelRadius(b, crop, inputs);
        const double b0 = r0 + 1.15;
        const double b1 = r1 + 1.15;
        const double margin = std::max(b0, b1) + 1.0;
        const int x0 =
            std::max(0, int(std::floor(std::min(a.x, b.x) - margin)));
        const int z0 =
            std::max(0, int(std::floor(std::min(a.z, b.z) - margin)));
        const int x1 = std::min(inputs.pixelWidth,
                                int(std::ceil(std::max(a.x, b.x) + margin)));
        const int z1 = std::min(inputs.pixelHeight,
                                int(std::ceil(std::max(a.z, b.z) + margin)));
        for (int z = z0; z < z1; ++z) {
            if (inputs.stopped()) return false;
            for (int x = x0; x < x1; ++x) {
                const double ax = x + .5 - a.x;
                const double az = z + .5 - a.z;
                const double t =
                    std::clamp((ax * dx + az * dz) / (span * span), 0., 1.);
                const double gap = std::hypot(ax - t * dx, az - t * dz);
                const float water =
                    float(std::clamp(std::lerp(r0, r1, t) + .5 - gap, 0., 1.));
                const float bank =
                    float(std::clamp(std::lerp(b0, b1, t) + .5 - gap, 0., 1.));
                if (bank <= 0.f) continue;
                auto& pixel = stroke[size_t(z) * inputs.pixelWidth + x];
                pixel.distance =
                    std::min(pixel.distance, float(length + t * span));
                pixel.water = std::max(pixel.water, water);
                pixel.bank = std::max(pixel.bank, bank);
            }
        }
        length += span;
        a = b;
    }
    return true;
}
}  // namespace

size_t Inputs::byteSize() const {
    size_t bytes = sizeof(*this) + crops.capacity() * sizeof(Crop);
    for (const auto& crop : crops)
        bytes += crop.route.capacity() * sizeof(Point) +
                 crop.cells.capacity() * sizeof(PreviewCell) +
                 crop.surface.byteSize();
    return bytes;
}

size_t SurfaceField::byteSize() const {
    return sizeof(*this) + samples.capacity() * sizeof(GeneratedSurfaceSample);
}

const GeneratedSurfaceSample& SurfaceField::at(int x, int z) const {
    static const GeneratedSurfaceSample empty{};
    if (samples.empty() || width <= 0 || height <= 0) return empty;
    const int ix =
        std::clamp(int(std::lround(double(x - x0) / double(std::max(1, step)))),
                   0, width - 1);
    const int iz =
        std::clamp(int(std::lround(double(z - z0) / double(std::max(1, step)))),
                   0, height - 1);
    return samples[size_t(iz) * width + ix];
}

void select(Inputs& inputs, const World& world, int panelWidth, int panelHeight,
            const std::function<bool(size_t)>& sea) {
    anym::measure::ScopedPhase phase("River clips/select");
    if (world.rivers.empty() || panelWidth <= 0 || panelHeight <= 0) return;
    const int longSide = std::max(panelWidth, panelHeight);
    const double scale = double(std::min(longSide, MaxSide)) / longSide;
    inputs.pixelWidth = std::max(1, int(std::lround(panelWidth * scale)));
    inputs.pixelHeight = std::max(1, int(std::lround(panelHeight * scale)));
    inputs.worldWidth = world.width;
    inputs.worldHeight = world.height;
    inputs.generatorVersion = world.generatorVersion;
    inputs.sphere = world.isSphere();
    inputs.wrap = previewMapWrap(inputs.sphere, world.wrap());
    inputs.seed = world.genSettings.feature_seed;
    inputs.featureContext = world.featureContext;

    // Walk a seed-dependent selection without a world-sized shuffle, then
    // keep the most legible routes. A bounded scan still leaves the generator
    // free to start the expensive hydrology pass immediately.
    struct Candidate {
        Crop crop;
        float score = 0.f;
        size_t river = 0;
    };
    std::mt19937_64 random(world.genSettings.seed ^ 0x9551a2f7f6dc9819ULL);
    const size_t count = world.rivers.size();
    std::uniform_int_distribution<size_t> index(0, count - 1);
    size_t river = index(random);
    size_t stride = 1 + index(random);
    while (std::gcd(stride, count) != 1) stride = stride % count + 1;

    std::vector<Candidate> best;
    best.reserve(MaxCrops + 1);
    const size_t examined = std::min<size_t>(count, MaxCandidates);
    for (size_t i = 0; i < examined && !inputs.stopped(); ++i) {
        const size_t candidate = river;
        river = (river + stride) % count;
        Crop crop;
        double visible = 0.0;
        if (!buildCrop(world.rivers[candidate], inputs, crop, visible))
            continue;
        crop.river = candidate;
        const float relief = localRelief(inputs, world, crop);
        const float score = float(visible) * 100.f + relief * 1.2f;
        best.push_back({std::move(crop), score, candidate});
        std::sort(best.begin(), best.end(),
                  [](const Candidate& a, const Candidate& b) {
                      if (a.score != b.score) return a.score > b.score;
                      return a.river < b.river;
                  });
        if (best.size() > MaxCrops) best.resize(MaxCrops);
    }
    if (inputs.stopped()) return;

    inputs.crops.reserve(best.size());
    for (auto& candidate : best) {
        if (inputs.stopped()) return;
        auto crop = std::move(candidate.crop);
        // Covers the regional climate kernel and sampled slope halo.
        constexpr int Halo = 4;
        crop.cellX = int(std::floor(crop.bounds.x)) - Halo;
        crop.cellZ = int(std::floor(crop.bounds.y)) - Halo;
        crop.cellWidth =
            int(std::ceil(double(crop.bounds.x) + crop.bounds.width)) + Halo -
            crop.cellX;
        crop.cellHeight =
            int(std::ceil(double(crop.bounds.y) + crop.bounds.height)) + Halo -
            crop.cellZ;
        crop.cells.resize(size_t(crop.cellWidth) * crop.cellHeight);
        for (int z = 0; z < crop.cellHeight; ++z) {
            if (inputs.stopped()) return;
            for (int x = 0; x < crop.cellWidth; ++x)
                if (sea(regionIndex(inputs, crop, x, z)))
                    crop.cells[size_t(z) * crop.cellWidth + x].flags =
                        PreviewCell::Wet;
        }
        inputs.crops.push_back(std::move(crop));
    }
}

void captureTerrain(Inputs& inputs, const World& world, const IAssets& assets) {
    anym::measure::ScopedPhase phase("River clips/capture terrain");
    inputs.assets = &assets;
    const auto surfaceInputs = std::make_shared<SurfaceInputCache>();
    preview_surface::Sampler sampler(world, assets, surfaceInputs,
                                     SurfaceSampler::PreviewSurface::RiverClip);
    const auto surface = sampler.source();
    for (auto& crop : inputs.crops) {
        for (int z = 0; z < crop.cellHeight; ++z) {
            if (inputs.stopped()) return;
            for (int x = 0; x < crop.cellWidth; ++x) {
                auto& cell = crop.cells[size_t(z) * crop.cellWidth + x];
                const bool marine = cell.wet();
                const size_t index = regionIndex(inputs, crop, x, z);
                cell = preview_stage::regionCell(world, index);
                cell.flags = marine ? PreviewCell::Wet : 0;
                cell.riverFlow = 0;
                cell.riverStrength = 0.f;
                cell.features.operations.remove(TerrainOp::Basin |
                                                TerrainOp::Pocket |
                                                TerrainOp::Distributary);
                if (!marine)
                    cell.features.operations.remove(TerrainOp::ThinIce);
            }
        }

        // Capture a real site surface around the same fixed rectangle. The
        // site palette supplies material albedo, grass/cover tint and soil
        // where the ground is bare; the worker only interpolates these owned
        // samples and never reads the generator's live World.
        const int step = ClipSampleStep;
        int first = int(std::floor(crop.bounds.x *
                                   double(WorldWrap::RegionSize) / step)) -
                    ClipSurfaceHaloNodes;
        int last = int(std::ceil((double(crop.bounds.x) + crop.bounds.width) *
                                 double(WorldWrap::RegionSize) / step)) +
                   ClipSurfaceHaloNodes;
        int firstZ = int(std::floor(crop.bounds.y *
                                    double(WorldWrap::RegionSize) / step)) -
                     ClipSurfaceHaloNodes;
        int lastZ = int(std::ceil((double(crop.bounds.y) + crop.bounds.height) *
                                  double(WorldWrap::RegionSize) / step)) +
                    ClipSurfaceHaloNodes;
        SurfaceField& field = crop.surface;
        field.x0 = first * step;
        field.z0 = firstZ * step;
        field.step = step;
        field.width = last - first + 1;
        field.height = lastZ - firstZ + 1;
        field.samples.reserve(size_t(field.width) * field.height);
        for (int iz = 0; iz < field.height; ++iz) {
            if (inputs.stopped()) return;
            for (int ix = 0; ix < field.width; ++ix) {
                if ((ix & 7) == 0 && inputs.stopped()) return;
                const int tileX = field.x0 + ix * step;
                const int tileZ = field.z0 + iz * step;
                auto sample = surface.column(tileX, tileZ);
                const int rx =
                    int(std::floor(double(tileX) / WorldWrap::RegionSize));
                const int rz =
                    int(std::floor(double(tileZ) / WorldWrap::RegionSize));
                int cx = rx - crop.cellX;
                int cz = rz - crop.cellZ;
                if (inputs.wrap.enabled())
                    cx = int(WorldWrap::mod(cx, crop.cellWidth));
                else
                    cx = std::clamp(cx, 0, crop.cellWidth - 1);
                cz = std::clamp(cz, 0, crop.cellHeight - 1);
                const bool marine =
                    crop.cells[size_t(cz) * crop.cellWidth + cx].wet();
                if (marine) {
                    if (sample.waterDepth <= 0.f)
                        sample.waterDepth =
                            std::max(1.f, SEA_LEVEL_Y - sample.height);
                } else {
                    sample.waterDepth = 0.f;
                    sample.ice = false;
                    sample.iceSheet = false;
                }
                field.samples.push_back(sample);
            }
        }
    }
}

size_t Clip::byteSize() const {
    return rgba.capacity() + river.capacity() * sizeof(RevealPixel);
}

bool Clip::complete() const {
    return width > 0 && height > 0 && width <= MaxSide && height <= MaxSide &&
           rgba.size() == size_t(width) * height * 4 && !river.empty();
}

bool Clip::advance(int frame) {
    const auto before = revealed;
    while (revealed < river.size() && river[revealed].frame <= frame) {
        const auto& pixel = river[revealed++];
        std::copy(pixel.rgb.begin(), pixel.rgb.end(),
                  rgba.begin() + size_t(pixel.index) * 4);
    }
    return revealed != before;
}

Clip bake(const Inputs& inputs, size_t index) {
    if (inputs.stopped() || index >= inputs.crops.size()) return {};
    const auto& crop = inputs.crops[index];
    preview_raster::Request request;
    request.regionsX = inputs.worldWidth;
    request.regionsZ = inputs.worldHeight;
    request.wrap = inputs.wrap;
    request.sphere = inputs.sphere;
    request.periodicAtlas = !inputs.sphere;
    request.x0 = crop.bounds.x;
    request.z0 = crop.bounds.y;
    request.x1 = request.x0 + crop.bounds.width;
    request.z1 = request.z0 + crop.bounds.height;
    request.pixelWidth = inputs.pixelWidth;
    request.pixelHeight = inputs.pixelHeight;
    request.samplesPerRegion = SiteSamplesPerRegion;
    request.surfaceColorSmoothing = .35f;
    request.featureSeed = inputs.seed;
    request.featureContext = inputs.featureContext;
    request.cancelled = [&] { return inputs.stopped(); };
    // The clip is the site view without the tree and shrub symbols. The
    // surface itself still shows material albedo, bare soil and the grass
    // cover overlay.
    const preview_surface::Source source{
        .column = [&](int x, int z) { return crop.surface.at(x, z); },
        .fineTerrain = {},
        .swatch =
            [assets = inputs.assets](uint16_t material) {
                return assets ? assets->getMaterialAlbedoSwatch(material)
                              : Color{145, 126, 105, 255};
            },
    };
    request.surface = &source;
    request.drawSymbols = false;
    anym::measure::count("river clip terrain rasters");
    auto base = preview_raster::rasterize(request);
    if (base.empty() || inputs.stopped()) return {};
    std::vector<Pixel> stroke(size_t(base.width) * base.height);
    double length = 0.;
    if (!traceStroke(inputs, crop, stroke, length)) return {};
    constexpr Color Bank{33, 54, 63, 255};
    if (length <= 0.) return {};
    Clip clip{
        inputs.generation, base.width, base.height, std::move(base.rgba), {}};
    static_assert(FrameCount <= 256);
    for (size_t i = 0; i < stroke.size(); ++i) {
        if (i % size_t(base.width) == 0 && inputs.stopped()) return {};
        const auto& pixel = stroke[i];
        if (pixel.bank <= 0.f || base.wet[i]) continue;

        RevealPixel reveal{uint32_t(i), {}, 0};
        const int frame =
            int(std::ceil(pixel.distance / length * FrameCount)) - 1;
        reveal.frame = uint8_t(std::clamp(frame, 0, FrameCount - 1));
        const auto channel = [&](size_t offset, int bank, int water) {
            const float dry = clip.rgba[i * 4 + offset];
            const float banked = std::lerp(dry, float(bank), pixel.bank * .48f);
            return uint8_t(
                std::lround(std::lerp(banked, float(water), pixel.water)));
        };
        reveal.rgb = {channel(0, Bank.r, Water.r), channel(1, Bank.g, Water.g),
                      channel(2, Bank.b, Water.b)};
        clip.river.push_back(reveal);
    }
    std::ranges::sort(clip.river, {}, &RevealPixel::frame);
    anym::measure::noteScalar(
        "river clip bake working bytes",
        double(clip.byteSize() + base.wet.capacity() +
               base.families.capacity() + stroke.capacity() * sizeof(Pixel)));
    return inputs.stopped() ? Clip{} : std::move(clip);
}

Baker::~Baker() { stop(); }

void Baker::start(std::shared_ptr<const Inputs> next, Build builder) {
    stop();
    if (!next || next->crops.empty() || next->stopped()) return;
    inputs = std::move(next);
    build = std::move(builder);
    request();
}

void Baker::request() {
    if (pending.valid() || !inputs || inputs->stopped()) return;
    try {
        const bool first = firstBake;
        pending = std::async(
            std::launch::async,
            [source = inputs, builder = build, crop = nextCrop, first] {
                anym::measure::ScopedPhase phase(
                    first ? "River clips/bake first"
                          : "River clips/bake successor");
                if (source->stopped()) return Clip{};
                return builder(*source, crop);
            });
        firstBake = false;
        nextCrop = (nextCrop + 1) % inputs->crops.size();
    } catch (...) {
        stop();
    }
}

std::optional<Clip> Baker::take() {
    if (!pending.valid() || pending.wait_for(0s) != std::future_status::ready)
        return {};
    try {
        auto frames = pending.get();
        if (!inputs->stopped() && frames.generation == inputs->generation &&
            frames.complete())
            return frames;
    } catch (...) {
        // The generation overview still works if a clip allocation fails.
    }
    stop();
    return {};
}

void Baker::stop() {
    if (inputs && inputs->cancel)
        inputs->cancel->store(true, std::memory_order_relaxed);
    // Destroying the last async future joins before inputs and builder go away.
    pending = {};
    inputs.reset();
    build = {};
    nextCrop = 0;
    firstBake = true;
}

void Playback::overviewDrawn(Clock::time_point now) {
    if (!overview) overview = now;
}

bool Playback::next(Clock::time_point now, bool ready) {
    if (!ready) return false;
    if (shownFrame < 0) {
        if (!overview || now - *overview < 5s) return false;
    } else if (shownFrame != FrameCount - 1 || now - shownAt < FrameDuration) {
        return false;
    }
    shownFrame = -1;
    return true;
}

void Playback::presented(Clock::time_point now, int index) {
    if (shownFrame == index) return;
    if (shownFrame < 0) startedAt = now;
    shownFrame = index;
    shownAt = now;
}

int Playback::frame(Clock::time_point now) const {
    if (shownFrame < 0) return 0;
    if (now - shownAt < FrameDuration) return shownFrame;
    const auto elapsed = (now - startedAt) / FrameDuration;
    return int(std::clamp(elapsed, decltype(elapsed)(shownFrame),
                          decltype(elapsed)(FrameCount - 1)));
}
}  // namespace preview_river_clip
