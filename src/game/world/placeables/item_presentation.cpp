#include "world/placeables/item_presentation.hpp"

#include <chrono>
#include <deque>
#include <unordered_map>

#include "core/profiling.hpp"
#include "render/model_image.hpp"
#include "render/model_presentation.hpp"
#include "world/flora/foliage_light.hpp"
#include "world/lighting/light_renderer.hpp"
#include "world/lighting/light_shadow_math.hpp"

namespace anym::placeables {
namespace {

using namespace anym::render;
using Clock = std::chrono::steady_clock;

const std::string ItemShader = "world_item";
const std::string ShadowShader = "world_item_shadow";

struct Vertex {
    Vec3 position, normal, tangent;
    float u, v;

    static void layout(bgfx::VertexLayout& result) {
        result.begin()
            .add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float)
            .add(bgfx::Attrib::Normal, 3, bgfx::AttribType::Float)
            .add(bgfx::Attrib::Tangent, 3, bgfx::AttribType::Float)
            .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
            .end();
    }
};

struct Material {
    ShaderProperty base, normal, emissive, color, params, glow;
    ModelAlphaMode alpha = ModelAlphaMode::Opaque;
    bool doubleSided = false;
};

struct GpuModel {
    IRenderer& renderer;
    std::shared_ptr<const ModelAsset> asset;
    StaticMesh mesh{BGFX_INVALID_HANDLE, BGFX_INVALID_HANDLE};
    bgfx::DynamicVertexBufferHandle animated = BGFX_INVALID_HANDLE;
    std::vector<uint32_t> lodOffsets;
    std::vector<bgfx::TextureHandle> images;
    std::deque<Material> materials;
    std::unique_ptr<animation::Pose> pose;
    std::vector<animation::Transform> rest;
    double lastAnimation = -1;

    GpuModel(IRenderer& renderer, std::shared_ptr<const ModelAsset> asset)
        : renderer(renderer), asset(std::move(asset)) {}

    ~GpuModel() {
        renderer.scheduleDelete(mesh);
        DynamicMesh dynamic;
        dynamic.vbh = animated;
        renderer.scheduleDelete(dynamic);
        for (auto handle : images)
            if (bgfx::isValid(handle)) bgfx::destroy(handle);
    }

