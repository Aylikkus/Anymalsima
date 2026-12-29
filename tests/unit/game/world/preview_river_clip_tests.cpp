#include <algorithm>
#include <chrono>
#include <cmath>
#include <future>
#include <set>
#include <thread>

#include "test.hpp"
#include "test_assets.hpp"
#include "world/generation/features/context.hpp"
#include "world/generation/world_generator.hpp"
#include "world/preview/preview_atlas.hpp"
#include "world/preview/preview_river_clip.hpp"
#include "world/preview/preview_surface.hpp"
#include "world/world.hpp"

namespace {
using namespace preview_river_clip;
using namespace std::chrono_literals;

World terrain() {
    World world;
    world.width = world.height = 32;
    world.generatorVersion = WorldWrap::ZWrapGeneratorVersion;
    world.genSettings = WorldGenSettings::fromSeed(37);
    world.regions.resize(32 * 32);
    for (auto& region : world.regions) {
        region.land = LandType::PLAINS;
        region.land_height_m = SEA_LEVEL_Y + 50;
        region.land_height_sea_m = 50;
        region.height = .6f;
        region.humidity = .45f;
        region.temperature_c = 22.f;
        region.vegetation = VegetationType::GRASS;
    }
    return world;
}

RiverPolyline route(std::initializer_list<Vec2> points, float strength = 2.f) {
    RiverPolyline river;
    for (auto point : points) river.path.emplace_back(point, strength);
    return river;
}

test::Assets& testAssets() {
    static test::Assets assets;
    return assets;
}

Inputs capture(const World& world, std::function<bool(size_t)> sea = {}) {
    Inputs inputs;
    inputs.generation = 19;
    inputs.cancel = std::make_shared<std::atomic<bool>>(false);
    select(inputs, world, 512, 512, sea ? sea : [](size_t) { return false; });
    captureTerrain(inputs, world, testAssets());
    return inputs;
}

size_t pixel(const Crop& crop, const Clip& frames, double x, double z) {
    const int px = int((x - crop.bounds.x) * frames.width / crop.bounds.width);
    const int pz =
        int((z - crop.bounds.y) * frames.height / crop.bounds.height);
    CHECK(px >= 0 && px < frames.width);
    CHECK(pz >= 0 && pz < frames.height);
    return size_t(pz) * frames.width + px;
}

bool blue(const std::vector<uint8_t>& data, size_t p) {
    const auto water = preview_river_clip::Water;
    return std::abs(int(data[4 * p]) - int(water.r)) <= 10 &&
           std::abs(int(data[4 * p + 1]) - int(water.g)) <= 10 &&
           std::abs(int(data[4 * p + 2]) - int(water.b)) <= 10;
}

bool waterPixel(const std::vector<uint8_t>& data, size_t p) {
    const int r = data[4 * p], g = data[4 * p + 1], b = data[4 * p + 2];
    return b > g + 4 && b > r + 20;
}

Point along(const Crop& crop, double fraction) {
    double total = 0.0;
    for (size_t i = 1; i < crop.route.size(); ++i)
        total += std::hypot(crop.route[i].x - crop.route[i - 1].x,
                            crop.route[i].z - crop.route[i - 1].z);
    double wanted = std::clamp(fraction, 0.0, 1.0) * total;
    for (size_t i = 1; i < crop.route.size(); ++i) {
        const auto& a = crop.route[i - 1];
        const auto& b = crop.route[i];
        const double span = std::hypot(b.x - a.x, b.z - a.z);
        if (wanted <= span || i + 1 == crop.route.size()) {
            const double t =
                span > 0.0 ? std::clamp(wanted / span, 0., 1.) : 0.;
            return {std::lerp(a.x, b.x, t), std::lerp(a.z, b.z, t),
                    std::lerp(a.strength, b.strength, float(t)),
                    std::lerp(a.width, b.width, float(t))};
        }
        wanted -= span;
    }
    return crop.route.back();
}

Clip miniature(uint64_t generation, size_t crop) {
    Clip result{generation, 1, 1, {}, {}};
    result.rgba.assign(4, uint8_t(crop));
    result.river.push_back({0, {}, 0});
    return result;
}

std::optional<Clip> ready(Baker& worker) {
    const auto deadline = Clock::now() + 1s;
    while (Clock::now() < deadline) {
        if (auto frames = worker.take()) return frames;
        std::this_thread::yield();
    }
    return {};
}
}  // namespace

