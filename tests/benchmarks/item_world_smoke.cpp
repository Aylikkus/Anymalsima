// DEVICE TEST: Vulkan and a display session. Never registered with CTest.
// Run from the repository root: build/tests/item_world_smoke /tmp/item-smoke
#include <bx/math.h>

#include <chrono>
#include <filesystem>
#include <iostream>

#include "gettext_wrapper.hpp"
#include "platform.hpp"
#include "render/model_presentation.hpp"
#include "renderer.hpp"
#include "serialization/file_io.hpp"
#include "world/editing/terrain_edits.hpp"
#include "world/lighting/block_light_propagator.hpp"
#include "world/lighting/light_renderer.hpp"
#include "world/placeables/chunk_placement_terrain.hpp"
#include "world/placeables/construction.hpp"
#include "world/placeables/item_presentation.hpp"
#include "world/placeables/world_items.hpp"
#include "world/save/save_catalog.hpp"
#include "world/sky/day_night.hpp"
#include "world/sky/sky_height_map.hpp"
#include "world_fixture.hpp"

namespace {

using namespace anym;
using namespace anym::placeables;
using Clock = std::chrono::steady_clock;

std::shared_ptr<const render::ModelAsset> animatedModel(
    const render::ModelAsset& original) {
    auto model = std::make_shared<render::ModelAsset>(original);
    animation::SkeletonDefinition rig;
    rig.joints = {{"root", -1, {}}, {"hand_right", 0, {}}};
    model->skeleton = animation::SkeletonAsset::build(rig);
    for (auto& v : model->vertices) {
        v.joints[0] = v.position.y > original.render_bounds.center().y ? 1 : 0;
        v.weights[0] = 1.f;
    }
    animation::AnimationClipDefinition clip;
    clip.name = "Smoke bend";
    clip.tracks.resize(2);
    clip.tracks[1].rotations = {
        {0, {}}, {.5f, {0, 0, .38268343f, .92387953f}}, {1, {}}};
    auto built = animation::AnimationClipAsset::build(model->skeleton, clip);
    CHECK(built);
    model->animations = {{clip.name, std::move(built), nullptr}};
    return model;
}

void run(Renderer& renderer, Platform& platform, const SaveSlot& slot) {
    test::SunlightFixture scene;
    scene.world.width = scene.world.height = 1;
    scene.world.generatorVersion = WorldWrap::ZWrapGeneratorVersion;
    constexpr int y = test::SunlightFixture::BASE_Y;
    for (unsigned z : {0u, 7u}) {
        for (unsigned x : {0u, 7u}) {
            auto& chunk = scene.load({x, 0, z}, 15);
            for (unsigned row = 0; row < Chunk::SIZE_Z; ++row)
                for (unsigned col = 0; col < Chunk::SIZE_X; ++col)
                    chunk.setCell(BlockLightPropagator::index(col, 1, row),
                                  Tile{.block_id = 1});
            if (x == 0 && z == 0)
                chunk.setCell(BlockLightPropagator::index(3, 3, 1),
                              Tile{.block_id = 1});
        }
    }
    LightSourceRegistry lights;
    const auto& blocks = scene.assets.getStorage<Block>();
    TerrainEdits edits;
    SkyHeightMap sky(scene.chunks, edits, blocks, scene.pool);
    BlockLightPropagator blockLight(scene.chunks, blocks, scene.pool, &lights);
    LightRenderer lighting(renderer, 1);
    WorldItems items(slot, scene.world.wrap());
    CHECK(items.placed.records().empty());
    ItemPresentation presentation(renderer, scene.chunks, blockLight, sky);

    ChunkPlacementTerrain terrain(scene.chunks);
    const auto place = [&](std::string key, PlacementSurface surface) {
        const auto* definition = items.definitions.find(key);
        CHECK(definition && definition->valid);
        const auto pose = alignToSurface(*definition, surface, 0);
        CHECK(pose);
        PlacementRequest request{.definition = key, .pose = *pose};
        const auto preview =
            previewNewPlacement(items.placed, terrain, request);
        if (!preview) throw std::runtime_error(key + ": " + preview.reason);
        const auto instance = items.instances.createItem(key);
        CHECK(instance);
        const auto placed =
            placeInstance(items.placed, terrain, {key, instance, *pose});
        if (!placed) throw std::runtime_error(key + ": " + placed.reason);
        return placed.placement.id;
    };

    const auto table = place("core:table", {.point = {0, y + 2., 0}});
    const auto book = place("core:book", {.point = {2., y + 2., 1.5}});
    const auto wallLamp = place(
        "core:wall_lamp", {.point = {3.5, y + 3.5, 2}, .normal = {0, 0, 1}});
    const auto lamp = items.definitions.modelRef("core:wall_lamp");
    CHECK(lamp);
    const auto tool = items.definitions.modelRef("core:iron_axe");
    CHECK(tool);
    const auto skinned = animatedModel(*tool);
    animation::Pose skeleton(skinned->skeleton);
    CHECK(skeleton.sample(*skinned->animations.front().clip, .5f));
    const auto hand =
        render::modelAttachment(&skeleton, "hand_right", {{.28f, 0, 0}}, {});
    CHECK(hand && hand->translation.y > 0);

    LightSource far;
    far.owner = LightSource::Owner::Entity;
    far.emission.radius = 52;
    far.emission.color = {1.f, .72f, .48f};
    far.position = {127, y + 5., 126};
    const auto keyLight = lights.add(far);
    items.publish(scene.chunks, lights, lighting.shadows());
    const FreePose heldLamp{{1, y + 3., 1}};
    items.trackHeldLight(lights, "core:wall_lamp", heldLamp, {1, 1, 1});
    CHECK(items.emitter(wallLamp));
    CHECK(lights.entityCount() == 3);
    items.trackHeldLight(lights, "core:wall_lamp", {{127, y + 3., 127}},
                         {1, 1, 1});
    bool moved = false;
    lights.forEachEntity([&](auto id, const LightSource& source) {
        if (id != keyLight && id != items.emitter(wallLamp))
            moved = source.position[0] > 126;
    });
    CHECK(moved);
    const auto relight = [&] {
        for (int pass = 0; pass < 32; ++pass) {
            blockLight.update();
            scene.wait();
            if (blockLight.isIdle()) return;
        }
        CHECK(blockLight.isIdle());
    };
    relight();

    const std::string floorShader = "color";
    constexpr PosVertex floorVertices[] = {
        {-8, 0, -8}, {8, 0, -8}, {8, 0, 8}, {-8, 0, 8}};
    constexpr uint16_t floorIndices[] = {0, 1, 2, 0, 2, 3};
    MeshHandle floorMesh;
    floorMesh.initStatic(&renderer, floorVertices, 4, floorIndices, 6, true);
    ShaderProperty floorColor;
    floorColor.initVec4("u_color", {.20f, .21f, .22f, 1.f});
    ShaderProperty eye, water;
    eye.initVec4("u_world_eye", {});
    water.initVec4("u_world_water", {});
    RenderTarget target;
    InputSystem input;
    auto peak = ItemPresentationStats{};
    double warmFrameMs = 0, warmGpuMs = 0;
    int warmFrames = 0, gpuSamples = 0;
    bool recast = false;
    std::array<float, 16> beforeWrap{};
    uint32_t nearTableIndices = 0, farTableIndices = 0;
    const auto output = (slot.directory / "items").string();

    for (int i = 0; i < 32; ++i) {
        const auto start = Clock::now();
        if (i == 20) {
            const auto item = items.placed.find(book)->item;
            items.support.removePlaced(book, terrain);
            items.instances.removeItem(item);
            items.trackHeldLight(lights, {}, {}, {1, 1, 1});
            items.publish(scene.chunks, lights, lighting.shadows());
            CHECK(lights.entityCount() == 2);
            relight();
        }
        if (i == 23) {
            const auto item = items.placed.find(wallLamp)->item;
            items.support.removePlaced(wallLamp, terrain);
            items.instances.removeItem(item);
            items.publish(scene.chunks, lights, lighting.shadows());
            CHECK(lights.entityCount() == 1);
            relight();
        }
        Camera camera;
        const double seam = i < 12 ? 127.8 : -.2;
        camera.position = {seam, y + 2.4, seam};
        camera.distance = i >= 26 ? 45.f : 4.2f;
        camera.nearPlane = .08f;
        camera.pitch = -.46f;
        camera.yaw = .37f;
        camera.viewDistance = 256;
        camera.sky = skyAtTime(.5, 1);
        renderer.setCamera(camera);

        platform.pollEvents(input);
        renderer.beginFrame();
        float vp[16];
        bx::mtxMul(vp, renderer.getViewMatrix(), renderer.getProjMatrix());
        const auto frustum = Frustum::fromViewProj(vp);
        const auto cameraEye = camera.eyeD();
        const auto wrap = scene.world.wrap();
        eye.setVec4(surfaceEye(cameraEye, camera.viewDistance));
        target.drawVertexBuffer(
            floorMesh.get(), &floorShader, {&floorColor}, true,
            relativeTransform(cameraEye, wrap.imageX(0, cameraEye.x), y + 2.,
                              wrap.imageZ(0, cameraEye.z)),
            DrawLayer::GAME);
        const double time = i * .05;
        lighting.setSky(camera.sky);
        lighting.update(lights, camera, scene.world.topology(), time);
        presentation.begin(time, eye, water, lighting);
        size_t sunDraws = 0, lampDraws = 0;
        lighting.renderShadows(
            target,
            [&](auto& t, const auto& face) {
                const auto before = presentation.stats().shadowDraws;
                for (const auto* record : items.placed.records())
                    presentation.shadow(
                        t, face, items.definitions.modelRef(record->definition),
                        resolvedPose(record->pose));
                (face.sunTexel > 0 ? sunDraws : lampDraws) +=
                    presentation.stats().shadowDraws - before;
            },
            time);
        if (i == 12) CHECK(sunDraws > 0);
        const auto draw = [&](const auto& model, FreePose pose,
                              float ghost = 0) {
            presentation.draw(target, camera, frustum,
                              platform.getWindowSize().y, model, pose, ghost);
        };
        for (const auto* record : items.placed.records()) {
            const size_t first = target.commands.size();
            draw(items.definitions.modelRef(record->definition),
                 resolvedPose(record->pose));
            if (record->id != table) continue;
            if (i == 11 || i == 12) {
                CHECK(target.commands.size() > first);
                const auto& command =
                    std::get<DrawVertexBufferCmd>(target.commands[first].data);
                if (i == 11) beforeWrap = command.transform;
                if (i == 12) {
                    for (size_t k = 0; k < beforeWrap.size(); ++k)
                        CHECK(std::abs(beforeWrap[k] - command.transform[k]) <
                              1e-4);
                }
            }
            if (i == 12 || i == 28) {
                auto& count = i == 12 ? nearTableIndices : farTableIndices;
                for (size_t draw = first; draw < target.commands.size(); ++draw)
                    count += std::get<DrawVertexBufferCmd>(
                                 target.commands[draw].data)
                                 .indexCount;
            }
        }
        const Vec3d skinnedOrigin{-.8, y + 2.7, 1.2};
        draw(skinned, {skinnedOrigin});
        CHECK(skeleton.sample(*skinned->animations.front().clip,
                              float(std::fmod(time, 1.0))));
        const auto attachment = render::modelAttachment(&skeleton, "hand_right",
                                                        {{.28f, .15f, 0}}, {});
        CHECK(attachment);
        const auto& q = attachment->rotation;
        draw(lamp,
             {skinnedOrigin + attachment->translation, {q.x, q.y, q.z, q.w}});
        draw(lamp, {{1.5, y + 2.8, -.6}}, i < 16 ? 1.f : -1.f);
        renderer.draw(target);
        if (i == 12)
            bgfx::requestScreenShot(BGFX_INVALID_HANDLE, output.c_str());
        renderer.endFrame();
        target.clear();
        const auto stats = presentation.stats();
        peak.draws = std::max(peak.draws, stats.draws);
        peak.shadowDraws = std::max(peak.shadowDraws, stats.shadowDraws);
        peak.meshBytes = std::max(peak.meshBytes, stats.meshBytes);
        peak.models = std::max(peak.models, stats.models);
        peak.submissionMs = std::max(peak.submissionMs, stats.submissionMs);
        recast |= i == 20 && lampDraws > 0;
        // Measure steady near-view frames after uploads and before capture.
        if (i >= 5 && i < 12) {
            warmFrameMs +=
                std::chrono::duration<double, std::milli>(Clock::now() - start)
                    .count();
            ++warmFrames;
            const auto* gpu = bgfx::getStats();
            if (gpu && gpu->gpuTimeEnd > gpu->gpuTimeBegin &&
                gpu->gpuTimerFreq) {
                warmGpuMs += 1000. *
                             double(gpu->gpuTimeEnd - gpu->gpuTimeBegin) /
                             double(gpu->gpuTimerFreq);
                ++gpuSamples;
            }
        }
    }
    CHECK(peak.draws >= 4 && peak.shadowDraws > 0 && recast);
    CHECK(peak.models == 4);
    CHECK(farTableIndices > 0 && farTableIndices < nearTableIndices);
    CHECK(items.placed.find(table));
    items.save(slot);
    WorldItems reloaded(slot, scene.world.wrap());
    CHECK(reloaded.placed.find(table) && !reloaded.placed.find(book));
    std::cout << "Peak item draws " << peak.draws << ", shadow draws "
              << peak.shadowDraws << ", cached models " << peak.models
              << ", GPU mesh bytes " << peak.meshBytes << ", import "
              << items.importMs << " ms, peak item submission "
              << peak.submissionMs << " ms, warm CPU frame "
              << warmFrameMs / warmFrames << " ms";
    if (gpuSamples)
        std::cout << ", warm GPU frame " << warmGpuMs / gpuSamples << " ms";
    std::cout << '\n';
}
}  // namespace

int main(int argc, char** argv) try {
    if (argc != 2 || std::filesystem::exists(argv[1])) {
        std::cerr << "Pass a new output directory for this smoke scene.\n";
        return 2;
    }
    const SaveSlot slot{argv[1], {}};
    std::filesystem::create_directories(slot.directory);
    i18n::init("assets/i18n");
    Platform platform(960, 540);
    Renderer renderer(platform);
    renderer.getResources().loadFromJson(
        FileIO::readJson("assets/definitions.json"));
    run(renderer, platform, slot);
    renderer.clear();
    platform.close();
} catch (const std::exception& e) {
    std::cerr << "Item smoke failed: " << e.what() << '\n';
    return 1;
}