    void update(double seconds) {
        if (!pose || seconds == lastAnimation || !bgfx::isValid(animated))
            return;
        lastAnimation = seconds;
        const auto& clip = *asset->animations.front().clip;
        pose->sample(
            clip, float(std::fmod(seconds, clip.duration()) / clip.duration()));
        const auto& joints = pose->modelTransforms();
        std::vector<Vertex> vertices;
        vertices.reserve(asset->vertices.size());
        for (const auto& vertex : asset->vertices) {
            const auto skinned = skinModelVertex(vertex, rest, joints);
            vertices.push_back({skinned.position, skinned.normal,
                                skinned.tangent, skinned.u, skinned.v});
        }
        bgfx::update(animated, 0,
                     bgfx::copy(vertices.data(),
                                uint32_t(vertices.size() * sizeof(Vertex))));
    }
};

struct ViewPose {
    std::array<float, 16> matrix;
    AABB bounds;
    Vec3d center;
};

Rotation multiplyRotation(const Rotation& a, const Rotation& b) {
    return normalizedRotation({a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
                               a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                               a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
                               a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z});
}

ViewPose relativePose(const ModelAsset& model, const FreePose& pose,
                      const SurfaceTopology& topology, Vec3d reference,
                      Vec3 scale) {
    const auto centerInModel = model.render_bounds.center();
    const Vec3d scaledCenter{centerInModel.x * scale.x,
                             centerInModel.y * scale.y,
                             centerInModel.z * scale.z};
    const Vec3d canonicalCenter =
        pose.position + rotatePoint(pose.rotation, scaledCenter);
    // A Rotate180 image turns the whole object about Y; the model is placed
    // at the image of its canonical centre.
    Rotation rotation = pose.rotation;
    Vec3d imageCenter;
    if (topology.isSphere()) {
        const PointImage image = topology.nearestPointImage(
            canonicalCenter.x, canonicalCenter.z, reference.x, reference.z);
        imageCenter = {image.x, canonicalCenter.y, image.z};
        if (image.turn == SurfaceTurn::Rotate180)
            rotation = multiplyRotation(yawRotation(2), rotation);
    } else {
        const WorldWrap wrap = topology.wrap();
        imageCenter = {wrap.imageX(canonicalCenter.x, reference.x),
                       canonicalCenter.y,
                       wrap.imageZ(canonicalCenter.z, reference.z)};
    }
    const Vec3d localCenter = rotatePoint(rotation, scaledCenter);
    const Vec3d origin{imageCenter.x - localCenter.x,
                       imageCenter.y - localCenter.y,
                       imageCenter.z - localCenter.z};
    auto matrix = relativeTransform(reference, origin.x, origin.y, origin.z);
    const std::array<Vec3d, 3> axes{
        {{scale.x, 0, 0}, {0, scale.y, 0}, {0, 0, scale.z}}};
    for (size_t axis = 0; axis < axes.size(); ++axis) {
        const auto rotated = rotatePoint(rotation, axes[axis]);
        matrix[4 * axis] = float(rotated.x);
        matrix[4 * axis + 1] = float(rotated.y);
        matrix[4 * axis + 2] = float(rotated.z);
    }
    const Vec3d relativeCenter = origin + localCenter - reference;
    const auto size = model.render_bounds.extent();
    const Vec3d extent{size.x * scale.x * .5, size.y * scale.y * .5,
                       size.z * scale.z * .5};
    // A bounding sphere also covers changes in orientation and tiny flat
    // meshes. Animated clips use extra room for limbs outside the bind pose.
    const double radius = std::sqrt(extent.x * extent.x + extent.y * extent.y +
                                    extent.z * extent.z) *
                          (model.skinned() ? 2 : 1);
    return {
        matrix,
        {float(relativeCenter.x - radius), float(relativeCenter.y - radius),
         float(relativeCenter.z - radius), float(relativeCenter.x + radius),
         float(relativeCenter.y + radius), float(relativeCenter.z + radius)},
        relativeCenter};
}

bgfx::TextureHandle upload(const ModelImage& image) {
    const auto rgba = modelImageRgba(image);
    if (rgba.empty() || image.width > UINT16_MAX || image.height > UINT16_MAX)
        return BGFX_INVALID_HANDLE;
    return bgfx::createTexture2D(
        uint16_t(image.width), uint16_t(image.height), false, 1,
        bgfx::TextureFormat::RGBA8, BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP,
        bgfx::copy(rgba.data(), uint32_t(rgba.size())));
}

using Probe = std::array<float, 5>;  // sky, block level, Co, Cg, diffuse
struct ProbeSample {
    Probe light{};
    float voxelCoverage = 0;
};

}  // namespace

struct ItemPresentation::Impl {
    IRenderer& renderer;
    ChunkManager& chunks;
    const BlockLightPropagator& blockLight;
    const SkyHeightMap& sky;
    bgfx::TextureHandle white = BGFX_INVALID_HANDLE;
    std::unordered_map<const ModelAsset*, std::unique_ptr<GpuModel>> gpu;
    using Cells = std::unordered_map<int, Probe>;
    std::unordered_map<ChunkCoord, Cells> voxelProbes;
    Signal<const ChunkCoord&>::Connection changed, ready, removed;
    std::deque<ShaderProperty> drawUniforms;
    size_t uniformCursor = 0;
    std::vector<ShaderProperty*> worldUniforms;
    ItemPresentationStats stats;
    double seconds = 0;
    uint64_t skyVersion = 0;

    Impl(IRenderer& renderer, ChunkManager& chunks,
         const BlockLightPropagator& blockLight, const SkyHeightMap& sky)
        : renderer(renderer), chunks(chunks), blockLight(blockLight), sky(sky) {
        const uint32_t pixel = 0xffffffff;
        white =
            bgfx::createTexture2D(1, 1, false, 1, bgfx::TextureFormat::RGBA8, 0,
                                  bgfx::copy(&pixel, sizeof(pixel)));
        const auto invalidate = [this](const ChunkCoord& chunk) {
            voxelProbes.erase(chunk);
        };
        changed = chunks.lightChanged.connect(invalidate);
        ready = chunks.becameReady.connect(invalidate);
        removed = chunks.removed.connect(invalidate);
    }

    ~Impl() {
        chunks.lightChanged.disconnect(changed);
        chunks.becameReady.disconnect(ready);
        chunks.removed.disconnect(removed);
        gpu.clear();
        if (bgfx::isValid(white)) bgfx::destroy(white);
    }