TEST(preview_river_clips_sample_distinct_wrapped_prefixes) {
    auto world = terrain();
    CHECK(capture(world).crops.empty());
    world.rivers.push_back(route({{0, 0}, {0, 0}}));
    CHECK(capture(world).crops.empty());
    world.rivers.push_back(
        route({{30, 31}, {31, 0}, {0, 0}, {4, 0}, {12, 0}, {1, 0}}));
    auto inputs = capture(world);
    EQUAL(inputs.crops.size(), size_t(1), "one eligible river");
    const auto& crop = inputs.crops.front();
    EQUAL(crop.route.front().x, 30.5, "headwater x");
    EQUAL(crop.route.front().z, 31.5, "headwater z");
    CHECK(crop.route.size() > 8);
    // The natural centreline must stay inside its fixed crop and leave through
    // the downstream side rather than jumping across the wrapped seam.
    for (const auto& point : crop.route) {
        CHECK(point.x >= crop.bounds.x - 1e-6);
        CHECK(point.x <= crop.bounds.x + crop.bounds.width + 1e-6);
        CHECK(point.z >= crop.bounds.y - 1e-6);
        CHECK(point.z <= crop.bounds.y + crop.bounds.height + 1e-6);
    }
    CHECK(crop.route.back().x > crop.bounds.x + crop.bounds.width - .01);
    CHECK(crop.route.back().z > 32.0);
    CHECK(crop.route.back().z < 33.5);
    CHECK(bake(inputs, 0).complete());

    // A short path keeps its actual endpoint inside the crop.
    auto shortWorld = terrain();
    shortWorld.rivers.push_back(route({{12, 12}, {13, 12}}));
    const auto shortClip = capture(shortWorld);
    EQUAL(shortClip.crops.size(), size_t(1), "short route fits");
    CHECK(std::abs(shortClip.crops.front().route.back().x - 13.5) < .08);
    CHECK(std::abs(shortClip.crops.front().route.back().z - 12.5) < .08);

    for (int i = 0; i < 8; ++i)
        world.rivers.push_back(route({{14.f, float(i)}, {17.f, float(i)}}));
    const auto many = capture(world);
    const auto again = capture(world);
    EQUAL(many.crops.size(), size_t(4), "bounded sample");
    std::set<size_t> ids;
    for (size_t i = 0; i < many.crops.size(); ++i) {
        const auto& path = many.crops[i];
        CHECK(ids.insert(path.river).second);
        EQUAL(path.river, again.crops[i].river, "repeatable sample");
    }
}

