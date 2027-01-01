// DEVICE TEST: needs a GPU with Vulkan and a display session (it fails with
// "Authorization required" / no device in headless sandboxes). Not part of
// CTest; agents without a display must not run it (tests/README.md, "Device
// targets").
#include <bx/math.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <thread>
#include <unordered_map>

#include "cavern_scene.hpp"
#include "diffuse_scene.hpp"
#include "game.hpp"
#include "gettext_wrapper.hpp"
#include "lod_capture_renderer.hpp"
#include "lod_scene.hpp"
#include "platform.hpp"
#include "render/frustrum.hpp"
#include "render/render_views.hpp"
#include "renderer.hpp"
#include "resource_manager.hpp"
#include "sky_renderer.hpp"
#include "states/gameplay_state.hpp"
#include "weather_scene.hpp"
#include "world/chunk/location_manager.hpp"
#include "world/climate/world_clock.hpp"
#include "world/editing/terrain_edit_tracker.hpp"
#include "world/flora/flora_renderer.hpp"
#include "world/grounded_probe.hpp"
#include "world/hydrology/generated_hydrology.hpp"
#include "world/lighting/block_light_propagator.hpp"
#include "world/lighting/light_renderer.hpp"
#include "world/lighting/light_volume_manager.hpp"
#include "world/lighting/sunlight_propagator.hpp"
#include "world/lod/terrain_lod_manager.hpp"
#include "world/save/save_catalog.hpp"
#include "world/sky/day_night.hpp"
#include "world/sky/sky_height_map.hpp"
#include "world/trees/tree_renderer.hpp"
#include "world/trees/tree_simulation.hpp"
#include "world/weather/snow_settlement.hpp"
#include "world/weather/weather_renderer.hpp"

namespace {

World weatherDistanceScene(int side = 96) {
    auto world = lodScene(side);
    world.genSettings = WorldGenSettings::fromSeed(2024);
    world.genSettings.width = world.width;
    world.genSettings.height = world.height;
    world.min_temp_c = world.genSettings.min_temp_c;
    world.max_temp_c = world.genSettings.max_temp_c;
    world.generatorVersion = WorldMeta::GeneratorVersion;
    // Keep the playcheck inland so coastline surveys cannot dominate it.
    for (auto& region : world.regions) {
        region.land_height_m = 335 + region.land_height_m / 2;
        region.land_height_sea_m = region.land_height_m - SEA_LEVEL_Y;
        region.height = (region.land_height_m - 256) / 256.f;
    }
    return world;
}

// This comparison runs on distant terrain alone. Expose its surface to the
// near particle query without opening any chunk regions.
class WeatherSmokeTerrain final : public snow::SnowTerrain {
   public:
    WeatherSmokeTerrain(SurfaceSampler& surface, WorldWrap wrap)
        : surface(surface), wrap(wrap) {
        solid.tryAdd({1, 1, {}});
    }

    std::optional<tile_geometry::CellGeometry> cell(TilePos) const override {
        return solid;
    }
    int wrapX(int x) const override { return int(wrap.wrapTile(x)); }
    bool inBounds(int, int z) const override {
        return z >= 0 && z < surface.depth();
    }
    int minY() const override { return 0; }
    int maxY() const override { return WORLD_HEIGHT_Y; }
    int top(int x, int z) const override {
        return std::max(surface.height(x, z), SEA_LEVEL_Y);
    }