    GpuModel& mesh(const std::shared_ptr<const ModelAsset>& model) {
        const auto& asset = *model;
        auto& entry = gpu[model.get()];
        if (entry) return *entry;

        entry = std::make_unique<GpuModel>(renderer, model);
        auto& result = *entry;
        bgfx::VertexLayout layout;
        Vertex::layout(layout);
        std::vector<Vertex> vertices;
        vertices.reserve(asset.vertices.size());
        for (const auto& v : asset.vertices)
            vertices.push_back({v.position, v.normal, v.tangent, v.u, v.v});
        const uint32_t vertexBytes = uint32_t(vertices.size() * sizeof(Vertex));
        if (asset.skinned() && !asset.animations.empty()) {
            result.pose = std::make_unique<animation::Pose>(asset.skeleton);
            result.rest = result.pose->modelTransforms();
            result.animated = bgfx::createDynamicVertexBuffer(
                bgfx::copy(vertices.data(), vertexBytes), layout);
        }
        if (!bgfx::isValid(result.animated))
            result.mesh.vbh = bgfx::createVertexBuffer(
                bgfx::copy(vertices.data(), vertexBytes), layout);
        std::vector<uint32_t> indices;
        for (const auto& lod : asset.lods) {
            result.lodOffsets.push_back(uint32_t(indices.size()));
            indices.insert(indices.end(), lod.indices.begin(),
                           lod.indices.end());
        }
        const uint32_t indexBytes = uint32_t(indices.size() * sizeof(uint32_t));
        result.mesh.ibh = bgfx::createIndexBuffer(
            bgfx::copy(indices.data(), indexBytes), BGFX_BUFFER_INDEX32);
        for (const auto& image : asset.images)
            result.images.push_back(upload(image));
        const auto texture = [&](int image) {
            if (image >= 0 && size_t(image) < result.images.size() &&
                bgfx::isValid(result.images[image]))
                return result.images[image];
            return white;
        };
        for (const auto& source : asset.materials) {
            auto& material = result.materials.emplace_back();
            material.base.initTexture("u_item_base", 0,
                                      texture(source.base_color_image));
            material.normal.initTexture("u_item_normal", 1,
                                        texture(source.normal_image));
            material.emissive.initTexture("u_item_emissive", 2,
                                          texture(source.emissive_image));
            material.color.initVec4("u_item_color", source.base_color);
            material.glow.initVec4("u_item_glow",
                                   {source.emissive[0], source.emissive[1],
                                    source.emissive[2], 0});
            material.params.initVec4(
                "u_item_material",
                {float(source.alpha_mode), source.alpha_cutoff,
                 texture(source.normal_image).idx != white.idx ? 1.f : 0.f, 0});
            material.alpha = source.alpha_mode;
            material.doubleSided = source.double_sided;
        }
        stats.meshBytes += vertexBytes + indexBytes;
        stats.models = gpu.size();
        return result;
    }

    ProbeSample voxel(int x, int y, int z) {
        const auto wrap = chunks.wrap();
        x = int(wrap.wrapTile(x));
        z = int(wrap.wrapTileZ(z));
        if (x < 0 || y < 0 || z < 0) return {{1, 0, .502f, .502f, 0}, 0};
        const ChunkCoord coord{unsigned(x / Chunk::SIZE_X),
                               unsigned(y / Chunk::SIZE_Y),
                               unsigned(z / Chunk::SIZE_Z)};
        const int index = BlockLightPropagator::index(
            x % Chunk::SIZE_X, y % Chunk::SIZE_Y, z % Chunk::SIZE_Z);
        if (const auto cached = voxelProbes.find(coord);
            cached != voxelProbes.end()) {
            const auto found = cached->second.find(index);
            if (found != cached->second.end()) return {found->second, 1};
        }
        const auto* tile = chunks.tileAt(x, y, z);
        const auto skySample = foliage_light::sampleSky(chunks, &sky, x, y, z);
        if (!tile)
            return {{skySample.direct, 0, .502f, .502f, skySample.diffuse}, 0};
        auto& cells = voxelProbes[coord];
        const auto chroma = foliage_light::at(chunks, &blockLight, x, y, z);
        const Probe light{tile->lightLevel.sun_exposure / 15.f,
                          tile->lightLevel.artificial_light / 15.f,
                          chroma[0] / 255.f, chroma[1] / 255.f,
                          skySample.diffuse};
        cells.emplace(index, light);
        return {light, 1};
    }