TEST(preview_river_clip_uses_distance_keeps_the_dry_base_and_curves) {
    auto world = terrain();
    world.rivers.push_back(route({{12, 12}, {14, 12}, {14, 14}}));
    const auto lake = size_t(13 * 32 + 13);
    constexpr auto sea = size_t(13 * 32 + 12);
    world.regions[lake].land = LandType::WATER;
    world.regions[lake].features = FeatureMask::LAKE;
    world.regions[sea].land = LandType::WATER;
    world.previewWater.assign(world.regions.size(), 0);
    world.previewWater[lake] = world.previewWater[sea] = 1;
    world.regions[12 * 32 + 13].river.flow = RiverFlowDirection::E;
    world.regions[12 * 32 + 13].river.strength = 100.f;
    auto inputs = capture(world, [](size_t p) { return p == sea; });
    EQUAL(inputs.crops.size(), size_t(1), "bent path fits");
    const auto& crop = inputs.crops.front();
    auto frames = bake(inputs, 0);
    CHECK(frames.complete());
    EQUAL(frames.generation, inputs.generation, "run stamp");

    const auto dry = frames.rgba;
    CHECK(frames.byteSize() < dry.size() * 2);
    std::array<size_t, 5> pixels{};
    std::array<int, 5> firstBlue{};
    firstBlue.fill(-1);
    constexpr std::array fractions{.08, .28, .48, .68, .88};
    for (size_t i = 0; i < fractions.size(); ++i) {
        const auto point = along(crop, fractions[i]);
        pixels[i] = pixel(crop, frames, point.x, point.z);
        CHECK(!blue(dry, pixels[i]));
    }
    const size_t outside = pixel(crop, frames, 12.0, 13.8);
    for (int frame = 0; frame < FrameCount; ++frame) {
        frames.advance(frame);
        CHECK(!blue(frames.rgba, outside));
        for (size_t i = 0; i < pixels.size(); ++i) {
            if (firstBlue[i] >= 0) CHECK(blue(frames.rgba, pixels[i]));
            if (firstBlue[i] < 0 && blue(frames.rgba, pixels[i]))
                firstBlue[i] = frame;
        }
    }
    CHECK(!frames.advance(FrameCount - 1));
    for (size_t i = 0; i < pixels.size(); ++i) {
        const int expected = int(std::floor(fractions[i] * FrameCount));
        CHECK(firstBlue[i] >= 0);
        CHECK(std::abs(firstBlue[i] - expected) <= 1);
    }
    // The clip follows a natural cubic around the bend instead of drawing the
    // two straight coarse segments. The curve bows away from the sharp coarse
    // vertex, and the rendered channel follows that bowed centreline.
    std::optional<Point> bend;
    for (const auto& point : crop.route)
        if (point.z >= 13.4 && point.z <= 13.6 && (!bend || point.x > bend->x))
            bend = point;
    CHECK(bend.has_value());
    CHECK(bend->x > 14.56);
    CHECK(blue(frames.rgba, pixel(crop, frames, bend->x, bend->z)));
    CHECK(!blue(frames.rgba, pixel(crop, frames, 14.5, 13.5)));

    // The sea is preserved, while a generated lake is suppressed so the
    // animated river owns the only new water in the dry base.
    CHECK(waterPixel(dry, pixel(crop, frames, 12.5, 13.5)));
    CHECK(!waterPixel(frames.rgba, pixel(crop, frames, 13.5, 13.5)));
    for (int z = 0; z < frames.height; ++z)
        for (int x = 0; x < frames.width; ++x) {
            const size_t p = size_t(z) * frames.width + x;
            const double rx =
                crop.bounds.x + (x + .5) * crop.bounds.width / frames.width;
            const double rz =
                crop.bounds.y + (z + .5) * crop.bounds.height / frames.height;
            bool near = false;
            for (size_t i = 1; i < crop.route.size() && !near; ++i) {
                const auto& a = crop.route[i - 1];
                const auto& b = crop.route[i];
                const double dx = b.x - a.x, dz = b.z - a.z;
                const double span = dx * dx + dz * dz;
                const double t =
                    span > 0
                        ? std::clamp(((rx - a.x) * dx + (rz - a.z) * dz) / span,
                                     0., 1.)
                        : 0.;
                near = std::hypot(rx - a.x - t * dx, rz - a.z - t * dz) < .09;
            }
            if (!near)
                CHECK(std::equal(dry.begin() + p * 4, dry.begin() + p * 4 + 4,
                                 frames.rgba.begin() + p * 4));
        }
}