   private:
    SurfaceSampler& surface;
    WorldWrap wrap;
    tile_geometry::CellGeometry solid;
};

// Runs the production gameplay update, rendering, and jobs at one camera.
int weatherClock(const std::filesystem::path& directory, bool shore) {
    using Clock = std::chrono::steady_clock;
    SaveSlot slot{directory, {}};
    slot.meta.deserialize(
        FileIO::readJson((directory / "world.json").string()));
    const auto shoreCamera = slot.meta.camera;
    if (shore && !shoreCamera) return 2;
    auto world = save_catalog::readWorldMap(slot);
    Platform platform(1280, 720);
    Renderer renderer(platform);
    renderer.getResources().loadFromJson(
        FileIO::readJson("assets/definitions.json"));
    renderer.getResources().buildMaterialTextureArrays();
    UIContext context(platform.getWindowSize(), &renderer,
                      &renderer.getAudioSystem(), &platform,
                      &renderer.getResources());
    Settings settings;
    if (const char* detail = std::getenv("SMOKE_TERRAIN"))
        settings.setExtra("terrainDetail", std::atoi(detail));
    context.playerSettings = &settings;
    i18n::init("assets/i18n");
    Game game(context);
    auto gameplay = std::make_unique<GameplayState>(
        game, context, std::move(world), std::move(slot));

    InputSystem input;
    RenderTarget target;
    platform.setFpsLimit(0);
    const auto phase = [&](std::string_view name, double speed, int seconds,
                           float startOffset = 0, float endOffset = 0) {
        gameplay->startWeatherClockMeasurement(speed);
        std::vector<double> frames;
        const auto start = Clock::now();
        auto last = start;
        float dt = 0;
        const char* capture = std::getenv("SMOKE_CAPTURE");
        bool captured = false;
        double firstDetailMs = -1;
        size_t queuePeak = 0;
        while (platform.isRunning() &&
               last - start < std::chrono::seconds(seconds)) {
            platform.pollEvents(input);
            if (shore) {
                const auto& view = *shoreCamera;
                const float elapsed =
                    std::chrono::duration<float>(last - start).count();
                const float offset =
                    std::lerp(startOffset, endOffset, elapsed / seconds);
                gameplay->setWeatherBenchmarkCamera(
                    (view.position - Vec3{std::sin(view.yaw) * offset, 0,
                                          std::cos(view.yaw) * offset})
                        .toVec3());
            }
            gameplay->update(game, dt);
            gameplay->render(target, context);
            renderer.beginFrame();
            renderer.draw(target);
            queuePeak =
                std::max(queuePeak, context.threadPool.get_tasks_queued());
            if (shore && name == "shore_approach" && firstDetailMs < 0 &&
                gameplay->weatherBenchmarkDrawsDetail(
                    shoreCamera->position.toVec3())) {
                firstDetailMs =
                    std::chrono::duration<double, std::milli>(last - start)
                        .count();
                if (capture) {
                    const auto path = std::string(capture) + "-shore_handoff";
                    bgfx::requestScreenShot(BGFX_INVALID_HANDLE, path.c_str());
                }
            }
            if (!captured && capture &&
                last - start >= std::chrono::seconds(seconds - 1)) {
                const auto path =
                    std::string(capture) + "-" + std::string(name);
                bgfx::requestScreenShot(BGFX_INVALID_HANDLE, path.c_str());
                captured = true;
            }
            renderer.endFrame();
            renderer.getAudioSystem().update();
            input.clear();
            target.clear();
            const auto now = Clock::now();
            dt = std::chrono::duration<float>(now - last).count();
            frames.push_back(dt * 1000);
            last = now;
        }
        if (frames.empty()) return;
        std::sort(frames.begin(), frames.end());
        const auto snow = gameplay->measuredSnowWork();
        std::cout << name << " speed=" << speed << " frames=" << frames.size()
                  << " p50_ms=" << frames[frames.size() / 2]
                  << " p95_ms=" << frames[(frames.size() - 1) * 95 / 100]
                  << " replay_ms=" << snow.replayMs
                  << " samples=" << snow.weatherSamples
                  << " batches=" << snow.batches
                  << " projection_ms=" << snow.projectionMs
                  << " columns=" << snow.projectedColumns
                  << " water=" << snow.waterMs << " flora=" << snow.floraMs
                  << " tree=" << snow.treeMs << " season=" << snow.seasonMs
                  << " lod=" << snow.lodMs << " chunk=" << snow.chunkMs
                  << " ice_projection=" << snow.iceProjectionMs
                  << " worst_ms=" << frames.back()
                  << " mesh_uploads=" << snow.meshUploads
                  << " peak_queue=" << queuePeak
                  << " first_detail_ms=" << firstDetailMs << std::endl;
    };
    if (shore) {
        phase("shore_lod", 1, 12, 160, 160);
        phase("shore_approach", 1, 8, 160, 0);
        phase("shore_settled", 1, 10);
    } else {
        phase("warmup", 1, 25);
        phase("baseline", 1, 10);
        if (!std::getenv("SMOKE_NO_ACCEL")) phase("accelerated", 7200, 15);

        phase("returned", 1, 15);
        phase("later_at_1x", 1, 15);
    }
    // Screen-shot callbacks are delivered after the requesting frame.
    bgfx::frame();
    bgfx::frame();
    gameplay.reset();
    game.close();
    renderer.clear();
    platform.close();
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string output = argc > 1 ? argv[1] : "build/lod_capture";
    const int maxFrames = argc > 2 ? std::stoi(argv[2]) : 1200;
    const std::string scenario = argc > 3 ? argv[3] : "mountains";
    if (scenario == "weather_clock" || scenario == "weather_shore")
        return weatherClock(output, scenario == "weather_shore");
    if (scenario == "weather_clock_save") {
        auto world = weatherDistanceScene();
        const Vec2u region{12, 9};
        for (auto& cell : world.regions) {
            cell.temperature_c = -20;
            cell.humidity = .8;
        }
        auto slot = save_catalog::create(world, region, output);
        slot.meta.camera = WorldMeta::CameraState{
            Vec3{float((region.x + 1) * 128), 550, float(region.y * 128 + 63)},
            0, -.5f, 0};
        save_catalog::writeMeta(slot);
        std::cout << slot.directory << '\n';
        return 0;
    }
    if (scenario == "weather_frozen_river_save") {
        auto world = riverLodScene(256);
        world.generatorVersion = WorldMeta::GeneratorVersion;
        for (auto& region : world.regions) region.temperature_c = -35;
        world.hydrology = GeneratedHydrology::build(world);
        const auto& reaches = world.hydrology->riverReaches();
        if (reaches.empty()) return 2;
        const auto& river = reaches.front();
        const auto site =
            river.falls.empty() ? river.outlet : river.falls.front().lip;
        const auto water =
            world.hydrology->sampleRiverColumn(site.x, site.y).second;
        if (!water.wet()) return 2;
        const Vec2u region{unsigned(site.x) / WorldWrap::RegionSize,
                           unsigned(site.y) / WorldWrap::RegionSize};
        auto slot = save_catalog::create(world, region, output);
        slot.meta.camera = WorldMeta::CameraState{
            Vec3{site.x + .5f, water.height() + 16.f, site.y + .5f}, 1.5f, -.6f,
            16};
        save_catalog::writeMeta(slot);
        std::cout << slot.directory << '\n';
        return 0;
    }
    if (scenario == "weather_distance_save") {
        const auto world = weatherDistanceScene();
        const auto slot = save_catalog::create(world, {0, 48}, output);
        std::cout << slot.directory << '\n';
        return 0;
    }
    if (scenario == "torus_save") {
        // Same 512x512-region atlas size as the checked sphere saves, for a
        // device draw/frame comparison at one terrain preset.
        auto world = weatherDistanceScene(512);
        auto slot = save_catalog::create(world, {256, 256}, output);
        slot.meta.camera = WorldMeta::CameraState{
            Vec3{200.f * 128.f + 64.f, 530.f, 200.f * 128.f + 64.f}, 0.f, -.2f,
            10.f};
        save_catalog::writeMeta(slot);
        std::cout << slot.directory << '\n';
        return 0;
    }
    bgfx::Init init{};
    init.type = bgfx::RendererType::Vulkan;
    init.resolution.width = 0;
    init.resolution.height = 0;
    if (!bgfx::init(init)) return 2;
    int result = 0;
    const bool weatherSeam = scenario == "weather_seam";
    const bool weatherVillage = scenario == "weather_village";
    const bool weatherWalk = scenario == "weather_walk" || weatherVillage;
    const bool weather = scenario == "weather" || weatherSeam || weatherWalk;
    const bool flight = scenario == "cloud_flight";
    const bool weatherDistance = flight || scenario == "weather_distance";
    const bool rain = !weatherDistance && std::getenv("SMOKE_RAIN");
    const char* drying = rain ? std::getenv("SMOKE_DRY_HOURS") : nullptr;
    const char* soaking = rain ? std::getenv("SMOKE_RAIN_SECONDS") : nullptr;
    int cloudForce = rain ? 3 : 0;
    const bool naturalWeather =
        rain || flight ||
        (weatherDistance && std::getenv("SMOKE_WEATHER_NATURAL"));
    const bool dryComparison = std::getenv("SMOKE_WEATHER_DRY");
    const bool moltenFar =
        scenario == "lava_far" || scenario == "lava_sphere_far";
    const bool moltenSphere =
        scenario == "lava_sphere" || scenario == "lava_sphere_far";
    const bool molten = scenario == "lava" || moltenSphere || moltenFar;
    const bool riverScene = scenario == "river";
    const bool motionPair =
        (molten || riverScene) && std::getenv("SMOKE_LIQUID_PAIR");
    const char* savedScene = std::getenv("SMOKE_SAVE");
    const bool savedWalk = savedScene && (scenario == "saved_walk" ||
                                          scenario == "saved_walk_full");
    const bool meadow = scenario == "meadow";
    const bool walking = scenario == "handover_walk";
    // Edit terrain near the camera, then look back at it from 400 tiles away
    // after its regions unloaded: the pit and structure must remain in LOD.
    const bool structure = scenario == "structure";
    // A patterned wall (many greedy-mesh T-junctions) close to the camera
    // far from the world origin, in front of the sky: any background pixel
    // inside it is a seam gap.
    const bool seams = scenario == "seams";
    // Stand next to the X seam of a wrapping world and look across it, then
    // from the other side back: terrain must continue with no gap.
    const bool wrapZ = scenario == "wrap_z";
    const bool wrapScene = scenario == "wrap" || wrapZ;
    // Day view, then debug lamps at night (block light, far light and
    // glare), then the same lamps from 350 tiles away and high above (far
    // light on distant terrain and glare).
    const bool diffuse = scenario == "diffuse";
    CavernScene cavernScene;
    const bool cavern = scenario == "cavern" || scenario == "cavern_sphere";
    const bool settleLighting = cavern && std::getenv("SMOKE_SETTLE_LIGHTING");
    const bool cliff = scenario == "cliff";
    DiffuseScene diffuseScene;
    const bool lights = scenario == "lights";
    const char* sunShadows = std::getenv("SMOKE_SUN");
    const bool sunPair = sunShadows && std::getenv("SMOKE_SUN_PAIR");
    const bool shapeLighting = scenario == "shape_lighting";
    const bool shapes = scenario == "shapes" || shapeLighting;
    // Natural generator 26 hillside: the ramps and junctions are produced by
    // TerrainSampler rather than placed by the scene (step 7 device check).
    const bool natural = scenario == "natural";
    // Allow forest captures (including handover) to exercise sky shading
    // independently of the lamp and shadow phases of the lights scenario.
    const bool forestLighting = cavern || meadow || cliff || savedScene ||
                                lights || weather ||
                                std::getenv("SMOKE_FOREST");
    const bool occlusion = forestLighting && !std::getenv("SMOKE_NO_OCCLUSION");
    const bool handover = (molten && !moltenFar) || scenario == "handover" ||
                          walking || structure || seams || wrapScene ||
                          lights || diffuse || cliff || cavern || riverScene ||
                          meadow || savedScene || shapes || natural || weather;
    const bool useVolumes = sunShadows || forestLighting || molten ||
                            riverScene || shapes || natural || weather ||
                            diffuse;
    const bool travel = scenario == "travel" || walking;
    {
        ResourceManager assets;
        auto definitions = FileIO::readJson("assets/definitions.json");
        definitions.erase("fonts");
        const auto& textures = definitions.at("textures");
        definitions["textures"] = {{"sky.sun", textures.at("sky.sun")},
                                   {"sky.moon", textures.at("sky.moon")}};
        definitions.erase("sounds");
        definitions.erase("music");
        assets.loadFromJson(definitions);
        assets.buildMaterialTextureArrays();
        // Seams need coordinates as large as a full-size world (~64k tiles).
        // Wrap: 128 regions = 16384 tiles, a whole number of LOD roots.
        auto world = weatherDistance ? weatherDistanceScene()
                     : riverScene    ? riverLodScene(256)
                                     : lodScene(wrapScene ? 128
                                                : seams   ? 480
                                                          : 96);
        constexpr int summit = 48 * 128 + 64;
        if (molten) {
            if (moltenSphere) world.setShape(WorldShape::SphereOctahedral);
            world.generatorVersion = moltenSphere
                                         ? WorldMeta::GeneratorVersion
                                         : WorldMeta::TorusGeneratorVersion;
            // Keep this fixture focused on a single summit.
            for (auto& r : world.regions) r.features = TerrainOp::None;
            auto& anchor = world.regions[48 * world.width + 48];
            anchor.land = LandType::HILLS;
            anchor.addOperation(TerrainOp::Cone);
            world.reservoirs = std::make_shared<Reservoirs>(nullptr);
            world.reservoirs->setTopology(world.topology());
        }
        if (wrapZ) world.generatorVersion = WorldWrap::ZWrapGeneratorVersion;
        std::optional<WorldMeta::CameraState> savedCamera;
        if (savedScene) {
            SaveSlot slot{savedScene, {}};
            slot.meta.deserialize(
                FileIO::readJson((slot.directory / "world.json").string()));
            savedCamera = slot.meta.camera;
            world = std::move(*save_catalog::readWorldMap(slot));
        }
        const GeneratedHydrology::Reach* river = nullptr;
        if (cliff || cavern) {
            world.generatorVersion = WorldMeta::TorusGeneratorVersion;
            for (auto& region : world.regions) {
                region.land_height_m = SEA_LEVEL_Y + 32;
                region.land = LandType::PLAINS;
                region.features = TerrainOp::None;
            }
            world.regions[49 * world.width + 49].addOperation(TerrainOp::Ridge);
        }
        if (cavern) {
            cavernScene.configure(world, scenario == "cavern_sphere");
            world.caverns = std::make_shared<caves::Fields>(world);
        }
        if (natural) world.generatorVersion = WorldMeta::GeneratorVersion;
        if (riverScene) {
            world.hydrology = GeneratedHydrology::build(world);
            if (world.hydrology->riverReaches().empty() ||
                world.hydrology->riverReaches().front().falls.empty())
                return 2;
            river = &world.hydrology->riverReaches().front();
        }
        // SMOKE_FOREST: trees everywhere (docs/handoff/trees.md). Values:
        // taiga (spruces), tropical (palms on plains), mountain (thin
        // pines on the hills), anything else: humid temperate forest
        // (oaks, redwood groves).
        if (const char* forest = std::getenv("SMOKE_FOREST")) {
            const std::string kind = forest;
            for (auto& r : world.regions) {
                r.vegetation = VegetationType::FOREST;
                r.humidity = .75f;
                r.temperature_c = 14;
                if (kind == "taiga") {
                    r.biome = BiomeType::TUNDRA;
                    r.temperature_c = 2;
                    r.humidity = .6f;
                } else if (kind == "tropical") {
                    r.biome = BiomeType::TROPICAL;
                    r.temperature_c = 27;
                    r.humidity = .6f;
                    r.land = LandType::PLAINS;
                } else if (kind == "mountain") {
                    // The scene's own hills and mountains, without forest.
                    r.vegetation = VegetationType::GRASS;
                    r.temperature_c = 6;
                    r.humidity = .4f;
                }
            }
        }
        if (meadow) {
            world.generatorVersion = WorldMeta::GeneratorVersion;
            world.genSettings.seed = 2024;
            for (auto& r : world.regions) {
                r.land_height_m = SEA_LEVEL_Y + 32;
                r.land = LandType::PLAINS;
                r.humidity = .65f;
                r.features = TerrainOp::None;
            }
            if (const char* mode = std::getenv("SMOKE_GRASS")) {
                auto& f = const_cast<Flora&>(
                    assets.getStorage<Flora>().items.front());
                if (std::string_view(mode) == "off")
                    f.placement.ground_cover_forbidden =
                        f.placement.ground_cover_required;
                if (std::string_view(mode) == "short") f.grass->tallWeight = 0;
                if (std::string_view(mode) == "tall") f.grass->tallWeight = 1;
            }
        }
        LodCaptureRenderer renderer;
        LocationGenerator generator;
        ThreadPool pool(4);
        ChunkMesher mesher(assets);
        // SMOKE_FOREST=elder: temperate forest with many elder landmarks
        // (test-only: the shipped density is about one per 200 km²).
        const bool elders = std::getenv("SMOKE_FOREST") &&
                            std::string(std::getenv("SMOKE_FOREST")) == "elder";
        if (elders && assets.hasStorage<Tree>())
            for (auto& tree :
                 const_cast<DataStorage<Tree>&>(assets.getStorage<Tree>())
                     .items)
                if (tree.landmark()) {
                    tree.placement.density_per_100m2 = 0.01f;
                    // SMOKE_ELDER_SPACING: metres between elders (3000:
                    // about one in view, like the shipped density).
                    tree.spacing_m =
                        std::getenv("SMOKE_ELDER_SPACING")
                            ? std::stof(std::getenv("SMOKE_ELDER_SPACING"))
                            : 600.f;
                }
        const auto& blocks = assets.getStorage<Block>();
        // A light-transmitting solid for exposure checks. The shipped block
        // renderer still draws its quartzite texture opaque.
        const auto& clearRoof = blocks.get("blocks.quartzite");
        if (weather) const_cast<Block&>(clearRoof).properties.opacity = 0;
        if (weather) {
            world.genSettings.seed = 2024;
            world.generatorVersion = WorldMeta::GeneratorVersion;
        }
        ChunkManager chunks(generator, pool, &mesher, world, &assets);
        TerrainEdits edits;
        // Sky heightmap (docs/handoff/sky-light.md): seeds sunlight (unless
        // SMOKE_LEGACY_SUN=1, the sweep through every slab up to the column
        // top) and is checked against the voxel sunlight of fully lit chunks
        // at the end of SMOKE_APPROACH.
        SkyHeightMap skyMap(chunks, edits, assets.getStorage<Block>(), pool);
        struct SkyRequests {
            ChunkManager& chunks;
            Signal<const ChunkCoord&>::Connection connection;
            ~SkyRequests() { chunks.becameReady.disconnect(connection); }
        } skyRequests{chunks,
                      chunks.becameReady.connect([&](const ChunkCoord& c) {
                          skyMap.request(c.x, c.z);
                      })};
        SunLightPropagator sunlight(
            chunks, assets.getStorage<Block>(), pool,
            std::getenv("SMOKE_LEGACY_SUN") ? nullptr : &skyMap);
        std::optional<SaveSlot> weatherSave;
        std::unique_ptr<RegionStore> weatherStore;
        if (weather) {
            const Vec2u region{weatherSeam ? 0u : 48u, 48u};
            weatherSave =
                save_catalog::create(world, region, output + "_saves");
            weatherStore =
                std::make_unique<RegionStore>(weatherSave->directory, pool);
        }
        LocationManager locations(chunks, world, weatherStore.get());
        TerrainEditTracker tracker(chunks, edits);
        WorldEditor editor(chunks, &sunlight, assets.getStorage<Block>());
        tracker.watch(editor);
        skyMap.watch(editor);
        struct SkyUnwatch {
            SkyHeightMap& map;
            ~SkyUnwatch() { map.unwatch(); }
        } skyUnwatch{skyMap};
        LightSourceRegistry registry;
        BlockLightPropagator blockLight(chunks, assets.getStorage<Block>(),
                                        pool, &registry);
        blockLight.watch(editor);
        LightVolumeManager volumes(chunks, assets.getStorage<Block>(),
                                   &blockLight, &sunlight);
        // SMOKE_QUALITY=0..2 picks the light (shadow) budget preset.
        const int lightQuality =
            std::clamp(std::getenv("SMOKE_QUALITY")
                           ? std::atoi(std::getenv("SMOKE_QUALITY"))
                           : 0,
                       0, int(std::size(LightShadows::Budgets)) - 1);
        LightRenderer lightRenderer(renderer, lightQuality);
        // Plants, in the lights scenario (the only one binding light
        // volumes, like the game).
        std::optional<GroundedProbe> grassProbe;
        FloraRenderer flora(chunks, assets, world, renderer);
        // SMOKE_TERRAIN=0..2: distant terrain preset (Low by default).
        const int terrainQuality =
            std::clamp(std::getenv("SMOKE_TERRAIN")
                           ? std::atoi(std::getenv("SMOKE_TERRAIN"))
                           : 0,
                       0, TerrainLod::QualityCount - 1);
        auto terrainSettings = TerrainLod::Qualities[terrainQuality];
        flora.setGrassQuality(terrainQuality);
        flora.setGrassEdits(&edits);
        if (meadow) terrainSettings.viewDistance = 768;
        if (molten) terrainSettings.viewDistance = 1024;
        if (weatherDistance && !flight)
            terrainSettings.viewDistance =
                float(terrainSettings.chunkRadius * 256 + 512);
        if (savedWalk && scenario == "saved_walk")
            terrainSettings.gpuBudget /= 2;
        if (const char* radius = std::getenv("SMOKE_RADIUS"))
            terrainSettings.chunkRadius =
                std::clamp(std::atoi(radius), 1, TerrainLod::MaxChunkRadius);
        TreeRenderer trees(chunks, assets, world, renderer, pool,
                           terrainSettings.chunkRadius);
        flora.setBlockLight(&blockLight);
        flora.setSkyLight(skyMap);
        trees.setSkyLight(skyMap);
        trees.setBlockLight(&blockLight);
        double treesMaxMs = 0;
        double floraMaxMs = 0;
        std::vector<TilePos> lamps;
        Camera home{};
        TilePos boxLamp{};
        std::vector<uint8_t> boxBaseline, lastPixels;
        LightSourceRegistry::Id beaconId = 0;
        std::vector<LightSourceRegistry::Id> shadowBudgetLights;
        // As in GameplayState: voxel geometry changes re-render shadows.
        auto chunkChanged = [&](const ChunkCoord& c) {
            const std::array<double, 3> min{c.x * 16.0, c.y * 16.0, c.z * 16.0};
            lightRenderer.shadows().geometryChanged(
                min, {min[0] + 16, min[1] + 16, min[2] + 16},
                world.wrap().tiles);
        };
        chunks.meshUploaded.connect(chunkChanged);
        chunks.removed.connect(chunkChanged);
        // An 8 km omnidirectional entity light in the box, independent of
        // test_light.json.
        auto addBeacon = [&] {
            LightSource beacon;
            beacon.owner = LightSource::Owner::Entity;
            beacon.emission.radius = 8000;
            beacon.position = {boxLamp.x + 0.5, boxLamp.y + 0.5,
                               boxLamp.z + 0.5};
            beaconId = registry.add(beacon);
            // Inside an opaque block, like a lamp: its own cube must not
            // shadow it.
            editor.setBlock(boxLamp, 1);
        };
        // Smoke view order: shadow passes, sky, world, glow (view 1), then
        // the readback blit (view 3); see the capture below.
        auto applyOrder = [](uint16_t shadowViews, bool aboveRain = false) {
            bgfx::ViewId order[RenderViews::ShadowBase + 16];
            uint16_t n = 0;
            for (uint16_t i = 0; i < shadowViews; ++i)
                order[n++] = bgfx::ViewId(RenderViews::ShadowBase + i);
            order[n++] = RenderViews::Sky;
            order[n++] = RenderViews::World;
            order[n++] = RenderViews::Liquid;
            if (!aboveRain) order[n++] = RenderViews::Clouds;
            order[n++] = RenderViews::DistantWeather;
            order[n++] = RenderViews::Weather;
            if (aboveRain) order[n++] = RenderViews::Clouds;
            order[n++] = 1;
            order[n++] = 3;
            for (bgfx::ViewId id = 6; id < RenderViews::ShadowBase; ++id)
                if (id != RenderViews::Clouds && id != RenderViews::Liquid)
                    order[n++] = id;
            bgfx::setViewOrder(0, n, order);
        };
        const auto color = bgfx::createTexture2D(
            1280, 720, false, 1, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_RT);
        const auto depth = bgfx::createTexture2D(
            1280, 720, false, 1, bgfx::TextureFormat::D32F, BGFX_TEXTURE_RT);
        const bgfx::TextureHandle attachments[] = {color, depth};
        const auto framebuffer = bgfx::createFrameBuffer(2, attachments, true);
        static const PosVertex skyVertices[] = {
            {0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}};
        static const uint16_t skyIndices[] = {0, 1, 2, 0, 2, 3};
        auto sky = renderer.createStaticMesh(skyVertices, 4, skyIndices, 6);
        SkyRenderer skyRenderer(assets);
        SkyState skyState;
        ImageFrameUniforms imageFrames;
        SurfaceSunUniforms surfaceSuns;
        const auto readback = bgfx::createTexture2D(
            1280, 720, false, 1, bgfx::TextureFormat::RGBA8,
            BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK);
        // View 1: additive glow after the world (RenderViews::Glow in the
        // game). Captures blit in a frame of their own (view 3).
        applyOrder(0);
        for (bgfx::ViewId view :
             {RenderViews::World, RenderViews::Liquid, bgfx::ViewId(1),
              RenderViews::Sky, RenderViews::Clouds,
              RenderViews::DistantWeather, RenderViews::Weather}) {
            bgfx::setViewFrameBuffer(view, framebuffer);
            bgfx::setViewRect(view, 0, 0, 1280, 720);
        }
        // Seams: no sky; a magenta background makes every gap pixel obvious.
        const bool magenta = seams || wrapScene;
        bgfx::setViewClear(2, BGFX_CLEAR_COLOR,
                           magenta ? 0xff00ffff : 0xaec4d6ff);
        bgfx::setViewClear(0, BGFX_CLEAR_DEPTH, uint32_t(0), 1.f);
        Camera camera{{6144, 420, 6144}, 1.1f, -.18f, 40};
        if (argc > 3) {
            const std::string scene = argv[3];
            if (scene == "coast") camera = {{5400, 410, 5800}, -1.2f, -.2f, 40};
            if (scene == "elevated")
                camera = {{6144, 700, 6144}, .7f, -.55f, 40};
        }
        SurfaceSampler surface(world, assets);
        if (meadow) {
            skyState = skyAtTime(0, world.genSettings.seed, world.shape);
            skyState.localSun = skyAtTime(.5).sun;
            lightRenderer.setSky(skyState);
            int x = 6144, z = 6144;
            for (; x < 6656; ++x)
                if (surface.cover(x, z).density > 210) break;
            if (x == 6656) {
                std::cerr << "No dense meadow found\n";
                return 1;
            }
            camera = {
                {double(x) + .5, surface.height(x, z) + 2.6, double(z) + .5},
                0,
                -.22f,
                0};
            camera.sky = skyState;
            std::cout << "GPU " << bgfx::getCaps()->vendorId << " "
                      << bgfx::getCaps()->deviceId << "\n";
            std::cout << "meadow x=" << x << " z=" << z << '\n';
            if (std::getenv("SMOKE_CUT"))
                for (int dx = -3; dx <= 3; dx++)
                    for (int dz = -24; dz <= 24; dz++) {
                        auto c = surface.column(x + dx, z + dz);
                        if (!c.soil.coverDensity || !c.soil.count) continue;
                        edits.setGrass(
                            {x + dx, c.surfaceY, z + dz},
                            grass::Event{grass::State::Cut, 1,
                                         c.soil.layers[0].block_id,
                                         c.soil.cover, c.soil.coverDensity, 0});
                    }
        }
        constexpr double distanceDate = 1. / 3.;
        const weather_presentation::Fixture distanceFixture{0, 48};
        std::unique_ptr<WeatherRenderer> distantWeather;
        // Compare the same cloud deck through two equivalent sphere charts
        // without changing terrain streaming or advancing weather time.
        const char* cloudView = std::getenv("SMOKE_CLOUDS");
        std::unique_ptr<WeatherRenderer> cloudDeck;
        if (savedScene && world.isSphere() && cloudView)
            cloudDeck = std::make_unique<WeatherRenderer>(renderer);
        WeatherSmokeTerrain distantTerrain(surface, world.wrap());
        snow::SnowSettlement distantSnow(distantTerrain);
        const auto placeWeatherCamera = [&](float x, float above) {
            constexpr int z = 48 * 128 + 98;
            const int at = int(world.wrap().wrapTile(int(std::floor(x))));
            camera = {{float(world.wrap().wrapX(x)),
                       float(distantTerrain.top(at, z)) + above, float(z)},
                      -.76f,
                      .14f,
                      0};
        };
        if (weatherDistance || rain)
            distantWeather = std::make_unique<WeatherRenderer>(renderer);
        if (weatherDistance) {
            placeWeatherCamera(44, 104);
            skyState =
                skyAtTime(distanceDate, world.genSettings.seed, world.shape);
            if (naturalWeather) {
                constexpr int x = 9800, z = 10600;
                camera = {{x, float(distantTerrain.top(x, z)) + 82.f, z},
                          bx::kPiHalf,
                          .02f,
                          0};
            }
        }
        if (flight) {
            // Absolute eye pose for looking through the bank from either side.
            camera = {{9800, 2048, 10600}, 0.f, -.65f, 0.f};
            if (const char* pose = std::getenv("SMOKE_FLIGHT"))
                std::sscanf(pose, "%lf %lf %lf %f %f %d", &camera.position.x,
                            &camera.position.y, &camera.position.z, &camera.yaw,
                            &camera.pitch, &cloudForce);
            cloudForce = std::clamp(cloudForce, 0, 4);
            applyOrder(0, camera.eyeD().y >= weather_presentation::CloudBase);
        }
        // The shape scene straddles the X face of a voxel chunk.
        constexpr int ShapeX = 6144, ShapeZ = 6148;
        int shapeY = 0;
        bool shapesPlaced = false;
        size_t naturalShapeCells = 0, naturalCorners = 0, naturalDiagonals = 0;
        int naturalCornerX = 0, naturalCornerZ = 0;
        constexpr float ShapeBeaconRadius = 32;
        const auto wallPos = [&] {
            return TilePos{ShapeX, shapeY, ShapeZ + 2};
        };
        if (seams) {
            // Dry land as far from the origin as the scene allows.
            int x = surface.width() - 1500;
            while (x > 0 && surface.height(x, 6144) < SEA_LEVEL_Y + 8) x -= 32;
            camera = {{float(x), float(surface.height(x, 6144) + 20), 6144},
                      0,
                      -.1f,
                      10};
        }
        const auto aboveWater = [&](Camera& view) {
            const auto eye = view.eye();
            const int x = int(std::floor(eye.x)), z = int(std::floor(eye.z));
            const float clearance = std::max(surface.height(x, z) + 1,
                                             surface.waterAt(x, z).surfaceY) +
                                    12;
            view.position.y += std::max(0.f, clearance - eye.y);
        };
        if (river) {
            camera = {
                {float(river->outlet.x - 24),
                 float(WaterSurface::SeaBoundary + 24), river->outlet.y + .5f},
                bx::kPiHalf,
                -.36f,
                80};
            aboveWater(camera);
        }
        if (wrapScene)
            camera = {
                {float(surface.width() - 24), 0, 6144}, bx::kPiHalf, -.3f, 40};
        if (wrapZ)
            camera = {{6144, 0, double(surface.depth() - 24)}, 0, -.3f, 40};
        if (!meadow)
            camera.position.y =
                std::max(camera.position.y,
                         double(surface.height(int(camera.position.x),
                                               int(camera.position.z)) +
                                20));
        if (molten) {
            const auto pool = surface.moltenAt(summit, summit);
            if (!pool.top) return 1;
            camera = {{summit, pool.top, summit},
                      .32f,
                      -1.34f,
                      moltenFar ? 150.f : 32.f};
            std::cout << "lava_y=" << pool.top << " sphere=" << moltenSphere
                      << " far=" << moltenFar << '\n';
        }
        if (savedCamera)
            camera = {savedCamera->position, savedCamera->yaw,
                      savedCamera->pitch, savedCamera->distance};
        if (diffuse) {
            shapeY = SEA_LEVEL_Y;
            for (int x = -16; x <= 16; ++x)
                for (int z = -16; z <= 16; ++z)
                    shapeY = std::max(shapeY,
                                      surface.height(ShapeX + x, ShapeZ + z));
            shapeY += 4;
            camera = {{ShapeX + .5f, shapeY + 2.7f, ShapeZ + .5f}, 0, -.31f, 0};
        }
        if (shapes) {
            for (int dz = -2; dz <= 2; ++dz)
                for (int dx = -4; dx <= 3; ++dx)
                    shapeY = std::max(shapeY,
                                      surface.height(ShapeX + dx, ShapeZ + dz));
            shapeY += 3;
            camera = {{ShapeX, float(shapeY) + .5f, ShapeZ}, -.24f, -.49f, 10};
            if (shapeLighting)
                camera = {{ShapeX - .5f, shapeY + .65f, ShapeZ + .9f},
                          .28f,
                          -1.05f,
                          7};
        }
        std::optional<WeatherScene> comparison;
        if (weather) {
            const int x = weatherSeam ? 0 : ShapeX;
            int y = SEA_LEVEL_Y;
            for (int dx = -6; dx <= 5; ++dx)
                for (int dz = -5; dz <= 5; ++dz)
                    y = std::max(y, surface.height(x + dx, ShapeZ + dz));
            if (weatherVillage)
                for (int dx = 8; dx <= 22; ++dx)
                    for (int dz = -15; dz <= -1; ++dz)
                        y = std::max(y, surface.height(x + dx, ShapeZ + dz));
            // Leave sufficient vertical margin within the requested slabs.
            y += 3;
            comparison.emplace(
                x, y, ShapeZ, blocks.get("blocks.slate").id, clearRoof.id,
                blocks.get("blocks.loam_topsoil").id, weatherVillage);
            camera = {{float(x), y + 1.f, ShapeZ + .5f}, -.18f, -.75f, 18.f};
            skyState = skyAtTime(weatherSave->meta.worldDays,
                                 world.genSettings.seed, world.shape);
            lightRenderer.setSky(skyState);
            weatherSave->meta.camera =
                WorldMeta::CameraState{camera.position.toVec3(), camera.yaw,
                                       camera.pitch, camera.distance};
            save_catalog::writeMeta(*weatherSave);
            std::cout << "weather_site=" << x << ',' << y << ',' << ShapeZ
                      << " camera=" << x << ',' << y + 1 << ',' << ShapeZ + .5
                      << ',' << camera.yaw << ',' << camera.pitch << ','
                      << camera.distance << " seed=" << world.genSettings.seed
                      << " world_days=" << weatherSave->meta.worldDays
                      << " terrain=" << terrainQuality
                      << " chunk_radius=" << terrainSettings.chunkRadius
                      << " renderer="
                      << bgfx::getRendererName(bgfx::getRendererType()) << '\n';
        }
        if (natural) {
            // Find the densest natural ramp and junction cluster in a dry
            // hillside region of tests/support/lod_scene.hpp (seed
            // 1234/5678), rather than hard-coding coordinates. Region 45,45
            // is HILLS well above sea level with no cliff feature.
            constexpr int Region = 45, Size = 128, Window = 24;
            const int x0 = Region * TerrainTuning::RegionX;
            const int z0 = Region * TerrainTuning::RegionZ;
            std::vector<int> score(size_t(Size) * Size);
            std::vector<int> ground(size_t(Size) * Size);
            for (int z = 0; z < Size; ++z)
                for (int x = 0; x < Size; ++x) {
                    ground[size_t(z) * Size + x] =
                        surface.height(x0 + x, z0 + z);
                    const auto shape = surface.groundShape(x0 + x, z0 + z);
                    if (!shape.code()) continue;
                    ++naturalShapeCells;
                    if (shape.profile() == TileShapeProfile::OuterCorner ||
                        shape.profile() == TileShapeProfile::InnerCorner) {
                        ++naturalCorners;
                        if (naturalCorners == 1) {
                            naturalCornerX = x0 + x;
                            naturalCornerZ = z0 + z;
                        }
                    } else if (shape.profile() ==
                               TileShapeProfile::DiagonalRamp) {
                        ++naturalDiagonals;
                    }
                    score[size_t(z) * Size + x] =
                        shape.profile() == TileShapeProfile::Ramp
                            ? 1
                            : (shape.profile() ==
                                           TileShapeProfile::OuterCorner ||
                                       shape.profile() ==
                                           TileShapeProfile::InnerCorner ||
                                       shape.profile() ==
                                           TileShapeProfile::DiagonalRamp
                                   ? 6
                                   : 0);
                }
            int best = -1, bx = 0, bz = 0;
            for (int z = 0; z + Window <= Size; ++z)
                for (int x = 0; x + Window <= Size; ++x) {
                    int sum = 0, peak = 0;
                    for (int dz = 0; dz < Window; ++dz)
                        for (int dx = 0; dx < Window; ++dx) {
                            sum += score[size_t(z + dz) * Size + x + dx];
                            peak = std::max(
                                peak, ground[size_t(z + dz) * Size + x + dx]);
                        }
                    // Prefer dry, high ground: the target must be above sea
                    // level so the camera does not start under water.
                    const int centre =
                        ground[size_t(z + Window / 2) * Size + x + Window / 2];
                    if (centre <= SEA_LEVEL_Y + 8 || peak <= SEA_LEVEL_Y + 10)
                        continue;
                    sum += (peak - SEA_LEVEL_Y) / 4;
                    if (sum > best) best = sum, bx = x, bz = z;
                }
            if (best < 0) bx = bz = Size / 2 - Window / 2;
            const int NaturalX = x0 + bx + Window / 2;
            const int NaturalZ = z0 + bz + Window / 2;
            int peak = 0;
            for (int dz = 0; dz < Window; ++dz)
                for (int dx = 0; dx < Window; ++dx)
                    peak = std::max(peak,
                                    ground[size_t(bz + dz) * Size + bx + dx]);
            const int centre =
                ground[size_t(bz + Window / 2) * Size + bx + Window / 2];
            camera = {{float(NaturalX), float(peak) + 2.f, float(NaturalZ)},
                      0.f,
                      -.45f,
                      20.f};
            std::cout << "natural_shape_cells=" << naturalShapeCells
                      << " corners=" << naturalCorners
                      << " diagonals=" << naturalDiagonals
                      << " best_window=" << NaturalX << ' ' << NaturalZ
                      << " centre=" << centre << " peak=" << peak
                      << " score=" << best << " first_corner=" << naturalCornerX
                      << ' ' << naturalCornerZ << '\n';
        }
        // Look west at an open lip with grass on the lower ground.
        TilePos lip{};
        if (cliff || cavern) {
            for (int z = 48 * 128; z < 51 * 128; z += 4)
                for (int x = 51 * 128 - 1; x >= 48 * 128; --x) {
                    if (!surface.hasCliffRoof(x, z)) continue;
                    const auto c = surface.column(x, z);
                    CoverTexel cover;
                    surface.materialAt(x, c.floorY, z, &cover);
                    if (cover.layer && c.roofUnderY - c.floorY > 18 &&
                        x > lip.x && surface.height(x + 8, z) < c.floorY + 5)
                        lip = {x, c.floorY, z};
                    break;
                }
            if (!lip.x) return 1;
            std::cout << "cliff_lip=" << lip.x << ' ' << lip.y << ' ' << lip.z
                      << '\n';
            camera = {{lip.x + 144., lip.y + 42., lip.z + .5},
                      -bx::kPiHalf,
                      -.27f,
                      0};
        }
        if (cavern) {
            cavernScene.build(output, surface, lip, world,
                              terrainSettings.chunkRadius);
            if (!cavernScene.log) return 1;
            skyState = skyAtTime(cavernScene.time, world.genSettings.seed,
                                 world.shape);
            lightRenderer.setSky(skyState);
        }
        // SMOKE_CAMERA="x z yaw pitch distance above": look at (x, z) from
        // `above` tiles over its surface (close-ups of plants and cover).
        if (const char* override = std::getenv("SMOKE_CAMERA")) {
            float x = 0, z = 0, above = 2;
            std::sscanf(override, "%f %f %f %f %f %f", &x, &z, &camera.yaw,
                        &camera.pitch, &camera.distance, &above);
            camera.position = {
                x, float(surface.height(int(x), int(z))) + 1 + above, z};
        }
        // Illuminate the saved sphere site at local noon on either side
        // of a seam, independent of the default sun's global orientation.
        if (savedScene && world.isSphere() && std::getenv("SMOKE_OVERHEAD")) {
            const auto sun = world.topology().directionAt(camera.position.x,
                                                          camera.position.z);
            skyState.sun = {float(sun.x), float(sun.y), float(sun.z), 1.f};
            skyState.localSun = {0.f, 1.f, 0.f, 1.f};
            camera.sky = skyState;
            lightRenderer.setSky(skyState);
        }
        // Elders: look at the landmark nearest the default view.
        if (elders && !std::getenv("SMOKE_CAMERA") &&
            !chunks.treeLandmarks().empty()) {
            const auto& sites = chunks.treeLandmarks();
            const auto nearest = std::min_element(
                sites.begin(), sites.end(), [](const auto& a, const auto& b) {
                    return std::hypot(a.x - 6144.0, a.z - 6144.0) <
                           std::hypot(b.x - 6144.0, b.z - 6144.0);
                });
            const float x = float(nearest->x), z = float(nearest->z);
            camera = {{x, float(surface.height(int(x), int(z))) + 12, z},
                      bx::kPiHalf,
                      -.1f,
                      95};
            std::cout << "elder at " << nearest->x << ' ' << nearest->z << '\n';
        }
        // SMOKE_APPROACH="start speed stop" (elders, needs a GPU and
        // display like the whole harness): wait until the view at `start`
        // metres west of the elder has settled, then walk toward the trunk
        // at `speed` metres per frame until `stop` metres from it, timing
        // every frame's sections and counting structure slabs that draw
        // nothing (holes) near the eye.
        struct Approach {
            float start = 0, speed = 0, stop = 0;
            double targetX = 0, targetZ = 0;
            int state = 0;  // 0 settling, 1 walking, 2 arrived
            int frames = 0, gapFrames = 0, gapFrames128 = 0;
            size_t maxGaps = 0, maxGaps128 = 0;
            // Loaded columns near the eye showing black ground.
            size_t maxBlack = 0;
            int blackFrames = 0;
            // Ground chunks near the eye: frame first seen ready, and
            // frames until full light (isComplete, not estimated).
            std::unordered_map<ChunkCoord, int> seenAt, litAfter;
            // Frames until full light was first shown (not estimated; with
            // the old sweep the direct lower bound already counts).
            std::unordered_map<ChunkCoord, int> shownAfter;
            std::vector<std::array<double, 6>> times;  // per section
        } approach;
        const bool approaching =
            elders && std::getenv("SMOKE_APPROACH") &&
            !chunks.treeLandmarks().empty() &&
            std::sscanf(std::getenv("SMOKE_APPROACH"), "%f %f %f",
                        &approach.start, &approach.speed, &approach.stop) == 3;
        if (approaching) {
            approach.targetX = camera.position.x;
            approach.targetZ = camera.position.z;
            const float x = float(approach.targetX - approach.start);
            const float z = float(approach.targetZ);
            camera = {{x, float(surface.height(int(x), int(z))) + 3, z},
                      bx::kPiHalf,
                      -.05f,
                      12};
        }
        // SMOKE_LIMB_CUT=1 (elders): stand on the ground under the thickest
        // sideways limb of the elder in view, saw it through near the trunk
        // once the view settled, and log the sunlight under it until it is
        // full sky (the air it shaded must light up).
        struct LimbCut {
            // 0 find, 4 walk under the limb first, 1 settle on the limb,
            // 2 cut, 3 walk under it again
            int state = 0;
            std::vector<TilePos> samples;
            TreeVec cut{};
            TreeAnchor anchor{};
            int dim = 0, reach = 0, frame = 0, quiet = 0;
            size_t visit = 2;  // states 3, 4: the sample walked to
            Vec3d saved{};
        } limbCut;
        const bool cutting = elders && std::getenv("SMOKE_LIMB_CUT");
        std::unique_ptr<TreeSimulation> treeSim;
        if (cutting) treeSim = std::make_unique<TreeSimulation>(chunks, editor);
        if (handover)
            locations.loadRegion({unsigned(camera.position.x) / 128,
                                  unsigned(camera.position.z) / 128},
                                 1);
        ShaderProperty blockTexture, blockEye;
        blockTexture.initTexture("u_texture_array", 0,
                                 assets.getMaterialAlbedoArray());
        blockEye.initVec4("u_world_eye", {0, 0, 0, 4096});
        const std::string blockShader = "block";
        const auto begin = std::chrono::steady_clock::now();
        {
            // Forests track edits like the game: landmark wood is drawn as
            // structure voxels at distance.
            TerrainLodManager lod(
                world, assets, pool, terrainSettings,
                cavern || meadow || structure || std::getenv("SMOKE_FOREST")
                    ? &edits
                    : nullptr);
            trees.setVoxelLandmarks(lod.drawsStructureVoxels());
            // As the handover pass below draws chunks.
            const auto chunkDrawn = [&](const ChunkCoord& c) {
                return lod.drawsChunk(c) && chunks.hasUploadedMesh(c);
            };
            flora.setChunkDrawn(chunkDrawn);
            trees.setChunkDrawn(chunkDrawn);
            if (useVolumes || weatherDistance || rain) {
                std::vector<ShaderProperty*> patchLights, blockLights;
                lightRenderer.appendUniforms(patchLights,
                                             LightRenderer::Program::Lod);
                lightRenderer.appendUniforms(blockLights,
                                             LightRenderer::Program::Block);
                lod.setExtraUniforms(std::move(patchLights),
                                     std::move(blockLights));
            }
            constexpr int WeatherSamples = 60;
            constexpr int WeatherWalkFrames = 500;
            int weatherStart = -1;
            std::vector<double> weatherFrames;
            size_t workerQueuePeak = 0;
            bool weatherPlaced = false, weatherMeasured = false;
            const auto* weatherAdapter = weather ? bgfx::getCaps() : nullptr;
            if (weatherAdapter)
                std::cout << "weather_adapter_vendor="
                          << weatherAdapter->vendorId
                          << " device=" << weatherAdapter->deviceId << '\n';
            const auto reportWeather = [&](const char* name) {
                locations.saveAll(false);
                weatherStore->flush();
                save_catalog::writeTerrainEdits(*weatherSave,
                                                *edits.snapshot());
                save_catalog::writeStructures(*weatherSave,
                                              *chunks.treeOverrides(),
                                              chunks.structureOverrides());
                uintmax_t bytes = 0;
                for (const auto& file :
                     std::filesystem::recursive_directory_iterator(
                         weatherSave->directory))
                    if (file.is_regular_file()) bytes += file.file_size();
                std::sort(weatherFrames.begin(), weatherFrames.end());
                const auto quantile = [&](size_t percent) {
                    return weatherFrames.at(
                        (weatherFrames.size() * percent - 1) / 100);
                };
                std::cout << "weather_phase=" << name
                          << " frames=" << weatherFrames.size()
                          << " frame_p50_ms=" << quantile(50)
                          << " frame_p95_ms=" << quantile(95)
                          << " worker_queue_sampled_peak=" << workerQueuePeak
                          << " save_bytes=" << bytes
                          << " save=" << weatherSave->directory << '\n';
                if (weatherStore->failedWrites() ||
                    !comparison->verifySave(*weatherSave, world.wrap()))
                    result = 1;
                weatherFrames.clear();
                workerQueuePeak = 0;
            };
            size_t maxResident = 0, maxUpload = 0;
            double maxFrame = 0;
            int frame = 0, settled = 0, phase = 0;
            const bool streamGrass =
                meadow && std::getenv("SMOKE_GRASS_STREAM");
            size_t steadyGrass = 0;
            int walkFrames = 0;
            const auto meadowStart = camera.position;
            int riverFlight = 0;
            size_t peakBacklog = 0;
            bool firstPatch = false;
            int idleBacklogFrames = 0, longestIdleBacklog = 0;
            constexpr int WalkEnd = 640;
            int finishedSpacing = 0;
            const auto perfStart = std::chrono::steady_clock::now();
            std::vector<double> cpuFrames, gpuFrames, lodFrames;
            // Last 120 fully submitted frames for the perf report.
            std::deque<double> recentFrameMs, recentGpuMs;
            std::vector<double> distanceFrames, distanceWeatherMs;
            unsigned weatherRebuilds = 0, weatherDraws = 0;
            unsigned peakRegions = 0, peakParticles = 0;
            const auto pctl = [](std::vector<double> values, double q) {
                if (values.empty()) return 0.0;
                std::sort(values.begin(), values.end());
                return values[size_t(q * (values.size() - 1))];
            };
            size_t preservedChecks = 0, detailRegressions = 0, seamPixels = 0;
            bool capturedTransition = false;
            std::set<std::pair<int, int>> previousVisible;
            if (scenario == "cancel") {
                lod.update(camera, {1280, 720});
                std::cout << "cancel_pending_jobs=" << lod.jobCount() << '\n';
            }
            std::vector<double> profileFrames;
            double mapUploadMs = 0;
            size_t peakDiffuseBytes = 0;
            for (; frame < maxFrames && scenario != "cancel"; ++frame) {
                const auto frameStart = std::chrono::steady_clock::now();
                using SmokeClock = std::chrono::steady_clock;
                const auto since = [](SmokeClock::time_point t) {
                    return std::chrono::duration<double, std::milli>(
                               SmokeClock::now() - t)
                        .count();
                };
                // chunks, lod update, lod render+upload, trees, frame, flush
                std::array<double, 6> sections{};
                double requestMs = 0, chunkUpdateMs = 0, skyMapMs = 0,
                       sunUpdateMs = 0, blockUpdateMs = 0, uploadMs = 0,
                       volumesMs = 0;
                auto mark = SmokeClock::now();
                const bool moving = cavern && cavernScene.move(camera, phase);
                if (cavern) {
                    camera.viewDistance = terrainSettings.viewDistance;
                    camera.sky = skyState;
                    cavernScene.localSun(world, camera);
                    lightRenderer.setNightVision(
                        cavernScene.route.at(phase).vision ? 1.f : 0.f);
                    skyState = camera.sky;
                    lightRenderer.setSky(skyState);
                }
                if (streamGrass && phase == 1 && walkFrames < 320) {
                    ++walkFrames;
                    camera.position.z =
                        meadowStart.z +
                        .2 * std::min(walkFrames, 320 - walkFrames);
                    camera.position.y = surface.height(int(camera.position.x),
                                                       int(camera.position.z)) +
                                        2.6;
                    settled = 0;
                }
                if (weatherDistance && phase == 1)
                    placeWeatherCamera(44.f - distanceFrames.size(),
                                       104.f - 1.43f * distanceFrames.size());
                if (approaching && approach.state == 1) {
                    const double dx = approach.targetX - camera.position.x;
                    const double dz = approach.targetZ - camera.position.z;
                    const double d = std::hypot(dx, dz);
                    if (d <= approach.stop) {
                        approach.state = 2;
                    } else {
                        const double step =
                            std::min<double>(approach.speed, d - approach.stop);
                        camera.position.x += float(dx / d * step);
                        camera.position.z += float(dz / d * step);
                        camera.position.y =
                            float(surface.height(int(camera.position.x),
                                                 int(camera.position.z)) +
                                  3);
                    }
                }
                if (riverFlight > 0) {
                    const float t = float(61 - riverFlight--) / 60;
                    camera.position.x = float(world.wrap().wrapX(
                        std::lerp(river->outlet.x - 24.f,
                                  world.wrap().tiles + 24.5f, t)));
                    const int x = int(camera.position.x), z = river->outlet.y;
                    camera.position.y =
                        std::max(surface.height(x, z) + 1,
                                 surface.waterAt(x, z).surfaceY) +
                        18;
                    const float u = std::clamp((t - .8f) * 5, 0.f, 1.f);
                    camera.yaw = std::lerp(bx::kPiHalf, -bx::kPiHalf, u);
                    aboveWater(camera);
                }
                if (savedWalk && frame >= 140 && frame < WalkEnd) {
                    camera.position.x =
                        float(world.wrap().wrapX(camera.position.x - 2.f));
                    camera.position.z =
                        std::clamp(camera.position.z + 1.5, 32.0,
                                   double(surface.depth() - 32));
                    camera.position.y =
                        float(surface.height(int(camera.position.x),
                                             int(camera.position.z)) +
                              24);
                }
                if (weatherWalk && phase == 1) {
                    camera.position.x =
                        float(world.wrap().wrapX(camera.position.x - 2.f));
                    camera.position.z += 1.5f;
                    camera.position.y =
                        float(surface.height(int(camera.position.x),
                                             int(camera.position.z)) +
                              24);
                }
                if (handover) {
                    const int cx = int(camera.position.x) / 16,
                              cy = int(camera.position.y) / 16,
                              cz = int(camera.position.z) / 16;
                    tracker.update();
                    locations.onPlayerRegionChanged(
                        {unsigned(cx) / 8, unsigned(cz) / 8});
                    locations.update();  // gradual unloading
                    chunks.setFocus(camera.position.toVec3());
                    const auto requestStart = SmokeClock::now();
                    sunlight.setFocus(camera.position.toVec3());
                    blockLight.setFocus(camera.position.toVec3());
                    const int reach = terrainSettings.chunkRadius;
                    for (int z = cz - reach; z <= cz + reach; ++z)
                        for (int x = cx - reach; x <= cx + reach; ++x)
                            for (int y = std::max(0, cy - reach);
                                 y <= std::min(Y_CHUNKS - 1, cy + reach); ++y) {
                                if (world.isSphere()) {
                                    const ChunkImage image =
                                        world.topology().canonicalChunk(x, 0,
                                                                        z);
                                    chunks.request({image.canonical.x,
                                                    unsigned(y),
                                                    image.canonical.z});
                                } else {
                                    chunks.request(
                                        {unsigned(world.wrap().wrapChunk(x)),
                                         unsigned(y),
                                         unsigned(world.wrap().wrapChunkZ(z))});
                                }
                            }
                    const auto requestEnd = SmokeClock::now();
                    chunks.update();
                    if (cavern) cavernScene.place(chunks, editor, registry);
                    if (comparison && !weatherPlaced &&
                        comparison->ready(chunks)) {
                        weatherPlaced = true;
                        if (!comparison->place(
                                chunks, editor, sunlight,
                                assets.getStorage<Flora>()
                                    .get("flora.meadow_flower")
                                    .id,
                                assets.getStorage<Tree>().get("trees.oak").id,
                                weatherSave->meta.worldDays))
                            result = 1;
                    }
                    if (diffuse) {
                        constexpr double times[] = {.5, .75, 0};
                        skyState =
                            skyAtTime(times[phase % 3], world.genSettings.seed,
                                      world.shape);
                        lightRenderer.setSky(skyState);
                        diffuseScene.place(phase / 3, {ShapeX, shapeY, ShapeZ},
                                           chunks, editor, assets, registry);
                    }
                    if (shapes && !shapesPlaced &&
                        chunks.tileAt(ShapeX - 4, shapeY, ShapeZ) &&
                        chunks.tileAt(ShapeX + 3, shapeY, ShapeZ)) {
                        const auto soil = assets.getStorage<Block>()
                                              .get("blocks.loam_topsoil")
                                              .id;
                        const auto grass =
                            assets.getStorage<GroundCover>()
                                .get("ground_covers.meadow_grass")
                                .id;
                        for (int dx = -4; dx <= 3; ++dx) {
                            const int x = ShapeX + dx;
                            const auto profile =
                                dx == -4 ? TileShapeProfile::OuterCorner
                                         : TileShapeProfile::Ramp;
                            if (editor.setBlock({x, shapeY, ShapeZ}, soil,
                                                TileShape::make(profile)) !=
                                EditStatus::Applied)
                                result = 1;
                            if (dx >= 0) continue;  // bare east of the seam
                            const ChunkCoord owner{unsigned(x / 16),
                                                   unsigned(shapeY / 16),
                                                   unsigned(ShapeZ / 16)};
                            chunks.withChunkLocked(owner, [&](Chunk& chunk) {
                                chunk.tiles[ShapeZ % 16][shapeY % 16][x % 16]
                                    .setCover(grass, 15);
                            });
                            chunks.markModified(owner);
                        }
                        if (shapeLighting) {
                            LightSource beacon;
                            beacon.owner = LightSource::Owner::Entity;
                            beacon.emission.radius = ShapeBeaconRadius;
                            beacon.position = {ShapeX - 1.5, shapeY + .65,
                                               ShapeZ + 2.5};
                            beaconId = registry.add(beacon);
                            LightSource sideLamp;
                            sideLamp.owner = LightSource::Owner::Entity;
                            sideLamp.emission.radius = 8;
                            sideLamp.emission.color = {1, .65f, .35f};
                            sideLamp.position = {ShapeX - 5.5, shapeY + .75,
                                                 ShapeZ - .5};
                            registry.add(sideLamp);
                            skyState = skyAtTime(0.0, world.genSettings.seed,
                                                 world.shape);
                            lightRenderer.setSky(skyState);
                        }
                        shapesPlaced = true;
                    }
                    const auto chunkUpdateEnd = SmokeClock::now();
                    skyMap.setFocus(camera.position.toVec3());
                    skyMap.update();
                    const auto skyMapEnd = SmokeClock::now();
                    sunlight.update();
                    const auto sunEnd = SmokeClock::now();
                    blockLight.update();
                    const auto blockEnd = SmokeClock::now();
                    chunks.uploadReadyMeshes(renderer);
                    const auto uploadEnd = SmokeClock::now();
                    if (useVolumes) volumes.update(camera.position.toVec3());
                    // In long capture runs, drain more diffuse work during
                    // stationary pauses. Keep the normal frame cadence for
                    // motion and streaming, and for performance comparisons.
                    if (settleLighting && !moving && sunlight.isIdle() &&
                        skyMap.isIdle() && !chunks.hasGenerationWork()) {
                        for (int i = 0; i < 12 && !volumes.diffuseIdle(); ++i)
                            volumes.update(camera.position.toVec3());
                    }
                    const auto volumesEnd = SmokeClock::now();
                    requestMs = since(requestStart);
                    chunkUpdateMs = std::chrono::duration<double, std::milli>(
                                        chunkUpdateEnd - requestEnd)
                                        .count();
                    skyMapMs = std::chrono::duration<double, std::milli>(
                                   skyMapEnd - chunkUpdateEnd)
                                   .count();
                    sunUpdateMs = std::chrono::duration<double, std::milli>(
                                      sunEnd - skyMapEnd)
                                      .count();
                    blockUpdateMs = std::chrono::duration<double, std::milli>(
                                        blockEnd - sunEnd)
                                        .count();
                    uploadMs = std::chrono::duration<double, std::milli>(
                                   uploadEnd - blockEnd)
                                   .count();
                    volumesMs = std::chrono::duration<double, std::milli>(
                                    volumesEnd - uploadEnd)
                                    .count();
                }
                sections[0] = since(mark);
                mark = SmokeClock::now();
                const double now = std::chrono::duration<double>(
                                       std::chrono::steady_clock::now() - begin)
                                       .count();
                if (sunShadows && !world.isSphere()) {
                    // Advance only the last capture by one 60 Hz frame.
                    double local = std::atof(sunShadows);
                    if (sunPair && settled == 9)
                        local += 1.0 / (60 * WorldClock::DayLengthSeconds);
                    const double zone =
                        camera.eyeD().x / world.topology().tilesX();
                    skyState = skyAtTime(local + zone, world.genSettings.seed);
                    skyState.localSun = skyAtTime(local).sun;
                    skyState.localSun[3] = 1.f;
                    camera.sky = skyState;
                    lightRenderer.setSky(skyState);
                }
                if (sunShadows || occlusion || lights || shapeLighting ||
                    diffuse)
                    lightRenderer.update(registry, camera, world.topology(),
                                         now);
                const auto lodStageStart = SmokeClock::now();
                lod.setStructures(trees.landmarkVoxels(0));
                const double landmarkMs = since(lodStageStart);
                const auto updateStart = SmokeClock::now();
                lod.setCaveLights(registry);
                lod.update(camera, {1280, 720},
                           lightRenderer.shadows().casterDetail());
                const double lodUpdateMs = since(updateStart);
                const auto occlusionStart = SmokeClock::now();
                std::vector<structure_voxels::SourcePtr> occlusionSources;
                const auto lmStart = SmokeClock::now();
                if (occlusion) {
                    occlusionSources =
                        trees.landmarkVoxels(chunks.woodDay(), false);
                }
                const auto lmEnd = SmokeClock::now();
                if (occlusion) {
                    skyMap.updateOcclusion(camera.eyeD(),
                                           std::move(occlusionSources), world,
                                           assets);
                }
                const auto skyUpdateEnd = SmokeClock::now();
                if (occlusion) {
                    lightRenderer.setSkyOcclusion(skyMap.skyOcclusion());
                    const auto upload = SmokeClock::now();
                    lightRenderer.setSkyDiffuse(skyMap.skyDiffuse());
                    mapUploadMs += since(upload);
                }
                const auto skySetEnd = SmokeClock::now();
                const double lmMs = since(lmEnd);
                const double skyUpdateMs =
                    std::chrono::duration<double, std::milli>(skyUpdateEnd -
                                                              lmEnd)
                        .count();
                const double skySetMs =
                    std::chrono::duration<double, std::milli>(skySetEnd -
                                                              skyUpdateEnd)
                        .count();
                const double landmarkCopyMs = since(occlusionStart);
                sections[1] = since(mark);
                mark = SmokeClock::now();
                RenderTarget target;
                lod.render(target, renderer, chunks, camera, {1280, 720},
                           useVolumes ? &volumes : nullptr);
                sections[2] = since(mark);
                auto& water = lod.waterUniform();
                // The boxed and open lamp checks compare whole frames.
                // Freeze scenery animation for those comparisons, and for
                // A/B captures (SMOKE_FREEZE_ANIM=1).
                const bool compareLamp = lights && phase >= 4;
                const bool freezeAnimation = cavern || compareLamp || sunPair ||
                                             std::getenv("SMOKE_FREEZE_ANIM");
                if (motionPair)
                    water.setVec4({settled >= 9 ? .4f : 0.f, lod.eyeWaterline(),
                                   0, world.isSphere() ? 1.f : 0.f});
                else if (freezeAnimation)
                    water.setVec4({0, lod.eyeWaterline(), 0,
                                   world.isSphere() ? 1.f : 0.f});
                if (sunShadows || lights || shapeLighting || diffuse) {
                    static uint64_t lodVersion = 0;
                    if (lod.drawnVersion() != lodVersion) {
                        lodVersion = lod.drawnVersion();
                        lightRenderer.shadows().lodChanged();
                    }
                    const int ccx = int(camera.position.x) / 16;
                    lightRenderer.renderShadows(
                        target,
                        [&](RenderTarget& t, const LightShadows::Face& face) {
                            const auto& l = face.light;
                            chunks.forEachReady([&](const ChunkCoord& coord,
                                                    Chunk&) {
                                if (!lod.drawsChunk(coord) ||
                                    (!face.sunTexel &&
                                     std::abs(world.wrap().deltaChunk(
                                         coord.x, ccx)) > 3))
                                    return;
                                auto* mesh = chunks.getMesh(coord);
                                if (!mesh) return;
                                const double wx =
                                    l[0] +
                                    world.wrap().deltaX(coord.x * 16.0 + 8,
                                                        l[0]) -
                                    8;
                                const double lx = wx - l[0],
                                             ly = coord.y * 16.0 - l[1],
                                             lz = coord.z * 16.0 - l[2];
                                if (!LightShadowMath::reaches(
                                        lx, ly, lz, lx + 16, ly + 16, lz + 16,
                                        face.radius))
                                    return;
                                if (!face.frustum.intersects(
                                        AABB{float(lx), float(ly), float(lz),
                                             float(lx + 16), float(ly + 16),
                                             float(lz + 16)}))
                                    return;
                                t.drawShadowCaster(
                                    mesh->get(), face.shader,
                                    std::vector(face.chunkUniforms), false,
                                    LightShadowMath::translation(lx, ly, lz),
                                    face.view);
                            });
                            lod.submitShadowCasters(t, face, chunks);
                        },
                        now);
                    // renderShadows applied the game's order; the smoke
                    // tool's glow view differs.
                    applyOrder(RenderViews::MaxShadowViews);
                }
                if (walking) {
                    const int cx = int(camera.position.x) / 16,
                              cy = int(camera.position.y) / 16,
                              cz = int(camera.position.z) / 16;
                    const int keepRadius = terrainSettings.chunkRadius - 1;
                    for (const auto& [x, z] : previousVisible) {
                        const int y =
                            std::max(surface.height(x * 16 + 8, z * 16 + 8),
                                     SEA_LEVEL_Y) /
                            16;
                        if (std::abs(world.wrap().deltaChunk(x, cx)) >
                                keepRadius ||
                            std::abs(z - cz) > keepRadius ||
                            std::abs(y - cy) >= keepRadius ||
                            !chunks.hasUploadedMesh(
                                {unsigned(x), unsigned(y), unsigned(z)}))
                            continue;
                        ++preservedChecks;
                        if (!lod.drawsColumn(x, z)) {
                            if (detailRegressions == 0)
                                std::cerr
                                    << "Lost drawable column at boundary: " << x
                                    << "," << z << " frame=" << frame << '\n';
                            ++detailRegressions;
                            result = 1;
                        }
                    }
                    previousVisible.clear();
                    chunks.forEachReady([&](const ChunkCoord& coord, Chunk&) {
                        if (lod.drawsColumn(coord.x, coord.z))
                            previousVisible.emplace(int(coord.x), int(coord.z));
                    });
                }
                maxResident = std::max(maxResident, lod.residentBytes());
                maxUpload = std::max(maxUpload, lod.uploadedBytes());
                const auto eye = camera.eye();
                size_t detailed = 0;
                // Lights scenario, last view: high above distant terrain.
                const bool farLights = lights && phase == 2;
                if (handover) {
                    blockEye.setVec4(
                        surfaceEye(camera.eyeD(), camera.viewDistance));
                    imageFrames.beginFrame();
                    surfaceSuns.beginFrame();
                    const auto drawDetailed = [&](const ChunkCoord& coord,
                                                  double wx, double wz,
                                                  bool rotate) {
                        auto* ground = lod.drawsChunk(coord)
                                           ? chunks.getMesh(coord)
                                           : nullptr;
                        auto* waterMesh = lod.drawsWater(coord)
                                              ? chunks.getWaterMesh(coord)
                                              : nullptr;
                        if (!ground && !waterMesh) return;
                        std::vector<ShaderProperty*> uniforms{
                            &blockTexture, &blockEye, &water};
                        if (useVolumes) {
                            if (!volumes.bind(coord, uniforms)) return;
                            lightRenderer.appendUniforms(
                                uniforms, LightRenderer::Program::Block);
                        }
                        uniforms.push_back(imageFrames.get(
                            double(coord.x) * Chunk::SIZE_X,
                            double(coord.z) * Chunk::SIZE_Z, wx, wz,
                            Chunk::SIZE_X, Chunk::SIZE_Z, rotate));
                        if (auto* sun = surfaceSuns.get(
                                world.topology(), skyState.sun,
                                double(coord.x) * Chunk::SIZE_X +
                                    Chunk::SIZE_X / 2.0,
                                double(coord.z) * Chunk::SIZE_Z +
                                    Chunk::SIZE_Z / 2.0))
                            uniforms.push_back(sun);
                        if (ground)
                            target.drawVertexBuffer(
                                ground->get(), &blockShader,
                                std::vector(uniforms), false,
                                imageRelativeTransform(
                                    camera.eyeD(), wx,
                                    double(coord.y) * Chunk::SIZE_Y, wz, rotate,
                                    Chunk::SIZE_X, Chunk::SIZE_Z),
                                DrawLayer::GAME);
                        if (waterMesh)
                            target.drawVertexBuffer(
                                waterMesh->get(), &blockShader,
                                std::move(uniforms), false,
                                imageRelativeTransform(
                                    camera.eyeD(), wx,
                                    double(coord.y) * Chunk::SIZE_Y +
                                        lod.lakeMeshOffset(
                                            chunks.waterMeshSurface(coord)),
                                    wz, rotate, Chunk::SIZE_X, Chunk::SIZE_Z),
                                DrawLayer::GAME_LIQUID);
                        ++detailed;
                    };
                    if (world.isSphere()) {
                        // Every required signed image around the eye; a side
                        // midpoint legitimately lists one canonical chunk
                        // twice. Mesh and light data stay canonical.
                        const SurfaceTopology topology = world.topology();
                        const int radius = terrainSettings.chunkRadius + 1;
                        const int64_t centreX =
                            int64_t(std::floor(eye.x / Chunk::SIZE_X));
                        const int64_t centreZ =
                            int64_t(std::floor(eye.z / Chunk::SIZE_Z));
                        const auto images = topology.chunkImages(
                            centreX - radius, centreZ - radius,
                            centreX + radius + 1, centreZ + radius + 1);
                        const auto key = [](unsigned x, unsigned z) {
                            return uint64_t(x) << 32 | uint64_t(z);
                        };
                        std::unordered_map<uint64_t, std::vector<ChunkImage>>
                            byCanonical;
                        for (const auto& image : images)
                            byCanonical[key(image.canonical.x,
                                            image.canonical.z)]
                                .push_back(image);
                        chunks.forEachReady([&](const ChunkCoord& coord,
                                                Chunk&) {
                            const auto found =
                                byCanonical.find(key(coord.x, coord.z));
                            if (found == byCanonical.end()) return;
                            for (const auto& image : found->second)
                                drawDetailed(
                                    coord,
                                    double(image.unwrapped.x) * Chunk::SIZE_X,
                                    double(image.unwrapped.z) * Chunk::SIZE_Z,
                                    image.turn == SurfaceTurn::Rotate180);
                        });
                    } else {
                        chunks.forEachReady(
                            [&](const ChunkCoord& coord, Chunk&) {
                                // The copy nearest the camera (X wraps).
                                const int camCX = int(camera.position.x) / 16;
                                const double wx =
                                    double(camCX + world.wrap().deltaChunk(
                                                       coord.x, camCX)) *
                                    Chunk::SIZE_X;
                                const double wz =
                                    world.wrap().imageZ(
                                        double(coord.z) * Chunk::SIZE_Z + 8,
                                        eye.z) -
                                    8;
                                drawDetailed(coord, wx, wz, false);
                            });
                    }
                }
                if (forestLighting) {
                    const double windTime =
                        freezeAnimation ? 0.0 : frame / 60.0;
                    float worldView[16], worldProj[16], viewProj[16];
                    const auto forward = camera.direction();
                    bx::mtxLookAt(worldView, {0, 0, 0},
                                  {forward.x, forward.y, forward.z}, {0, 1, 0});
                    bx::mtxProj(worldProj, 60.f, 1280.f / 720, camera.nearPlane,
                                camera.viewDistance + 512.f,
                                bgfx::getCaps()->homogeneousDepth);
                    bx::mtxMul(viewProj, worldView, worldProj);
                    if (meadow && std::getenv("SMOKE_PROBE")) {
                        if (phase == 0 && settled == 3) {
                            auto pos = camera.position;
                            pos.z += 2.25;
                            grassProbe = GroundedProbe::spawn(chunks, pos);
                            if (!grassProbe) result = 1;
                        }
                        if (phase == 1) grassProbe.reset();
                    }
                    // Stress the same invalidation path as chunk lighting
                    // waves while the view is fixed, then cross two boundaries.
                    if (streamGrass && ((phase == 0 && settled > 6) ||
                                        (phase == 1 && walkFrames < 320)))
                        chunks.forEachReady(
                            [&](const ChunkCoord& c, const Chunk&) {
                                chunks.lightChanged.emit(c);
                            });
                    flora.render(target, camera,
                                 Frustum::fromViewProj(viewProj), lightRenderer,
                                 windTime, 0, water,
                                 grassProbe ? &*grassProbe : nullptr);
                    if (streamGrass && phase == 0 && settled == 6)
                        steadyGrass = flora.grassBytes();
                    if (streamGrass && ((phase == 0 && settled > 6 &&
                                         flora.grassBytes() < steadyGrass) ||
                                        (phase == 1 && !flora.grassBytes()))) {
                        std::cerr << "Grass lost during refresh at frame "
                                  << frame << " bytes=" << flora.grassBytes()
                                  << " baseline=" << steadyGrass << '\n';
                        result = 1;
                    }
                    floraMaxMs = std::max(floraMaxMs, flora.cpuMilliseconds());
                    mark = SmokeClock::now();
                    trees.render(target, camera,
                                 Frustum::fromViewProj(viewProj), lightRenderer,
                                 windTime, 0, water);
                    sections[3] = since(mark);
                    treesMaxMs = std::max(treesMaxMs, trees.cpuMilliseconds());
                }
                float view[16], projection[16];
                // Camera-relative world view, as in Renderer: the eye is the
                // origin and draws carry relativeTransform().
                const auto direction = camera.direction();
                bx::mtxLookAt(view, {0, 0, 0},
                              {direction.x, direction.y, direction.z},
                              {0, 1, 0});
                bx::mtxProj(projection, 60.f, 1280.f / 720, camera.nearPlane,
                            camera.viewDistance + 512.f,
                            bgfx::getCaps()->homogeneousDepth);
                // Clear depth even if the flight camera sees only sky.
                bgfx::touch(RenderViews::World);
                bgfx::setViewTransform(0, view, projection);
                bgfx::setViewTransform(1, view, projection);
                bgfx::setViewTransform(RenderViews::Liquid, view, projection);
                bgfx::setViewTransform(RenderViews::Clouds, view, projection);
                double distantMs = 0;
                if (distantWeather) {
                    bgfx::setViewTransform(RenderViews::DistantWeather, view,
                                           projection);
                    bgfx::setViewTransform(RenderViews::Weather, view,
                                           projection);
                    const auto start = SmokeClock::now();
                    Camera skyCamera = camera;
                    skyCamera.sky = skyState;
                    const auto pos = camera.eye();
                    auto local = world_weather::at(world, pos.x, pos.z,
                                                   distanceDate, pos.y);
                    const auto wrap = world.wrap();
                    const int rx = int(
                        wrap.wrapRegion(weather_presentation::regionAt(pos.x)));
                    // Start in steady weather, switch at the same timestamp,
                    // then advance the surface clock to the requested age.
                    double modelDate = distanceDate;
                    if (rain && (drying || soaking)) {
                        cloudForce = ((frame == 0) == bool(drying)) ? 3 : 1;
                        if (frame >= 2)
                            modelDate += drying
                                             ? std::atof(drying) / 24.
                                             : std::atof(soaking) /
                                                   WorldClock::DayLengthSeconds;
                    }
                    if (rain) {
                        weather_history::applyOverride(local, cloudForce,
                                                       false);
                        if (skyState.localSun[3] > 0.f)
                            local.daylight =
                                daylightFactor(skyState.localSun, 0, 1, 0);
                    }
                    if (!naturalWeather)
                        distanceFixture.apply(local, wrap, rx,
                                              distanceFixture.z);
                    skyCamera.sky.weather = {
                        local.cloudCover, local.visualDensity,
                        local.snowFraction, float(distanceDate * 24)};
                    camera.underwater = lod.eyeUnderwater();
                    skyCamera.waterline = lod.eyeWaterline();
                    skyCamera.underwater = camera.underwater;
                    distantWeather->render(
                        target, skyCamera, world, local,
                        {modelDate, distanceDate, 0, 0,
                         float(terrainSettings.chunkRadius * 256), 1280.f / 720,
                         cloudForce,
                         naturalWeather ? std::nullopt
                                        : std::optional(distanceFixture),
                         !dryComparison},
                        distantTerrain, distantSnow);
                    skyState = skyCamera.sky;
                    camera.weatherMap = skyCamera.weatherMap;
                    if (!dryComparison)
                        lightRenderer.setRain(
                            distantWeather->surfaceMap(camera));
                    distantMs = since(start);
                }
                // NO_GLARE=1 renders without glare, for image diffs.
                if ((lights || sunShadows) && !std::getenv("NO_GLARE"))
                    lightRenderer.drawGlare(target, camera, {1280, 720});
                const bool enclosed =
                    cavern && camera.position.y < cavernScene.top - 16 &&
                    camera.position.x > CavernScene::Center - 10 &&
                    std::abs(camera.position.z - CavernScene::Center) < 10 &&
                    std::abs(camera.pitch) < .5f;
                if (cavern)
                    bgfx::setViewClear(2, BGFX_CLEAR_COLOR,
                                       enclosed ? 0xff00ffff : 0xaec4d6ff);
                if (!magenta && !enclosed) {
                    Camera skyCamera = camera;
                    skyCamera.sky = skyState;
                    skyCamera.waterline = lod.eyeWaterline();
                    skyCamera.underwater = lod.eyeUnderwater();
                    if (cloudDeck) {
                        weather_presentation::CloudDrift drift;
                        drift.advance(8, -3, 2.5);
                        if (std::string_view(cloudView) == "turned") {
                            const double n = world.topology().tilesX();
                            skyCamera.position.x = 2 * n - camera.position.x;
                            skyCamera.position.z = n - camera.position.z;
                            skyCamera.yaw += bx::kPi;
                            skyCamera.sky.localSun[0] *= -1;
                            skyCamera.sky.localSun[2] *= -1;
                            drift.turn180();
                        }
                        skyCamera.sky.cloudDrift = drift.offset;
                        cloudDeck->render(
                            target, skyCamera, world, {},
                            {distanceDate, distanceDate, 0, 0, 2048.f,
                             1280.f / 720, 2, std::nullopt, false},
                            distantTerrain, distantSnow);
                    }
                    skyRenderer.draw(skyCamera, 1280.f / 720, sky);
                } else {
                    bgfx::touch(2);
                }
                size_t draws = 0;
                for (const auto& cmd : target.commands) {
                    const auto& draw = std::get<DrawVertexBufferCmd>(cmd.data);
                    bgfx::setTransform(draw.transform.data());
                    if (draw.isStaticMesh) {
                        const auto mesh = std::get<StaticMesh>(draw.mesh);
                        bgfx::setVertexBuffer(0, mesh.vbh);
                        bgfx::setIndexBuffer(mesh.ibh);
                    } else {
                        const auto mesh = std::get<DynamicMesh>(draw.mesh);
                        bgfx::setVertexBuffer(0, mesh.vbh, 0,
                                              mesh.activeVertices);
                        bgfx::setIndexBuffer(mesh.ibh, 0, mesh.activeIndices);
                    }
                    for (auto* uniform : draw.uniforms) uniform->bind();
                    if (draw.instances) {
                        bgfx::setInstanceDataBuffer(draw.instances);
                    } else if (bgfx::isValid(draw.instanceBuffer)) {
                        bgfx::setInstanceDataBuffer(draw.instanceBuffer,
                                                    draw.instanceStart,
                                                    draw.instanceCount);
                    }
                    const bool liquid = draw.layer == DrawLayer::GAME_LIQUID;
                    const bool glow = draw.layer == DrawLayer::GAME_GLOW;
                    const bool shadow = draw.layer == DrawLayer::SHADOW;
                    const bool far =
                        draw.layer == DrawLayer::GAME_DISTANT_WEATHER;
                    const bool precip =
                        far || draw.layer == DrawLayer::GAME_WEATHER;
                    bgfx::setState(
                        liquid   ? BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_Z |
                                       BGFX_STATE_DEPTH_TEST_LESS |
                                       BGFX_STATE_BLEND_ALPHA
                        : glow   ? BGFX_STATE_WRITE_RGB |
                                       BGFX_STATE_DEPTH_TEST_LESS |
                                       BGFX_STATE_BLEND_ADD
                        : shadow ? BGFX_STATE_WRITE_R | BGFX_STATE_WRITE_Z |
                                       BGFX_STATE_DEPTH_TEST_LESS
                        : precip ? BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A |
                                       BGFX_STATE_DEPTH_TEST_LESS |
                                       BGFX_STATE_BLEND_ALPHA
                                 : BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A |
                                       BGFX_STATE_WRITE_Z |
                                       BGFX_STATE_DEPTH_TEST_LESS);
                    const bgfx::ViewId view = liquid   ? RenderViews::Liquid
                                              : glow   ? bgfx::ViewId(1)
                                              : shadow ? draw.view
                                              : far
                                                  ? RenderViews::DistantWeather
                                              : precip ? RenderViews::Weather
                                                       : bgfx::ViewId(0);
                    const auto program = assets.getProgram(*draw.shader);
                    if (bgfx::isValid(draw.indirect)) {
                        bgfx::submit(view, program, draw.indirect,
                                     draw.indirectStart, draw.indirectCount);
                    } else {
                        bgfx::submit(view, program);
                    }
                    ++draws;
                }
                // Keep frames bounded, while allowing background generators to
                // progress without busy spinning the headless renderer.
                if (!moving &&
                    (!weather ||
                     (weatherPlaced && !locations.hasPendingLoads() &&
                      !chunks.meshInFlight() && !chunks.hasStructureWork() &&
                      pool.get_tasks_total() == 0)) &&
                    !riverFlight && lod.backlog() == 0 && lod.jobCount() == 0 &&
                    (!cavern || (cavernScene.ready && !chunks.meshInFlight() &&
                                 skyMap.isIdle() && volumes.diffuseIdle())) &&
                    (!cliff || (skyMap.skyDiffuse() && volumes.diffuseIdle() &&
                                !chunks.meshInFlight() && skyMap.isIdle())) &&
                    (!diffuse || (diffuseScene.placed == phase / 3 &&
                                  volumes.diffuseIdle() &&
                                  !chunks.meshInFlight() && skyMap.isIdle())) &&
                    (!shapeLighting ||
                     (shapesPlaced &&
                      lightRenderer.shadows().slot(beaconId) >= 0)) &&
                    (!handover || (sunlight.isIdle() && blockLight.isIdle() &&
                                   !chunks.hasGenerationWork() &&
                                   (detailed > 0 || farLights || cavern))))
                    ++settled;
                else
                    settled = 0;
                const bool transition =
                    !capturedTransition &&
                    ((walking && phase == 1 && lod.patchCount() < 32 &&
                      detailed > 0) ||
                     (river && phase == 2 && !settled));
                // SMOKE_FLORA_GALLERY=1: before the first capture, plant every
                // species in rows by growth stage (seedling .. withering)
                // around the camera target, replacing generated plants.
                if (lights && phase == 0 && settled == 5 &&
                    std::getenv("SMOKE_FLORA_GALLERY")) {
                    const auto& species = assets.getStorage<Flora>().items;
                    std::unordered_map<ChunkCoord, FloraLayer> gallery;
                    for (size_t s = 0; s < species.size(); ++s)
                        for (int st = 0; st < FloraStageCount; ++st) {
                            // The first age (in days) with this stage.
                            int age = -1;
                            for (int a = 0; a < 3000 && age < 0; ++a) {
                                const auto state =
                                    flora_growth::at(species[s], 4242, a);
                                if (state.alive && int(state.stage) == st &&
                                    state.progress > 0.4f)
                                    age = a;
                            }
                            if (age < 0) continue;
                            const double x =
                                camera.position.x +
                                (double(s) - species.size() / 2.0) * 2.5;
                            const double z =
                                camera.position.z + (double(st) - 2.5) * 2.5;
                            const int y = chunks.generatedSurfaceY(unsigned(x),
                                                                   unsigned(z));
                            const ChunkCoord c{unsigned(x) / 16,
                                               unsigned(y) / 16,
                                               unsigned(z) / 16};
                            FloraInstance p;
                            p.species = species[s].id;
                            p.seed = 4242;
                            p.x = uint8_t((x - c.x * 16) * 16);
                            p.z = uint8_t((z - c.z * 16) * 16);
                            p.y = uint8_t(y - int(c.y) * 16);
                            p.birthDay = -age;
                            gallery[c].instances.push_back(p);
                        }
                    for (auto& [c, layer] : gallery) {
                        // Keep the resolved day: a reset one re-samples.
                        if (const auto live = chunks.flora(c))
                            layer.resolvedDay = live->resolvedDay;
                        chunks.setFlora(c, std::make_shared<FloraLayer>(layer));
                    }
                }
                const bool beforeMotion =
                    (motionPair || sunPair) && settled == 9;
                if (beforeMotion || settled == 10 || frame + 1 == maxFrames ||
                    transition) {
                    if (transition) capturedTransition = true;
                    std::vector<uint8_t> pixels(1280 * 720 * 4);
                    // Finish this frame first: the blit then runs alone and
                    // sees every view of it, whatever the view order.
                    bgfx::frame();
                    bgfx::blit(3, readback, 0, 0, color);
                    const auto readyFrame =
                        bgfx::readTexture(readback, pixels.data());
                    auto rendered = bgfx::frame();
                    while (rendered < readyFrame) rendered = bgfx::frame();
                    std::ofstream image(
                        output +
                            (meadow || travel || structure || seams ||
                                     wrapScene || lights || diffuse || cliff ||
                                     cavern || molten || riverScene ||
                                     shapeLighting || weather || weatherDistance
                                 ? "_" + std::to_string(phase)
                                 : "") +
                            (beforeMotion ? "_before"
                             : transition ? "_transition"
                                          : "") +
                            ".ppm",
                        std::ios::binary);
                    if (cavern) {
                        size_t gaps = 0;
                        if (enclosed)
                            for (size_t i = 0; i < pixels.size(); i += 4)
                                gaps += pixels[i] == 255 &&
                                        pixels[i + 1] == 0 &&
                                        pixels[i + 2] == 255;
                        auto pos = camera.position;
                        cavernScene.log
                            << phase << ',' << frame << ','
                            << cavernScene.route.at(phase).name << ','
                            << world.genSettings.seed << ','
                            << (world.isSphere() ? "sphere" : "torus") << ','
                            << terrainQuality << ',' << lightQuality << ","
                            << cavernScene.time << "," << std::setprecision(12)
                            << pos.x << ',' << pos.y << ',' << pos.z << ','
                            << camera.yaw << ',' << camera.pitch << ','
                            << detailed << ',' << lod.eyeUnderwater() << ','
                            << cavernScene.route.at(phase).vision << ',' << gaps
                            << std::endl;
                        if (gaps || (enclosed && !detailed)) result = 1;
                    }
                    if (seams && phase >= 1) {
                        size_t gaps = 0;
                        for (int y = 144; y < 576; ++y)
                            for (int x = 256; x < 1024; ++x) {
                                const auto* p = &pixels[(y * 1280 + x) * 4];
                                if (p[0] > 200 && p[1] < 60 && p[2] > 200)
                                    ++gaps;
                            }
                        seamPixels += gaps;
                        std::cout << "pose=" << phase << " seam_pixels=" << gaps
                                  << '\n';
                    }
                    if (wrapScene) {
                        // Below the horizon only terrain may show.
                        size_t gaps = 0;
                        for (int y = 480; y < 720; ++y)
                            for (int x = 0; x < 1280; ++x) {
                                const auto* p = &pixels[(y * 1280 + x) * 4];
                                if (p[0] > 200 && p[1] < 60 && p[2] > 200)
                                    ++gaps;
                            }
                        std::cout << "wrap_view=" << phase
                                  << " gap_pixels=" << gaps << '\n';
                        if (gaps) result = 1;
                    }
                    lastPixels = pixels;
                    if (shapeLighting && settled >= 10) {
                        // Read the +X ray through the centre of the edited
                        // cell across the chunk seam. The beacon stays fixed.
                        constexpr int Tile = LightShadows::TileSize;
                        const int w = LightShadowMath::Columns * Tile;
                        const int h =
                            lightRenderer.shadows().atlasRows() * Tile;
                        const auto back = bgfx::createTexture2D(
                            uint16_t(w), uint16_t(h), false, 1,
                            bgfx::TextureFormat::R32F,
                            BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK);
                        std::vector<float> texels(size_t(w) * h);
                        bgfx::blit(
                            3, back, 0, 0,
                            lightRenderer.shadows().atlasTextureHandle());
                        const auto ready =
                            bgfx::readTexture(back, texels.data());
                        auto frame = bgfx::frame();
                        while (frame < ready) frame = bgfx::frame();
                        bgfx::destroy(back);
                        int x, y;
                        LightShadowMath::tileOrigin(
                            lightRenderer.shadows().slot(beaconId), 0, Tile, x,
                            y);
                        const float depth =
                            texels[size_t(y + Tile / 2) * w + x + Tile / 2] *
                            ShapeBeaconRadius;
                        constexpr float expected[] = {32, 1.5f, 1.5f, 32};
                        std::cout << "shape_shadow_phase=" << phase
                                  << " depth=" << depth << '\n';
                        if (std::abs(depth - expected[phase]) > .15f)
                            result = 1;
                    }
                    if (lights && (phase == 5 || phase == 1) &&
                        std::getenv("SHADOW_DUMP")) {
                        // Slot 0's six faces, log-scaled distance.
                        const int w = LightShadowMath::Columns *
                                      LightShadows::TileSize,
                                  h = lightRenderer.shadows().atlasRows() *
                                      LightShadows::TileSize;
                        const auto back = bgfx::createTexture2D(
                            uint16_t(w), uint16_t(h), false, 1,
                            bgfx::TextureFormat::R32F,
                            BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK);
                        std::vector<float> texels(size_t(w) * h);
                        bgfx::blit(
                            3, back, 0, 0,
                            lightRenderer.shadows().atlasTextureHandle());
                        const auto ready =
                            bgfx::readTexture(back, texels.data());
                        auto f = bgfx::frame();
                        while (f < ready) f = bgfx::frame();
                        std::ofstream dump(
                            output + "_shadow" + std::to_string(phase) + ".pgm",
                            std::ios::binary);
                        dump << "P5\n" << 6 * 256 << " 256\n255\n";
                        for (int y = 0; y < 256; ++y)
                            for (int face = 0; face < 6; ++face)
                                for (int x = 0; x < 256; ++x) {
                                    const float v =
                                        texels[size_t(y * 2) * w +
                                               face * LightShadows::TileSize +
                                               x * 2];
                                    const float d = std::max(v * 8000.f, 0.01f);
                                    dump.put(char(std::clamp(
                                        int(std::log2(d) * 18 + 40), 0, 255)));
                                }
                        {
                            // The whole atlas as raw floats (distance /
                            // radius), for offline analysis.
                            std::ofstream raw(output + "_atlas" +
                                                  std::to_string(phase) +
                                                  ".f32",
                                              std::ios::binary);
                            raw.write(
                                reinterpret_cast<const char*>(texels.data()),
                                std::streamsize(texels.size() * sizeof(float)));
                        }
                        {
                            // Face 0 at full resolution: far texels white.
                            std::ofstream full(output + "_face0_" +
                                                   std::to_string(phase) +
                                                   ".pgm",
                                               std::ios::binary);
                            full << "P5\n512 512\n255\n";
                            for (int y = 0; y < 512; ++y)
                                for (int x = 0; x < 512; ++x)
                                    full.put(char(
                                        texels[size_t(y) * w + x] > 0.05f ? 255
                                                                          : 0));
                        }
                        float lo = 1e9, hi = -1e9;
                        for (int face = 0; face < 6; ++face)
                            for (int y = 0; y < 512; ++y)
                                for (int x = 0; x < 512; ++x) {
                                    const float v =
                                        texels[size_t(y) * w +
                                               face * LightShadows::TileSize +
                                               x];
                                    lo = std::min(lo, v);
                                    hi = std::max(hi, v);
                                }
                        std::cout << "shadow_tile_range=" << lo * 8000 << ".."
                                  << hi * 8000 << '\n';
                        bgfx::destroy(back);
                    }
                    image << "P6\n1280 720\n255\n";
                    for (int y = 0; y < 720; ++y)
                        for (int x = 0; x < 1280; ++x)
                            image.write(reinterpret_cast<const char*>(
                                            pixels.data() + (y * 1280 + x) * 4),
                                        3);
                    if (!image) result = 1;
                    std::vector<double> recent(recentFrameMs.begin(),
                                               recentFrameMs.end());
                    std::sort(recent.begin(), recent.end());
                    const auto recentPercentile = [&](double q) {
                        return recent.empty()
                                   ? 0.0
                                   : recent[size_t(q * (recent.size() - 1))];
                    };
                    std::vector<double> recentGpu(recentGpuMs.begin(),
                                                  recentGpuMs.end());
                    std::sort(recentGpu.begin(), recentGpu.end());
                    const auto recentGpuPercentile = [&](double q) {
                        return recentGpu.empty()
                                   ? 0.0
                                   : recentGpu[size_t(q *
                                                      (recentGpu.size() - 1))];
                    };
                    std::cout
                        << "phase=" << phase << " frame=" << frame
                        << " detail_draws=" << detailed
                        << " patches=" << lod.patchCount()
                        << " backlog=" << lod.backlog() << " draws=" << draws
                        << " resident_MiB=" << lod.residentBytes() / 1048576.
                        << " max_resident_MiB=" << maxResident / 1048576.
                        << " max_upload_KiB=" << maxUpload / 1024.
                        << " elapsed_s="
                        << std::chrono::duration<double>(
                               std::chrono::steady_clock::now() - begin)
                               .count()
                        << " max_cpu_frame_ms=" << maxFrame
                        << " recent_frame_p50_ms=" << recentPercentile(.50)
                        << " recent_frame_p95_ms=" << recentPercentile(.95)
                        << " recent_gpu_p50_ms=" << recentGpuPercentile(.50)
                        << " recent_gpu_p95_ms=" << recentGpuPercentile(.95)
                        << " preserved_detail_checks=" << preservedChecks
                        << " detail_regressions=" << detailRegressions
                        << " edited_columns=" << edits.size()
                        << " structure_slabs=" << lod.structureCount()
                        << " voxel_slabs=" << lod.voxelSlabs()
                        << " voxel_slabs_l0=" << lod.voxelSlabs(0)
                        << " voxel_slabs_l1=" << lod.voxelSlabs(1)
                        << " voxel_slabs_l2=" << lod.voxelSlabs(2)
                        << " voxel_groups=" << lod.structureGroups()
                        << " occluded_texels="
                        << (skyMap.skyOcclusion()
                                ? skyMap.skyOcclusion()->occluded()
                                : 0)
                        << " grass_bytes=" << flora.grassBytes()
                        << " grass_triangles=" << flora.grassTriangles()
                        << " plants=" << flora.drawnPlants()
                        << " bush_billboards=" << flora.drawnBillboards()
                        << " plant_draws=" << flora.drawCalls()
                        << " plant_meshes=" << flora.meshCount()
                        << " plant_cpu_ms=" << flora.cpuMilliseconds()
                        << " plant_max_cpu_ms=" << floraMaxMs
                        << " trees=" << trees.drawnTrees()
                        << " billboards=" << trees.drawnBillboards()
                        << " billboard_candidates="
                        << trees.billboardCandidates()
                        << " billboard_upload_bytes="
                        << trees.billboardUploadedBytes()
                        << " billboard_pack_ms="
                        << trees.billboardPackMilliseconds()
                        << " tree_draws=" << trees.drawCalls()
                        << " tree_meshes=" << trees.meshCount()
                        << " tree_cpu_ms=" << trees.cpuMilliseconds()
                        << " failed_meshes=" << IRenderer::failedDynamicMeshes
                        << " tree_max_cpu_ms=" << treesMaxMs << '\n';
                    // A saved-camera profile uses a fixed frame budget
                    // and intentionally records any remaining queue.
                    if (draws == 0 ||
                        (!savedScene &&
                         ((!transition && lod.backlog() != 0) ||
                          (handover && detailed == 0 && !farLights && !cavern &&
                           !transition) ||
                          // Structure proxies have their own 1/8 cap.
                          maxResident > terrainSettings.gpuBudget * 9 / 8 ||
                          // A single oversized fallback mesh can upload alone.
                          ((!river && !cavern) &&
                           maxUpload > terrainSettings.uploadBudget))))
                        result = 1;
                }
                const size_t queuedBeforeSubmit =
                    weather ? pool.get_tasks_queued() : 0;
                mark = SmokeClock::now();
                bgfx::frame();
                renderer.flush();
                sections[5] = since(mark);
                sections[4] = since(frameStart);
                if (useVolumes) {
                    peakDiffuseBytes = std::max(
                        peakDiffuseBytes, volumes.diffuseStats().cachedBytes);
                    if (!approaching || approach.state != 0)
                        profileFrames.push_back(sections[4]);
                }
                recentFrameMs.push_back(sections[4]);
                if (recentFrameMs.size() > 120) recentFrameMs.pop_front();
                if (const auto* stats = bgfx::getStats();
                    stats && stats->gpuTimerFreq > 0 &&
                    stats->gpuTimeEnd > stats->gpuTimeBegin) {
                    recentGpuMs.push_back(
                        double(stats->gpuTimeEnd - stats->gpuTimeBegin) *
                        1000.0 / double(stats->gpuTimerFreq));
                    if (recentGpuMs.size() > 120) recentGpuMs.pop_front();
                }
                if (flight && settled >= 10) break;
                if (weatherDistance && !flight) {
                    const bool measure =
                        phase == 1 || (phase == 0 && settled > 10);
                    if (measure) {
                        distanceFrames.push_back(sections[4]);
                        distanceWeatherMs.push_back(distantMs);
                        weatherRebuilds += distantWeather->summaryRebuilds();
                        const auto regions = distantWeather->regionCount();
                        weatherDraws += regions != 0;
                        peakRegions = std::max(peakRegions, regions);
                        peakParticles = std::max(
                            peakParticles, distantWeather->particleCount());
                    }
                    if (distanceFrames.size() == (phase == 0 ? 32u : 64u)) {
                        std::cout
                            << "distance_weather preset=" << terrainQuality
                            << " phase="
                            << (phase == 0 ? "stationary" : "crossing")
                            << " frames=" << distanceFrames.size()
                            << " summary_rebuilds=" << weatherRebuilds
                            << " distant_draws=" << weatherDraws
                            << " peak_regions=" << peakRegions
                            << " peak_particles=" << peakParticles
                            << " frame_ms_p50=" << pctl(distanceFrames, .50)
                            << " frame_ms_p95=" << pctl(distanceFrames, .95)
                            << " weather_ms_p95="
                            << pctl(distanceWeatherMs, .95)
                            << " chunk_work=" << chunks.hasGenerationWork()
                            << std::endl;
                        if (chunks.hasGenerationWork() ||
                            (phase == 0 && weatherRebuilds != 0) ||
                            (dryComparison ? weatherDraws != 0
                                           : weatherDraws == 0) ||
                            (phase == 1 && !dryComparison && !peakParticles))
                            result = 1;
                        ++phase;
                        if (naturalWeather) break;
                        settled = 0;
                        distanceFrames.clear();
                        distanceWeatherMs.clear();
                        weatherRebuilds = weatherDraws = peakRegions =
                            peakParticles = 0;
                    }
                    if (phase == 2 && settled >= 10) break;
                }
                if (weather) {
                    if (phase == 0 && settled == 10) {
                        weatherStart = frame + 1;
                        weatherFrames.clear();
                        workerQueuePeak = 0;
                    } else if (phase <= 1 && weatherStart >= 0 &&
                               frame >= weatherStart) {
                        weatherFrames.push_back(sections[4]);
                        workerQueuePeak =
                            std::max({workerQueuePeak, queuedBeforeSubmit,
                                      pool.get_tasks_queued()});
                    }
                    if (phase == 0 && weatherFrames.size() == WeatherSamples) {
                        reportWeather("settled");
                        weatherMeasured = true;
                        if (!weatherWalk) break;
                        ++phase;
                        settled = 0;
                        weatherStart = frame + 1;
                    } else if (phase == 1 &&
                               weatherFrames.size() == WeatherWalkFrames) {
                        reportWeather("streaming");
                        ++phase;
                        settled = 0;
                    } else if (phase == 2 && settled >= 10) {
                        break;
                    }
                }
                if (savedScene) {
                    if (sections[4] > 33 || frame % 60 == 0) {
                        std::cout << "slow_frame=" << frame
                                  << " cpu_ms=" << sections[4]
                                  << " req_ms=" << requestMs
                                  << " chunkupd_ms=" << chunkUpdateMs
                                  << " sky_ms=" << skyMapMs
                                  << " sun_ms=" << sunUpdateMs
                                  << " block_ms=" << blockUpdateMs
                                  << " upload_ms=" << uploadMs
                                  << " vol_ms=" << volumesMs
                                  << " chunks_ms=" << sections[0]
                                  << " lod_ms=" << sections[1]
                                  << " landmark_ms=" << landmarkMs
                                  << " lod_update_ms=" << lodUpdateMs
                                  << " lm_copy_ms=" << landmarkCopyMs
                                  << " lm_ms=" << lmMs
                                  << " skyset_ms=" << skySetMs
                                  << " lod_render_ms=" << sections[2]
                                  << " trees_ms=" << sections[3]
                                  << " flush_ms=" << sections[5]
                                  << " backlog=" << lod.backlog() << '\n';
                    }
                    if (savedWalk && frame >= WalkEnd) {
                        if (lod.terrainBacklog() && !lod.jobCount() &&
                            !lod.uploadedBytes())
                            longestIdleBacklog = std::max(longestIdleBacklog,
                                                          ++idleBacklogFrames);
                        else
                            idleBacklogFrames = 0;
                        finishedSpacing = lod.drawnSpacingAt(
                            int(camera.position.x), int(camera.position.z));
                    }
                    peakBacklog = std::max(peakBacklog, lod.backlog());
                    if (!firstPatch && lod.patchCount()) {
                        std::cout << "first_terrain_ms=" << since(perfStart)
                                  << " initial_queue=" << peakBacklog
                                  << std::endl;
                        firstPatch = true;
                    }
                    if (frame >= 10) {
                        cpuFrames.push_back(sections[4]);
                        lodFrames.push_back(sections[1] + sections[2]);
                        const auto* stats = bgfx::getStats();
                        if (stats && stats->gpuTimerFreq > 0)
                            gpuFrames.push_back(
                                1000.0 *
                                (stats->gpuTimeEnd - stats->gpuTimeBegin) /
                                stats->gpuTimerFreq);
                    }
                }
                if (cutting) {
                    treeSim->update(0);
                    const auto sunAt = [&](const TilePos& p) {
                        const Tile* t = chunks.tileAt(p.x, p.y, p.z);
                        return t ? int(t->lightLevel.sun_exposure) : -1;
                    };
                    if (limbCut.state == 0) {
                        for (const auto& tree : chunks.landmarkTrees(
                                 camera.position.x, camera.position.z, 4000)) {
                            const auto& k = *tree->skeleton;
                            int32_t limb = -1;
                            for (size_t i = 0; i < k.segments.size(); ++i) {
                                const auto& sg = k.segments[i];
                                const TreeVec dir = (sg.b - sg.a).normalized();
                                if (sg.live() && sg.order == 1 &&
                                    sg.parent >= 0 &&
                                    k.segments[size_t(sg.parent)].order == 0 &&
                                    std::abs(dir.y) < 0.8f &&
                                    (limb < 0 ||
                                     sg.r0 > k.segments[size_t(limb)].r0))
                                    limb = int32_t(i);
                            }
                            if (limb < 0) continue;
                            const float clear =
                                k.segments[size_t(
                                               k.segments[size_t(limb)].parent)]
                                    .r0 +
                                k.segments[size_t(limb)].r0;
                            int32_t sawn = -1;
                            const auto a = tree->anchor;
                            for (int32_t at = limb; at >= 0;) {
                                const auto& sg = k.segments[size_t(at)];
                                if (sawn >= 0) {
                                    const TreeVec m = lerp(sg.a, sg.b, 0.5f);
                                    const int x = a.x + int(std::lround(m.x)),
                                              z = a.z + int(std::lround(m.z));
                                    limbCut.samples.push_back(
                                        {x, surface.height(x, z) + 3, z});
                                } else if (std::hypot(sg.a.x, sg.a.z) > clear) {
                                    sawn = at;
                                }
                                int32_t next = -1;
                                for (size_t i = 0; i < k.segments.size(); ++i)
                                    if (k.segments[i].parent == at &&
                                        k.segments[i].attachT >= 1 &&
                                        k.segments[i].live())
                                        next = int32_t(i);
                                at = next;
                            }
                            if (sawn < 0 || limbCut.samples.size() < 6) {
                                limbCut.samples.clear();
                                continue;
                            }
                            const auto& sg = k.segments[size_t(sawn)];
                            limbCut.cut = lerp(sg.a, sg.b, 0.5f);
                            limbCut.anchor = a;
                            const TreeVec dir = (sg.b - sg.a).normalized();
                            const float d[3]{dir.x, dir.y, dir.z};
                            for (int i = 1; i < 3; ++i)
                                if (std::abs(d[i]) > std::abs(d[limbCut.dim]))
                                    limbCut.dim = i;
                            limbCut.reach = int(std::ceil(sg.r0)) + 4;
                            // Every 4th sample, so the log stays short.
                            std::vector<TilePos> kept;
                            for (size_t i = 0; i < limbCut.samples.size();
                                 i += 4)
                                kept.push_back(limbCut.samples[i]);
                            limbCut.samples = std::move(kept);
                            // First on the limb at the cut (sawing needs its
                            // cross-section loaded), then down to the ground.
                            camera.position = {
                                float(a.x + limbCut.cut.x),
                                float(a.y + limbCut.cut.y + sg.r0 + 2),
                                float(a.z + limbCut.cut.z)};
                            std::cout
                                << "limb_cut found r=" << sg.r0
                                << " limb_y=" << a.y + limbCut.cut.y
                                << " ground_y=" << limbCut.samples[1].y - 3
                                << '\n';
                            limbCut.state = 1;
                            // SMOKE_LIMB_CUT=walk: load the ground under the
                            // whole limb before going up to cut it.
                            if (std::string(std::getenv("SMOKE_LIMB_CUT")) ==
                                "walk") {
                                limbCut.state = 4;
                                limbCut.saved = camera.position;
                            }
                            break;
                        }
                    } else if (limbCut.state == 1 &&
                               (limbCut.quiet = !chunks.hasGenerationWork() &&
                                                        sunlight.isIdle()
                                                    ? limbCut.quiet + 1
                                                    : 0) >= 60) {
                        const auto& a = limbCut.anchor;
                        int c[3]{a.x + int(std::lround(limbCut.cut.x)),
                                 a.y + int(std::lround(limbCut.cut.y + 0.5f)),
                                 a.z + int(std::lround(limbCut.cut.z))};
                        std::vector<TilePos> slice;
                        size_t unloaded = 0;
                        for (int i = -limbCut.reach; i <= limbCut.reach; ++i)
                            for (int j = -limbCut.reach; j <= limbCut.reach;
                                 ++j) {
                                int q[3]{c[0], c[1], c[2]};
                                q[(limbCut.dim + 1) % 3] += i;
                                q[(limbCut.dim + 2) % 3] += j;
                                const Tile* t = chunks.tileAt(q[0], q[1], q[2]);
                                if (!t) ++unloaded;
                                if (t && chunks.grownBlocks().test(t->block_id))
                                    slice.push_back({q[0], q[1], q[2]});
                            }
                        std::cout << "limb_cut before (from the limb) frame="
                                  << frame;
                        for (const auto& p : limbCut.samples)
                            std::cout << ' ' << sunAt(p);
                        std::cout << '\n';
                        const size_t cuts = treeSim->cutCount();
                        for (const auto& p : slice) editor.removeBlock(p);
                        std::cout << "limb_cut sawn tiles=" << slice.size()
                                  << " unloaded=" << unloaded
                                  << " cuts=" << treeSim->cutCount() - cuts
                                  << '\n';
                        limbCut.state = 2;
                        limbCut.frame = frame;
                        // Walk mode stays at the cut: the ground under the
                        // far limb was loaded before and is still resident.
                        if (std::string(std::getenv("SMOKE_LIMB_CUT")) !=
                            "walk") {
                            const auto& stand = limbCut.samples[1];
                            camera.position = {float(stand.x), float(stand.y),
                                               float(stand.z)};
                        }
                    } else if (limbCut.state == 2) {
                        bool lit = true;
                        for (const auto& p : limbCut.samples)
                            lit = lit && sunAt(p) != 0 && sunAt(p) < 15 ? false
                                                                        : lit;
                        lit = lit && treeSim->pendingClears() == 0 &&
                              sunlight.isIdle() && !chunks.hasGenerationWork();
                        const int since = frame - limbCut.frame;
                        if (since % 60 == 0 || lit || since >= 3000) {
                            std::cout
                                << "limb_cut after frames=" << since
                                << " clears=" << treeSim->pendingClears()
                                << " gen_queue=" << chunks.pendingGeneration()
                                << " sun_idle=" << sunlight.isIdle() << " sun";
                            for (const auto& p : limbCut.samples)
                                std::cout << ' ' << sunAt(p);
                            std::cout << '\n';
                        }
                        if (lit || since >= 3000) {
                            std::cout << "limb_cut settled frames=" << since
                                      << '\n';
                            limbCut.state = 3;
                            limbCut.quiet = 0;
                        }
                    } else if (limbCut.state == 4) {
                        const auto& p = limbCut.samples[limbCut.visit];
                        camera.position = {float(p.x), float(p.y), float(p.z)};
                        limbCut.quiet =
                            !chunks.hasGenerationWork() && sunlight.isIdle()
                                ? limbCut.quiet + 1
                                : 0;
                        if (limbCut.quiet >= 60) {
                            std::cout << "limb_cut prewalk=" << limbCut.visit
                                      << " sun=" << sunAt(p) << '\n';
                            limbCut.quiet = 0;
                            if (++limbCut.visit >= limbCut.samples.size()) {
                                limbCut.visit = 2;
                                limbCut.state = 1;
                                camera.position = limbCut.saved;
                            }
                        }
                    } else if (limbCut.state == 3) {
                        // Walk to the far samples (loaded only now).
                        const auto& p = limbCut.samples[limbCut.visit];
                        camera.position = {float(p.x), float(p.y), float(p.z)};
                        limbCut.quiet = !chunks.hasGenerationWork() &&
                                                sunlight.isIdle() &&
                                                treeSim->pendingClears() == 0
                                            ? limbCut.quiet + 1
                                            : 0;
                        if (limbCut.quiet >= 60) {
                            // The sample and a ring around it.
                            std::cout << "limb_cut visit=" << limbCut.visit
                                      << " sun=" << sunAt(p) << " ring";
                            for (const auto [dx, dz] :
                                 {std::pair{8, 0}, std::pair{-8, 0},
                                  std::pair{0, 8}, std::pair{0, -8}})
                                std::cout << ' '
                                          << sunAt({p.x + dx,
                                                    surface.height(p.x + dx,
                                                                   p.z + dz) +
                                                        3,
                                                    p.z + dz});
                            std::cout << '\n';
                            limbCut.quiet = 0;
                            if (++limbCut.visit >= limbCut.samples.size()) {
                                std::cout << "limb_cut done\n";
                                break;
                            }
                        }
                    }
                    settled = 0;
                }
                if (approaching) {
                    if (approach.state == 0 &&
                        ((settled >= 5 && phase == 0) || frame > 6000)) {
                        approach.state = 1;
                        std::cout
                            << "approach_start frame=" << frame << " elapsed_s="
                            << std::chrono::duration<double>(SmokeClock::now() -
                                                             begin)
                                   .count()
                            << '\n';
                    }
                    if (approach.state >= 1) {
                        const size_t gaps =
                            lod.structureGaps(chunks, camera, 512);
                        const size_t near =
                            lod.structureGaps(chunks, camera, 128);
                        approach.maxGaps = std::max(approach.maxGaps, gaps);
                        approach.maxGaps128 =
                            std::max(approach.maxGaps128, near);
                        approach.gapFrames += gaps > 0;
                        approach.gapFrames128 += near > 0;
                        approach.times.push_back(sections);
                        const double d =
                            std::hypot(approach.targetX - camera.position.x,
                                       approach.targetZ - camera.position.z);
                        // Loaded columns within 128 tiles whose open ground
                        // reads no sky at four probes: chunks blacked out
                        // while sky slabs above them generate (a tall
                        // structure raises the column top).
                        size_t black = 0;
                        const int cx0 = int(camera.position.x) / 16;
                        const int cz0 = int(camera.position.z) / 16;
                        for (int dz = -8; dz <= 8; ++dz)
                            for (int dx = -8; dx <= 8; ++dx) {
                                int dark = 0;
                                for (const int p : {2, 13})
                                    for (const int q : {2, 13}) {
                                        const int x = (cx0 + dx) * 16 + p;
                                        const int z = (cz0 + dz) * 16 + q;
                                        if (x < 0 || z < 0) continue;
                                        const int y =
                                            chunks.generatedSurfaceY(
                                                unsigned(x), unsigned(z)) +
                                            1;
                                        const Tile* t = chunks.tileAt(x, y, z);
                                        dark += t && t->isAir() &&
                                                t->lightLevel.sun_exposure == 0;
                                    }
                                black += dark == 4;
                            }
                        for (int dz = -8; dz <= 8; ++dz)
                            for (int dx = -8; dx <= 8; ++dx) {
                                const int x = (cx0 + dx) * 16 + 8;
                                const int z = (cz0 + dz) * 16 + 8;
                                if (x < 0 || z < 0) continue;
                                const int y = chunks.generatedSurfaceY(
                                                  unsigned(x), unsigned(z)) +
                                              1;
                                const ChunkCoord c{
                                    unsigned(world.wrap().wrapChunk(x / 16)),
                                    unsigned(y / 16), unsigned(z / 16)};
                                if (!chunks.isReady(c)) continue;
                                const int first =
                                    approach.seenAt.try_emplace(c, frame)
                                        .first->second;
                                if (!approach.shownAfter.contains(c) &&
                                    !sunlight.isEstimated(c))
                                    approach.shownAfter[c] = frame - first;
                                if (!approach.litAfter.contains(c) &&
                                    sunlight.isComplete(c) &&
                                    !sunlight.isEstimated(c))
                                    approach.litAfter[c] = frame - first;
                            }
                        // What the unlit ground chunks near the eye wait
                        // on (SunLightPropagator::Wait), every 30 frames.
                        if (approach.frames % 30 == 0) {
                            std::array<int, 8> waits{};
                            for (const auto& [c, first] : approach.seenAt)
                                if (!approach.litAfter.contains(c) &&
                                    std::abs(int(c.x) - cx0) <= 8 &&
                                    std::abs(int(c.z) - cz0) <= 8)
                                    ++waits[size_t(sunlight.waitingOn(c))];
                            std::cout << "approach_waits";
                            for (const int w : waits) std::cout << ' ' << w;
                            std::cout << '\n';
                        }
                        approach.maxBlack = std::max(approach.maxBlack, black);
                        approach.blackFrames += black > 0;
                        if (approach.frames++ % 30 == 0 || sections[4] > 33)
                            std::cout
                                << "approach_black columns=" << black << '\n'
                                << "approach d=" << int(d)
                                << " frame_ms=" << sections[4]
                                << " chunks_ms=" << sections[0]
                                << " lod_ms=" << sections[1]
                                << " lod_render_ms=" << sections[2]
                                << " trees_ms=" << sections[3]
                                << " flush_ms=" << sections[5]
                                << " gaps512=" << gaps << " gaps128=" << near
                                << " backlog=" << lod.backlog()
                                << " gen_queue=" << chunks.pendingGeneration()
                                << " gen_jobs=" << chunks.generationInFlight()
                                << " mesh_jobs=" << chunks.meshInFlight()
                                << " l0=" << lod.voxelSlabs(0)
                                << " l1=" << lod.voxelSlabs(1)
                                << " l2=" << lod.voxelSlabs(2) << '\n';
                        // Arrived: keep measuring until everything settled.
                        if (approach.state == 2 && lod.backlog() == 0 &&
                            !chunks.hasGenerationWork() && gaps == 0) {
                            const char* names[] = {"chunks",     "lod",
                                                   "lod_render", "trees",
                                                   "frame",      "flush"};
                            for (size_t i = 0; i < 6; ++i) {
                                std::vector<double> v;
                                for (const auto& t : approach.times)
                                    v.push_back(t[i]);
                                std::sort(v.begin(), v.end());
                                double sum = 0;
                                for (double x : v) sum += x;
                                std::cout
                                    << "approach_" << names[i]
                                    << " mean_ms=" << sum / v.size()
                                    << " p95_ms=" << v[size_t(v.size() * .95)]
                                    << " p99_ms=" << v[size_t(v.size() * .99)]
                                    << " max_ms=" << v.back() << '\n';
                            }
                            size_t over16 = 0, over33 = 0;
                            for (const auto& t : approach.times) {
                                over16 += t[4] > 16.7;
                                over33 += t[4] > 33.3;
                            }
                            std::cout
                                << "approach_done frames=" << approach.frames
                                << " frames_over_16ms=" << over16
                                << " frames_over_33ms=" << over33
                                << " gap_frames512=" << approach.gapFrames
                                << " gap_frames128=" << approach.gapFrames128
                                << " max_gaps512=" << approach.maxGaps
                                << " max_gaps128=" << approach.maxGaps128
                                << " black_frames=" << approach.blackFrames
                                << " max_black=" << approach.maxBlack << '\n';
                            // Ready to full light, under tall structures
                            // (wood 48+ tiles above the chunk) and elsewhere.
                            for (const bool tall : {false, true})
                                for (const bool shown : {false, true}) {
                                    const auto& after =
                                        shown ? approach.shownAfter
                                              : approach.litAfter;
                                    std::vector<int> v;
                                    size_t n = 0;
                                    for (const auto& [c, first] :
                                         approach.seenAt) {
                                        const int top =
                                            chunks.getStructureTopY(c.x, c.z);
                                        if ((top > int(c.y) * 16 + 48) != tall)
                                            continue;
                                        ++n;
                                        if (const auto it = after.find(c);
                                            it != after.end())
                                            v.push_back(it->second);
                                    }
                                    std::sort(v.begin(), v.end());
                                    std::cout << (shown ? "approach_shown"
                                                        : "approach_lit")
                                              << " tall=" << tall
                                              << " chunks=" << n
                                              << " unlit=" << n - v.size();
                                    if (!v.empty())
                                        std::cout
                                            << " p50_frames=" << v[v.size() / 2]
                                            << " p90_frames="
                                            << v[v.size() * 9 / 10]
                                            << " max_frames=" << v.back();
                                    std::cout << '\n';
                                }
                            size_t ready = 0;
                            chunks.forEachReady(
                                [&](const ChunkCoord&, Chunk&) { ++ready; });
                            std::cout << "approach_ready_chunks=" << ready
                                      << '\n';
                            // Fully lit tiles: sun 15 exactly where the map
                            // gives direct 15, never below its direct light.
                            size_t cells = 0, wrong = 0, unmapped = 0;
                            chunks.forEachReady([&](const ChunkCoord& c,
                                                    Chunk& chunk) {
                                if (!sunlight.isComplete(c)) return;
                                const auto t = skyMap.tile(c.x, c.z);
                                if (!t) {
                                    ++unmapped;
                                    return;
                                }
                                for (int z = 0; z < 16; ++z)
                                    for (int x = 0; x < 16; ++x)
                                        for (int y = 0; y < 16; ++y) {
                                            const int sun =
                                                chunk.tiles[z][y][x]
                                                    .lightLevel.sun_exposure;
                                            const int d = t->direct(
                                                sky::Tile::index(x, z),
                                                int(c.y) * 16 + y);
                                            ++cells;
                                            wrong += (sun == 15) != (d == 15) ||
                                                     sun < d;
                                        }
                            });
                            std::cout << "sky_check cells=" << cells
                                      << " wrong=" << wrong
                                      << " unmapped_chunks=" << unmapped
                                      << " columns=" << skyMap.builtCount()
                                      << '\n';
                            break;
                        }
                        settled = 0;  // no phase changes meanwhile
                    }
                }
                maxFrame = std::max(
                    maxFrame, std::chrono::duration<double, std::milli>(
                                  std::chrono::steady_clock::now() - frameStart)
                                  .count());
                if (settled >= 10 && seams && phase >= 1) {
                    // Sweep oblique views with sub-tile offsets: T-junction
                    // gaps depend on the projected position of each seam.
                    if (phase >= 12) break;
                    ++phase;
                    settled = 0;
                    camera.yaw = -.5f + (phase - 1) / 11.f;
                    camera.position.x += .37f;
                    camera.position.y += .23f;
                    camera.pitch = .1f + .02f * (phase % 3);
                }
                if (settled >= 10 && seams && phase == 0) {
                    ++phase;
                    settled = 0;
                    const int px = int(camera.position.x),
                              pz = int(camera.position.z);
                    int top = 0;
                    for (int z = pz + 6; z <= pz + 12; ++z)
                        for (int x = px - 20; x <= px + 20; ++x)
                            top = std::max(top, surface.height(x, z));
                    const int base = top + 1;
                    std::vector<EditRequest> wall;
                    for (int z = pz + 8; z <= pz + 9; ++z)
                        for (int y = base; y < base + 24; ++y)
                            for (int x = px - 20; x <= px + 20; ++x) {
                                // Rectangles of different sizes: greedy quads
                                // meet in T-junctions everywhere.
                                const bool second =
                                    ((x / 3) + (y / 2) + (x * y) % 5) % 3 == 0;
                                wall.push_back({{x, y, z},
                                                EditMode::Replace,
                                                uint8_t(second ? 2 : 1)});
                            }
                    editor.apply(wall);
                    camera.position = {px + .5f, float(base + 12), pz + 2.f};
                    camera.yaw = -.5f;
                    camera.pitch = .1f;
                    camera.distance = .5f;
                }
                if (cavern && settled >= 10) {
                    if (phase + 1 == int(cavernScene.route.size())) break;
                    ++phase;
                    settled = 0;
                }
                if (settled >= 10 && cliff) {
                    if (phase == 2) break;
                    ++phase;
                    settled = 0;
                    camera.position.x = lip.x + (phase == 1 ? 65. : 8.);
                    camera.position.y = lip.y + (phase == 1 ? 20. : 6.);
                }
                if (settled >= 10 && diffuse) {
                    if (phase == DiffuseScene::LastPhase) break;
                    ++phase;
                    settled = 0;
                }
                if (settled >= 10 && shapeLighting) {
                    if (phase == 3) break;
                    ++phase;
                    settled = 0;
                    const auto wall = TileShape::make(TileShapeProfile::Wall10);
                    const auto shape = phase == 1   ? TileShape{}
                                       : phase == 2 ? wall.rotated(3)
                                                    : wall;
                    if (editor.setBlock(wallPos(), 1, shape) !=
                        EditStatus::Applied)
                        result = 1;
                }
                if (settled >= 10 && lights) {
                    // Pixels differing from the baseline capture.
                    auto changedPixels = [&] {
                        size_t changed = 0;
                        for (size_t i = 0; i < lastPixels.size(); i += 4)
                            for (int c = 0; c < 3; ++c)
                                if (std::abs(int(lastPixels[i + c]) -
                                             int(boxBaseline[i + c])) > 6) {
                                    ++changed;
                                    break;
                                }
                        return changed;
                    };
                    if (phase == 1) {
                        // The brightest face neighbor: test_light.json may
                        // be a spotlight pointing any way.
                        int lit = 0;
                        for (const auto& p : lamps) {
                            int best = 0;
                            for (const auto& d :
                                 {std::array{1, 0, 0}, std::array{-1, 0, 0},
                                  std::array{0, 1, 0}, std::array{0, -1, 0},
                                  std::array{0, 0, 1}, std::array{0, 0, -1}})
                                if (const auto* t = chunks.tileAt(
                                        p.x + d[0], p.y + d[1], p.z + d[2]))
                                    best = std::max(
                                        best,
                                        int(t->lightLevel.artificial_light));
                            lit += best;
                        }
                        std::cout
                            << "lamps=" << lamps.size()
                            << " lamp_neighbor_light=" << lit
                            << " far_lights=" << lightRenderer.lightCount()
                            << " glares=" << lightRenderer.glareCount() << '\n';
                        if (lamps.empty() || lit == 0 ||
                            lightRenderer.lightCount() == 0)
                            result = 1;
                    }
                    if (phase == 1)
                        std::cout
                            << "glow_lights=" << lightRenderer.glowLights()
                            << '\n';
                    if (phase == 1 && lightRenderer.glowLights() < 40)
                        result = 1;
                    if (phase == 2) {
                        std::cout << "far_glares=" << lightRenderer.glareCount()
                                  << " registry=" << registry.size() << '\n';
                        if (lightRenderer.glareCount() == 0) result = 1;
                    }
                    if (phase == 4 || phase == 7) boxBaseline = lastPixels;
                    if (phase == 5) {
                        // An 8 km light walled in by a hollow box: shadows
                        // keep everything outside exactly as dark as without
                        // it, and hide its glare.
                        const size_t changed = changedPixels();
                        std::cout
                            << "boxed_light_changed_pixels=" << changed
                            << " shadowed=" << lightRenderer.shadowedCount()
                            << " shadow_faces="
                            << lightRenderer.shadows().facesRendered() << '\n';
                        if (changed > 200 || lightRenderer.shadowedCount() == 0)
                            result = 1;
                    }
                    if (phase == 6) {
                        const size_t changed = changedPixels();
                        const int slot = lightRenderer.shadows().slot(beaconId);
                        std::cout
                            << "over_budget_light_changed_pixels=" << changed
                            << " slot=" << slot << '\n';
                        if (changed > 200 || slot >= 0 ||
                            lightRenderer.shadowedCount() !=
                                int(shadowBudgetLights.size()))
                            result = 1;
                    }
                    if (phase == 8) {
                        // Control: without its walls the same light must
                        // visibly light the scene.
                        const size_t changed = changedPixels();
                        std::cout << "open_light_changed_pixels=" << changed
                                  << '\n';
                        // Far beyond the 15-block voxel light: a light
                        // shadowed by its own block changed ~59k pixels, the
                        // working light ~277k.
                        if (changed < 150000) result = 1;
                        break;
                    }
                    ++phase;
                    settled = 0;
                    const float fx = std::sin(camera.yaw),
                                fz = std::cos(camera.yaw);
                    auto expectApplied = [&](const auto& statuses) {
                        for (const auto status : statuses)
                            if (status != EditStatus::Applied &&
                                status != EditStatus::Unchanged) {
                                std::cerr << "lights: edit not applied\n";
                                result = 1;
                                return;
                            }
                    };
                    if (phase == 1) {
                        const auto& blocks = assets.getStorage<Block>();
                        const auto it =
                            blocks.indexByName.find("blocks.test_light");
                        if (it == blocks.indexByName.end()) {
                            std::cerr << "blocks.test_light missing\n";
                            result = 1;
                            break;
                        }
                        const uint8_t id = blocks.items[it->second].id;
                        // SINGLE_LAMP=1: one lamp, so it is always shadowed.
                        const bool single = std::getenv("SINGLE_LAMP");
                        for (int along : {-12, 0, 12})
                            for (int side : {-8, 8}) {
                                if (single && (along != 0 || side != 8))
                                    continue;
                                const int x = int(camera.position.x +
                                                  fx * along + fz * side);
                                const int z = int(camera.position.z +
                                                  fz * along - fx * side);
                                const char* lift = std::getenv("LAMP_HEIGHT");
                                const TilePos p{
                                    x,
                                    surface.height(x, z) + 1 +
                                        (lift ? std::atoi(lift) : 0),
                                    z};
                                if (editor.placeBlock(p, id) ==
                                    EditStatus::Applied) {
                                    lamps.push_back(p);
                                    // LAMP_BOX=1: wall the lamp in on five
                                    // faces, open toward -z.
                                    if (std::getenv("LAMP_BOX"))
                                        for (const auto& d :
                                             {std::array{1, 0, 0},
                                              std::array{-1, 0, 0},
                                              std::array{0, 1, 0},
                                              std::array{0, -1, 0},
                                              std::array{0, 0, 1},
                                              // LAMP_BOX=2: closed.
                                              std::string(std::getenv(
                                                  "LAMP_BOX")) == "2"
                                                  ? std::array{0, 0, -1}
                                                  : std::array{0, 0, 1}})
                                            editor.setBlock(
                                                {p.x + d[0], p.y + d[1],
                                                 p.z + d[2]},
                                                1);
                                }
                            }
                        skyState =
                            skyAtTime(0.0, world.genSettings.seed, world.shape);
                        lightRenderer.setSky(skyState);
                        home = camera;
                        // A "town": small warm entity lights beyond the voxel
                        // range, shown by the distant glow map and glare.
                        for (int i = 0; i < 40; ++i) {
                            const int tx = int(camera.position.x + fx * 150 +
                                               fz * ((i % 8) * 6 - 21));
                            const int tz = int(camera.position.z + fz * 150 -
                                               fx * ((i % 8) * 6 - 21)) +
                                           (i / 8) * 6;
                            LightSource torch;
                            torch.owner = LightSource::Owner::Entity;
                            torch.emission.radius = 12;
                            torch.emission.color = {1.f, .7f, .4f};
                            torch.position = {
                                tx + .5, surface.height(tx, tz) + 2.5, tz + .5};
                            registry.add(torch);
                        }
                    } else if (phase == 2) {
                        // High above, looking down at the lamps: their
                        // glare must show over the lit LOD terrain.
                        camera.position.x -= fx * 350;
                        camera.position.z -= fz * 350;
                        camera.position.y =
                            surface.height(int(camera.position.x),
                                           int(camera.position.z)) +
                            160;
                        camera.pitch = -.4f;
                    } else if (phase == 3) {
                        // Back home; its chunks reload before any edit.
                        camera = home;
                    } else if (phase == 4) {
                        // Remove the lamps, build a hollow limestone box
                        // (block 1) and capture it without a light.
                        std::vector<EditRequest> edits;
                        for (const auto& p : lamps)
                            edits.push_back({p, EditMode::Replace, 0});
                        const int x = int(home.position.x),
                                  z = int(home.position.z);
                        const int y = surface.height(x, z) + 1;
                        for (int dy = 0; dy < 5; ++dy)
                            for (int dz = -2; dz <= 2; ++dz)
                                for (int dx = -2; dx <= 2; ++dx) {
                                    const bool shell = std::abs(dx) == 2 ||
                                                       std::abs(dz) == 2 ||
                                                       dy == 0 || dy == 4;
                                    edits.push_back({{x + dx, y + dy, z + dz},
                                                     EditMode::Replace,
                                                     uint8_t(shell ? 1 : 0)});
                                }
                        expectApplied(editor.apply(edits));
                        boxLamp = {x, y + 2, z};
                    } else if (phase == 5) {
                        addBeacon();
                    } else if (phase == 6) {
                        // Fill every shadow slot with effectively dark
                        // lights closer to the eye than the boxed beacon.
                        registry.remove(beaconId);
                        const Vec3 eye = camera.eye();
                        const int budget =
                            LightShadows::Budgets[lightQuality].lights;
                        for (int i = 0; i < budget; ++i) {
                            LightSource filler;
                            filler.owner = LightSource::Owner::Entity;
                            filler.emission.radius = 8000;
                            filler.emission.intensity = 1e-6f;
                            filler.position = {eye.x, eye.y, eye.z};
                            shadowBudgetLights.push_back(registry.add(filler));
                        }
                        addBeacon();
                    } else if (phase == 7) {
                        // Remove the light, the walls and the roof (keep the
                        // floor) and capture the open scene without it.
                        registry.remove(beaconId);
                        for (const auto id : shadowBudgetLights)
                            registry.remove(id);
                        std::vector<EditRequest> open;
                        for (int dy = 1; dy < 5; ++dy)
                            for (int dz = -2; dz <= 2; ++dz)
                                for (int dx = -2; dx <= 2; ++dx)
                                    open.push_back(
                                        {{boxLamp.x + dx, boxLamp.y - 2 + dy,
                                          boxLamp.z + dz},
                                         EditMode::Replace,
                                         0});
                        expectApplied(editor.apply(open));
                    } else if (phase == 8) {
                        addBeacon();
                    }
                }
                if (settled >= 10 && molten) {
                    if (lod.eyeUnderwater()) result = 1;
                    if (phase == (moltenFar ? 1 : 2)) break;
                    ++phase;
                    settled = 0;
                    if (phase == 2) {
                        // Excavate a chamber below the pool and open its
                        // ceiling last. Use real ledger deliveries for the
                        // fall.
                        const int bed =
                            int(surface.moltenAt(summit, summit).bottom) - 1;
                        const bool steps = std::getenv("SMOKE_LAVA_STEPS");
                        std::vector<EditRequest> shaft;
                        for (int x = summit - 4; x <= summit + 4; ++x)
                            for (int z = summit - 7; z <= summit + 2; ++z)
                                for (int y = bed - 6; y < bed; ++y) {
                                    // Keep two ledges behind the camera's
                                    // sightline, with two-tile drops.
                                    if (steps && z >= summit &&
                                        x <= summit + 2 &&
                                        y <= bed - (x <= summit ? 3 : 5))
                                        continue;
                                    shaft.push_back(
                                        {{x, y, z}, EditMode::Remove});
                                }
                        shaft.push_back(
                            {{summit, bed, summit}, EditMode::Remove});
                        if (editor.apply(shaft).back() != EditStatus::Applied)
                            result = 1;
                        for (int step = 1; step <= (steps ? 24 : 10); ++step)
                            chunks.advanceLava(step, editor);
                        const auto spill = world.reservoirs->lava.surface();
                        if (spill.tops.empty()) result = 1;
                        std::cout << "spill_columns=" << spill.tops.size()
                                  << '\n';
                        camera = {{summit + .5, bed - 3.0, summit + .5},
                                  .14f,
                                  -.05f,
                                  5.5f};
                        continue;
                    }
                    skyState =
                        skyAtTime(0.0, world.genSettings.seed, world.shape);
                    lightRenderer.setSky(skyState);
                    continue;
                }
                if (settled >= 10 && river) {
                    std::cout << "river_phase=" << phase
                              << " underwater=" << lod.eyeUnderwater() << '\n';
                    if (phase == 4) {
                        if (std::abs(lod.eyeWaterline() - 2.f) > .12f)
                            result = 1;
                    } else if (lod.eyeUnderwater() !=
                               (phase == 3 || phase >= 5)) {
                        result = 1;
                    }
                    if (phase == 6) break;
                    ++phase;
                    settled = 0;
                    const auto& fall = river->falls.front();
                    if (phase == 1) {
                        riverFlight = 60;
                        camera.pitch = -.25f;
                        camera.distance = 55;
                    } else if (phase == 2) {
                        // Look up the landing channel while uploads catch up.
                        camera = {
                            {fall.landing.x + .5f, float(fall.landingY + 9),
                             fall.landing.y + .5f},
                            bx::kPiHalf,
                            -.25f,
                            45};
                        chunks.markAllDirty();
                    } else if (phase >= 5) {
                        // Submerged horizon and view through the sea surface.
                        int seaX = river->outlet.x - 48;
                        const int seaZ = river->outlet.y;
                        while (
                            seaX < river->outlet.x &&
                            (!surface.waterAt(seaX, seaZ).wet() ||
                             surface.groundBed(seaX, seaZ) > SEA_LEVEL_Y - 8))
                            ++seaX;
                        camera = {{seaX + .5f,
                                   surface.waterAt(seaX, seaZ).height() - 2.5,
                                   seaZ + .5f},
                                  bx::kPiHalf,
                                  phase == 5 ? 0.f : .78f,
                                  0};
                    } else if (phase == 4) {
                        camera.position.y =
                            surface.waterAt(fall.landing.x - 4, fall.landing.y)
                                .height();
                    } else {
                        camera = {{fall.landing.x - 3.5f,
                                   float(surface
                                             .waterAt(fall.landing.x - 4,
                                                      fall.landing.y)
                                             .surfaceY -
                                         2),
                                   fall.landing.y + .5f},
                                  bx::kPiHalf,
                                  0,
                                  .5f};
                    }
                }
                if (settled >= 10 && wrapScene) {
                    if (phase >= 1) break;
                    ++phase;
                    settled = 0;
                    // Past the seam, looking back across it.
                    if (wrapZ) {
                        camera.position.z = 24;
                        camera.yaw = bx::kPi;
                    } else {
                        camera.position.x = 24;
                        camera.yaw = -bx::kPiHalf;
                    }
                    camera.position.y = surface.height(int(camera.position.x),
                                                       int(camera.position.z)) +
                                        20;
                }
                if (settled >= 10 && structure) {
                    if (phase >= 2) break;
                    ++phase;
                    settled = 0;
                    if (phase == 1) {
                        // A 16x16 pit 8 deep, and a 3x3 pillar 40 tall with
                        // an 11x11 platform overhanging it.
                        const int px = int(camera.position.x) + 40,
                                  pz = int(camera.position.z) + 20;
                        const int base = surface.height(px, pz);
                        std::vector<EditRequest> requests;
                        for (int z = pz - 30; z < pz - 14; ++z)
                            for (int x = px - 30; x < px - 14; ++x)
                                for (int y = surface.height(x, z);
                                     y > surface.height(x, z) - 8; --y)
                                    requests.push_back(
                                        {{x, y, z}, EditMode::Remove});
                        for (int y = 0; y <= 40; ++y)
                            for (int z = pz - 1; z <= pz + 1; ++z)
                                for (int x = px - 1; x <= px + 1; ++x)
                                    if (base + y > surface.height(x, z))
                                        requests.push_back({{x, base + y, z},
                                                            EditMode::Replace,
                                                            1});
                        for (int z = pz - 5; z <= pz + 5; ++z)
                            for (int x = px - 5; x <= px + 5; ++x)
                                requests.push_back(
                                    {{x, base + 40, z}, EditMode::Replace, 1});
                        const auto statuses = editor.apply(requests);
                        std::cout
                            << "edits_applied="
                            << std::count(statuses.begin(), statuses.end(),
                                          EditStatus::Applied)
                            << "/" << statuses.size() << '\n';
                    } else {
                        // Look back at the edits from beyond the keep radius.
                        camera.position.x += 400;
                        camera.yaw = -bx::kPiHalf;
                        camera.position.y =
                            surface.height(int(camera.position.x),
                                           int(camera.position.z)) +
                            30;
                    }
                }
                if (savedWalk && frame >= WalkEnd && settled >= 60 &&
                    finishedSpacing == 1)
                    break;
                if (meadow && settled >= 10) {
                    if (phase == 2) break;
                    ++phase;
                    settled = 0;
                    camera.pitch = phase == 1 ? -.95f : -.3f;
                    camera.distance = phase == 1 ? 16 : 0;
                    if (phase == 2) {
                        camera.position.z -= 148;
                        camera.position.y += 46;
                    }
                    continue;
                }
                if (settled >= 10 && !weatherDistance) {
                    if (savedScene || weather) continue;
                    if (!travel || phase >= 2) break;
                    ++phase;
                    settled = 0;
                    if (walking) {
                        camera.position.x += phase == 1 ? 128 : -128;
                        // Force the other regression: uploaded meshes remain
                        // visible while their lighting/mesh revisions change.
                        chunks.markAllDirty();
                    } else {
                        camera.position.x += phase == 1 ? 512 : 4096;
                        camera.position.z += phase == 1 ? 128 : 2048;
                        camera.position.y =
                            surface.height(int(camera.position.x),
                                           int(camera.position.z)) +
                            30;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            if (!profileFrames.empty()) {
                std::sort(profileFrames.begin(), profileFrames.end());
                const auto stats = volumes.diffuseStats();
                std::cout << "diffuse_profile frames=" << profileFrames.size()
                          << " p50_ms="
                          << profileFrames[profileFrames.size() / 2]
                          << " p95_ms="
                          << profileFrames[profileFrames.size() * 95 / 100]
                          << " jobs=" << stats.completed
                          << " discarded=" << stats.discarded
                          << " worker_ms=" << stats.workerMs
                          << " longest_ms=" << stats.longestMs
                          << " peak_cache_bytes=" << peakDiffuseBytes
                          << " pages=" << volumes.pageCount()
                          << " surface_bytes="
                          << volumes.surfaceUploads() *
                                 sizeof(LightVolume::Volume)
                          << " surface_submit_ms=" << volumes.surfaceUploadMs()
                          << " maps=" << skyMap.occlusionVersion()
                          << " trace_ms=" << skyMap.diffuseWorkerMs()
                          << " map_submit_ms=" << mapUploadMs << '\n';
            }
            if (savedScene)
                std::cout << "perf_frames=" << cpuFrames.size()
                          << " peak_queue=" << peakBacklog
                          << " end_queue=" << lod.backlog()
                          << " cpu_p50_ms=" << pctl(cpuFrames, .50)
                          << " cpu_p95_ms=" << pctl(cpuFrames, .95)
                          << " lod_p95_ms=" << pctl(lodFrames, .95)
                          << " gpu_p50_ms=" << pctl(gpuFrames, .50)
                          << " gpu_p95_ms=" << pctl(gpuFrames, .95) << '\n';
            if (savedWalk) {
                std::cout << "walk_idle_pending_frames=" << longestIdleBacklog
                          << " terrain_pending=" << lod.terrainBacklog()
                          << " final_spacing=" << finishedSpacing
                          << " view_range=" << lod.visibleDistance()
                          << " gpu_budget_mib="
                          << terrainSettings.gpuBudget / (1u << 20) << '\n';
                if (longestIdleBacklog > 30 || lod.terrainBacklog() ||
                    finishedSpacing != 1)
                    result = 1;
            }
            if (weather && (!weatherMeasured ||
                            (weatherWalk && (phase != 2 || settled < 10))))
                result = 1;
            if (meadow &&
                (phase != 2 || settled < 10 ||
                 (streamGrass && (!steadyGrass || walkFrames != 320))))
                result = 1;
            if (flight && settled < 10) result = 1;
            if (weatherDistance && !flight &&
                (naturalWeather ? phase != 1 : phase != 2 || settled < 10))
                result = 1;
            if (molten && (phase != (moltenFar ? 1 : 2) || settled < 10))
                result = 1;
            if (riverScene &&
                (phase < 6 || settled < 10 || !capturedTransition))
                result = 1;
            if (cavern && (phase + 1 != int(cavernScene.route.size()) ||
                           settled < 10 || !cavernScene.log))
                result = 1;
            if (cliff && (phase < 2 || settled < 10)) result = 1;
            if (diffuse && (phase < DiffuseScene::LastPhase || settled < 10))
                result = 1;
            if (lights && (phase < 8 || settled < 10)) result = 1;
            if (shapes && (!shapesPlaced || settled < 10)) result = 1;
            if (natural && (naturalShapeCells == 0 || settled < 10)) result = 1;
            if (shapeLighting && phase < 3) result = 1;
            if (travel && (phase < 2 || settled < 10)) result = 1;
            if (structure &&
                (phase < 2 || edits.size() == 0 || lod.structureCount() == 0))
                result = 1;
            if (seams) {
                std::cout << "seam_pixels_total=" << seamPixels << '\n';
                if (phase < 12 || seamPixels) result = 1;
            }
            if (walking && (preservedChecks == 0 || detailRegressions != 0))
                result = 1;
        }
        renderer.flush();
        bgfx::destroy(sky.vbh);
        bgfx::destroy(sky.ibh);
        bgfx::destroy(framebuffer);
        bgfx::destroy(readback);
        bgfx::frame();
        bgfx::frame();
    }
    bgfx::frame();
    bgfx::frame();
    bgfx::shutdown();
    return result;
}