    ProbeSample sample(Vec3d point) {
        point = point - Vec3d{.5, .5, .5};
        const int x = int(std::floor(point.x)), y = int(std::floor(point.y)),
                  z = int(std::floor(point.z));
        const float fx = float(point.x - x), fy = float(point.y - y),
                    fz = float(point.z - z);
        ProbeSample sum{};
        for (int dz = 0; dz < 2; ++dz)
            for (int dy = 0; dy < 2; ++dy)
                for (int dx = 0; dx < 2; ++dx) {
                    const float weight = (dx ? fx : 1 - fx) *
                                         (dy ? fy : 1 - fy) *
                                         (dz ? fz : 1 - fz);
                    if (weight <= 0) continue;
                    const auto value = voxel(x + dx, y + dy, z + dz);
                    for (size_t i = 0; i < sum.light.size(); ++i)
                        sum.light[i] += weight * value.light[i];
                    sum.voxelCoverage += weight * value.voxelCoverage;
                }
        return sum;
    }

    ShaderProperty* lighting(const ModelAsset& model, const FreePose& pose,
                             float ghost, Vec3 scale,
                             std::span<const Vec3d> authored) {
        if (uniformCursor == drawUniforms.size())
            drawUniforms.emplace_back().initVec4Array("u_item_probes", 20);
        auto& property = drawUniforms[uniformCursor++];
        std::array<float, 20 * 4> data{};
        const auto writeRaw = [&](size_t index, std::array<float, 4> value) {
            std::copy(value.begin(), value.end(), data.begin() + 4 * index);
        };
        const auto writeProbe = [&](size_t index, const Probe& value) {
            for (size_t c = 0; c < 4; ++c) data[index * 4 + c] = value[c];
            data[(18 + index / 4) * 4 + index % 4] = value[4];
        };
        const auto& b = model.render_bounds;
        const double span = std::max({b.extentX(), b.extentY(), b.extentZ()});
        const size_t custom = std::min<size_t>(authored.size(), 8);
        const bool corners = custom == 0 && span > 1;
        const size_t count = custom ? custom : (corners ? 8 : 1);
        writeRaw(8, {float(b.min.x), float(b.min.y), float(b.min.z), ghost});
        writeRaw(9, {float(1 / std::max(.001, b.extentX())),
                     float(1 / std::max(.001, b.extentY())),
                     float(1 / std::max(.001, b.extentZ())),
                     custom ? float(custom + 1) : (corners ? 1.f : 0.f)});
        if (ghost == 0) {
            for (size_t i = 0; i < count; ++i) {
                Vec3d local = b.center();
                local.y = b.max.y + .10;
                if (custom)
                    local = authored[i];
                else if (corners)
                    local = {i & 1 ? b.max.x : b.min.x,
                             i & 2 ? b.max.y : b.min.y,
                             i & 4 ? b.max.z : b.min.z};
                const auto probe =
                    sample(pose.position +
                           rotatePoint(pose.rotation,
                                       {local.x * scale.x, local.y * scale.y,
                                        local.z * scale.z}));
                writeProbe(i, probe.light);
                writeRaw(10 + i, {float(local.x), float(local.y),
                                  float(local.z), probe.voxelCoverage});
            }
        }
        property.setVec4Array(data.data(), data.size() / 4);
        return &property;
    }

    void submit(RenderTarget& target, GpuModel& gpuModel, size_t lod,
                const ViewPose& view,
                const std::vector<ShaderProperty*>& uniforms,
                const LightShadows::Face* face, float ghost) {
        if (!bgfx::isValid(gpuModel.mesh.ibh) ||
            (!bgfx::isValid(gpuModel.mesh.vbh) &&
             !bgfx::isValid(gpuModel.animated)))
            return;
        gpuModel.update(seconds);
        for (const auto& range : gpuModel.asset->lods[lod].submeshes) {
            auto& material = gpuModel.materials[range.material];
            auto properties = uniforms;
            properties.insert(
                properties.end(),
                {&material.base, &material.color, &material.params});
            if (!face)
                properties.insert(
                    properties.end(),
                    {&material.normal, &material.emissive, &material.glow});
            const bool translucent =
                ghost != 0 || material.alpha == ModelAlphaMode::Blend;
            // Animated meshes use the same static index buffer and range.
            DrawVertexBufferCmd cmd{
                gpuModel.mesh,
                face ? &ShadowShader : &ItemShader,
                std::move(properties),
                true,
                view.matrix,
                face ? DrawLayer::SHADOW
                     : (translucent ? DrawLayer::GAME_TRANSLUCENT
                                    : DrawLayer::GAME)};
            cmd.vertexOverride = gpuModel.animated;
            cmd.firstIndex = gpuModel.lodOffsets[lod] + range.first_index;
            cmd.indexCount = range.index_count;
            // Imported winding faces clockwise in the left-handed world view.
            if (!material.doubleSided) cmd.stateSet = BGFX_STATE_CULL_CCW;
            if (translucent)
                cmd.sortDepth = uint32_t(
                    std::min(1e8, std::sqrt(view.center.x * view.center.x +
                                            view.center.y * view.center.y +
                                            view.center.z * view.center.z) *
                                      1024));
            if (face) {
                cmd.view = face->view;
                ++stats.shadowDraws;
            } else {
                ++stats.draws;
            }
            target.drawMesh(std::move(cmd));
        }
    }
};