TEST(preview_river_clip_sphere_keeps_crops_inside_the_atlas) {
    auto world = terrain();
    world.setShape(WorldShape::SphereOctahedral);
    // A route that crosses the right fold still starts in the canonical
    // atlas. The clip must stay inside that bounded square instead of
    // wrapping to the opposite edge.
    world.rivers.push_back(
        route({{12, 8}, {13, 8}, {14, 8}, {15, 8}, {16, 8}}));
    auto inputs = capture(world);
    CHECK(inputs.sphere);
    CHECK(!inputs.wrap.enabled());
    EQUAL(inputs.crops.size(), size_t(1), "sphere route selected");
    const auto& crop = inputs.crops.front();
    CHECK(crop.bounds.x >= 0.0f);
    CHECK(crop.bounds.y >= 0.0f);
    CHECK(crop.bounds.x + crop.bounds.width <= inputs.worldWidth);
    CHECK(crop.bounds.y + crop.bounds.height <= inputs.worldHeight);
    for (const auto& point : crop.route) {
        CHECK(point.x >= crop.bounds.x - 1e-6);
        CHECK(point.x <= crop.bounds.x + crop.bounds.width + 1e-6);
        CHECK(point.z >= crop.bounds.y - 1e-6);
        CHECK(point.z <= crop.bounds.y + crop.bounds.height + 1e-6);
    }
    CHECK(bake(inputs, 0).complete());
}

TEST(preview_river_clip_sphere_publishes_at_the_hydrology_barrier) {
    auto settings = WorldGenSettings::fromSeed(4242);
    settings.width = settings.height = 32;
    settings.setShape(WorldShape::SphereOctahedral);
    PreviewStageSink sink;
    sink.generationId = 43;
    sink.maxCellsX = 64;
    sink.maxCellsY = 64;
    sink.riverClipCancel = std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<const features::Context> clipContext;
    bool sawWaterways = false;
    bool sawBiomesBeforeHydrology = false;
    bool atHydrology = false;
    bool captured = false;
    bool clipComplete = false;
    sink.publish = [&](PreviewStage&& stage) {
        if (stage.kind == PreviewStageKind::Waterways) sawWaterways = true;
        if (stage.kind == PreviewStageKind::Biomes)
            sawBiomesBeforeHydrology = !atHydrology;
        if (stage.kind == PreviewStageKind::Hydrology) atHydrology = true;
    };
    sink.publishRiverClips = [&](Inputs&& inputs) {
        clipContext = inputs.featureContext;
        captured = atHydrology && inputs.generation == 43 && inputs.sphere &&
                   !inputs.wrap.enabled();
        for (const auto& crop : inputs.crops) {
            CHECK(crop.bounds.x >= 0.0f);
            CHECK(crop.bounds.y >= 0.0f);
            CHECK(crop.bounds.x + crop.bounds.width <= inputs.worldWidth);
            CHECK(crop.bounds.y + crop.bounds.height <= inputs.worldHeight);
        }
        clipComplete = !inputs.crops.empty() && bake(inputs, 0).complete();
    };
    test::Assets assets;
    const auto rock = assets.getStorage<Rock>().get(1);
    auto sediment = rock;
    sediment.id = 2;
    sediment.name = "sedimentary";
    sediment.category = RockType::SEDIMENTARY;
    auto volcanic = rock;
    volcanic.id = 3;
    volcanic.name = "volcanic";
    volcanic.category = RockType::IGNEOUS_EXTRUSIVE;
    assets.setData<Rock>({rock, sediment, volcanic});
    WorldGenerator generator;
    const auto world = generator.generate(
        settings, &assets, [] { return false; }, std::move(sink),
        features::compile({}));
    CHECK(clipContext && clipContext == world.featureContext);
    CHECK(world.isSphere());
    CHECK(sawWaterways);
    CHECK(sawBiomesBeforeHydrology);
    CHECK(captured);
    CHECK(clipComplete);
}

TEST(preview_river_clip_playback_waits_for_a_complete_clip_and_the_overview) {
    Playback playback;
    const auto t = Clock::time_point{};
    CHECK(!playback.next(t + 8s, true));
    playback.overviewDrawn(t + 10s);
    playback.overviewDrawn(t + 11s);
    CHECK(!playback.next(t + 14s, true));
    auto incomplete = miniature(19, 0);
    incomplete.rgba.clear();
    CHECK(!incomplete.complete());
    CHECK(!playback.next(t + 16s, incomplete.complete()));
    CHECK(playback.next(t + 17s, true));
    auto shown = t + 17s;
    for (int i = 0; i < FrameCount; ++i) {
        EQUAL(playback.frame(shown), i, "next numbered frame");
        playback.presented(shown, i);
        EQUAL(playback.frame(shown + FrameDuration - 1ms), i,
              "full frame on screen");
        CHECK(!playback.next(shown + FrameDuration - 1ms, true));
        shown += FrameDuration;
    }
    // `shown` is one frame past the last presentation after the loop.
    const auto lastShownAt = shown - FrameDuration;
    CHECK(!playback.next(lastShownAt + 5s, false));
    EQUAL(playback.frame(lastShownAt + 5s), FrameCount - 1, "hold final image");
    CHECK(!playback.next(lastShownAt + FrameDuration - 1ms, true));
    CHECK(playback.next(lastShownAt + FrameDuration, true));
    EQUAL(playback.frame(lastShownAt + FrameDuration), 0,
          "complete successor starts at frame one");

    Playback early;
    early.overviewDrawn(t);
    CHECK(!early.next(t + 4999ms, true));
    CHECK(early.next(t + 5s, true));
    early.presented(t + 5s, 0);
    EQUAL(early.frame(t + 5s + FrameDuration * 4), 4, "catch up after a stall");
    early.presented(t + 5s + FrameDuration * 4, 4);
    EQUAL(early.frame(t + 5s + FrameDuration * 4 + 1ms), 4,
          "cap successive presentations");
}

TEST(preview_river_clip_worker_discards_cancelled_and_incomplete_results) {
    auto world = terrain();
    world.rivers.push_back(route({{12, 12}, {14, 12}, {14, 14}}));
    Inputs interrupted;
    interrupted.generation = 7;
    interrupted.cancel = std::make_shared<std::atomic<bool>>(false);
    int copies = 0;
    select(interrupted, world, MaxSide, MaxSide, [&](size_t) {
        if (++copies == 1) interrupted.cancel->store(true);
        return false;
    });
    CHECK(interrupted.crops.empty());
    CHECK(interrupted.stopped());

    auto old = std::make_shared<Inputs>(capture(world));
    std::promise<void> entered;
    auto running = entered.get_future();
    std::atomic<bool> exited = false;
    Baker worker;
    worker.start(old, [&](const Inputs& source, size_t) {
        entered.set_value();
        while (!source.stopped()) std::this_thread::yield();
        exited = true;
        return miniature(source.generation, 0);
    });
    CHECK(running.wait_for(1s) == std::future_status::ready);
    worker.request();
    CHECK(!worker.take());
    worker.stop();
    CHECK(exited);
    CHECK(!worker.take());

    ++world.genSettings.seed;
    world.rivers.push_back(route({{2, 2}, {3, 3}}));
    auto replacement = std::make_shared<Inputs>(capture(world));
    replacement->generation = 20;
    EQUAL(replacement->crops.size(), size_t(2), "two distinct crops");
    worker.start(replacement, [](const Inputs& source, size_t crop) {
        return miniature(source.generation, crop);
    });
    for (uint8_t i : {0, 1, 0}) {
        const auto frames = ready(worker);
        CHECK(frames.has_value());
        EQUAL(frames->generation, uint64_t(20), "new generation only");
        EQUAL(int(frames->rgba.front()), int(i), "cycle order");
        worker.request();
    }
    worker.stop();
    CHECK(replacement->stopped());
    auto partial = std::make_shared<Inputs>(capture(world));
    worker.start(partial, [](const Inputs& source, size_t crop) {
        auto result = miniature(source.generation, crop);
        result.river.clear();
        return result;
    });
    const auto deadline = Clock::now() + 1s;
    while (!partial->stopped() && Clock::now() < deadline) {
        CHECK(!worker.take());
        std::this_thread::yield();
    }
    CHECK(partial->stopped());
    CHECK(!worker.active());
}