ItemPresentation::ItemPresentation(IRenderer& renderer, ChunkManager& chunks,
                                   const BlockLightPropagator& blockLight,
                                   const SkyHeightMap& sky)
    : impl(std::make_unique<Impl>(renderer, chunks, blockLight, sky)) {}

ItemPresentation::~ItemPresentation() = default;

void ItemPresentation::begin(double seconds, ShaderProperty& eye,
                             ShaderProperty& water, LightRenderer& lights) {
    impl->seconds = seconds;
    impl->uniformCursor = 0;
    if (impl->sky.occlusionVersion() != impl->skyVersion) {
        impl->skyVersion = impl->sky.occlusionVersion();
        impl->voxelProbes.clear();
    }
    impl->stats.draws = impl->stats.shadowDraws = 0;
    impl->stats.submissionMs = 0;
    impl->worldUniforms = {&eye, &water};
    lights.appendUniforms(impl->worldUniforms, LightRenderer::Program::Block);
}

void ItemPresentation::draw(RenderTarget& target, const Camera& camera,
                            const Frustum& frustum, float viewportHeight,
                            const std::shared_ptr<const ModelAsset>& model,
                            const FreePose& pose, float ghost, Vec3 scale,
                            std::span<const Vec3d> probes) {
    if (!model) return;
    const auto started = Clock::now();
    const auto view = relativePose(*model, pose, impl->chunks.topology(),
                                   camera.eyeD(), scale);
    if (!frustum.intersects(view.bounds)) return;
    const auto extent = model->render_bounds.extent();
    const auto look = camera.direction();
    const double depth = view.center.x * look.x + view.center.y * look.y +
                         view.center.z * look.z;
    const double pixels =
        std::max({extent.x * std::abs(scale.x), extent.y * std::abs(scale.y),
                  extent.z * std::abs(scale.z)}) *
        viewportHeight * .8660254 / std::max(double(camera.nearPlane), depth);
    const auto lod = selectModelLod(*model, pixels);
    if (!lod || depth > camera.viewDistance) return;
    auto uniforms = impl->worldUniforms;
    uniforms.push_back(impl->lighting(*model, pose, ghost, scale, probes));
    impl->submit(target, impl->mesh(model), *lod, view, uniforms, nullptr,
                 ghost);
    impl->stats.submissionMs +=
        std::chrono::duration<double, std::milli>(Clock::now() - started)
            .count();
}

void ItemPresentation::shadow(RenderTarget& target,
                              const LightShadows::Face& face,
                              const std::shared_ptr<const ModelAsset>& model,
                              const FreePose& pose, Vec3 scale) {
    if (!model) return;
    const auto started = Clock::now();
    const auto& p = face.light;
    const auto view = relativePose(*model, pose, impl->chunks.topology(),
                                   {p[0], p[1], p[2]}, scale);
    const auto& b = view.bounds;
    if (!LightShadowMath::reaches(b.minX, b.minY, b.minZ, b.maxX, b.maxY,
                                  b.maxZ, face.radius) ||
        !face.frustum.intersects(b))
        return;
    const auto extent = model->render_bounds.extent();
    const auto c = view.center;
    const double distance =
        std::max({std::abs(c.x), std::abs(c.y), std::abs(c.z), .1});
    const double pixels =
        std::max({extent.x * std::abs(scale.x), extent.y * std::abs(scale.y),
                  extent.z * std::abs(scale.z)}) *
        (face.sunTexel > 0 ? 1.0 / face.sunTexel
                           : LightShadows::TileSize * .5 / distance);
    if (const auto lod = selectModelLod(*model, pixels))
        impl->submit(target, impl->mesh(model), *lod, view, face.chunkUniforms,
                     &face, 0);
    impl->stats.submissionMs +=
        std::chrono::duration<double, std::milli>(Clock::now() - started)
            .count();
}

const ItemPresentationStats& ItemPresentation::stats() const {
    return impl->stats;
}

}  // namespace anym::placeables