TEST(preview_river_clip_atlas_requires_current_source_and_size) {
    auto image = std::make_shared<preview_raster::Image>();
    image->width = 3;
    image->height = 2;
    image->rgba.resize(24);
    preview_atlas::Result upload;
    upload.width = 3;
    upload.height = 2;
    const uint64_t finalStage = 8;
    const uint64_t fullWorld = 9;
    upload.generation = finalStage;
    upload.image = image;
    CHECK(!upload.matches(fullWorld, 3, 2));
    upload.generation = fullWorld;
    CHECK(!upload.matches(fullWorld, 4, 2));
    upload.image.reset();
    CHECK(!upload.matches(fullWorld, 3, 2));
    upload.image = image;
    CHECK(upload.matches(fullWorld, 3, 2));
}

TEST(preview_river_clip_capture_preserves_generated_world) {
    test::Assets assets;
    const auto rock = assets.getStorage<Rock>().get(1);
    auto sediment = rock;
    sediment.id = 2;
    sediment.name = "sedimentary";
    sediment.category = RockType::SEDIMENTARY;
    auto volcanic = rock;
    volcanic.id = 3;
    volcanic.name = "volcanic";
    volcanic.category = RockType::IGNEOUS_EXTRUSIVE;
    assets.setData<Rock>({rock, sediment, volcanic});
    auto settings = WorldGenSettings::fromSeed(2296655828246361127ULL);
    settings.width = settings.height = 128;
    PreviewStageSink sink;
    sink.generationId = 42;
    sink.maxCellsX = 7;
    sink.maxCellsY = 5;
    sink.riverClipCancel = std::make_shared<std::atomic<bool>>(false);
    bool atHydrology = false;
    bool capturedAtBarrier = false;
    bool clipComplete = false;
    sink.publish = [&](PreviewStage&& stage) {
        atHydrology = stage.kind == PreviewStageKind::Hydrology;
    };
    sink.publishRiverClips = [&](Inputs&& inputs) {
        capturedAtBarrier = atHydrology && inputs.generation == 42;
        clipComplete = !inputs.crops.empty() && bake(inputs, 0).complete();
    };
    WorldGenerator generator;
    const auto observed = generator.generate(
        settings, &assets, [] { return false; }, std::move(sink));
    CHECK(capturedAtBarrier);
    CHECK(clipComplete);
    const auto plain =
        generator.generate(settings, &assets, [] { return false; });
    CHECK(plain.previewWater == observed.previewWater);
    EQUAL(plain.rivers.size(), observed.rivers.size(), "river count");
    for (size_t i = 0; i < plain.rivers.size(); ++i) {
        const auto& a = plain.rivers[i].path;
        const auto& b = observed.rivers[i].path;
        EQUAL(a.size(), b.size(), "river points");
        for (size_t j = 0; j < a.size(); ++j) {
            CHECK(a[j].first == b[j].first);
            EQUAL(a[j].second, b[j].second, "runoff");
        }
    }
    EQUAL(plain.regions.size(), observed.regions.size(), "region count");
    for (size_t i = 0; i < plain.regions.size(); ++i) {
        const auto& a = plain.regions[i];
        const auto& b = observed.regions[i];
        CHECK(a.height == b.height && a.humidity == b.humidity &&
              a.temperature_c == b.temperature_c && a.features == b.features &&
              a.land == b.land && a.land_height_m == b.land_height_m);
    }
}
