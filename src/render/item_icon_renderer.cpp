#include "item_icon_renderer.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <utility>

#include "render/model_import.hpp"
#include "render/render_views.hpp"
#include "resource_manager.hpp"
#include "serialization/file_io.hpp"

namespace anym::render {
namespace {

constexpr std::size_t MaxQueuedIcons = 64;

struct IconVertex {
    float x, y, z;
    float nx, ny, nz;
    float u, v;

    static void init(bgfx::VertexLayout& layout) {
        layout.begin()
            .add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float)
            .add(bgfx::Attrib::Normal, 3, bgfx::AttribType::Float)
            .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
            .end();
    }
};

std::vector<std::uint8_t> toRgba(const ModelImage& image) {
    const std::size_t count = std::size_t(image.width) * image.height;
    if (image.width <= 0 || image.height <= 0 ||
        image.pixels.size() < count * std::size_t(image.components))
        return {};
    std::vector<std::uint8_t> result(count * 4, 255);
    for (std::size_t i = 0; i < count; ++i) {
        const auto* source = &image.pixels[i * image.components];
        auto* target = &result[i * 4];
        if (image.components == 4) {
            std::memcpy(target, source, 4);
        } else if (image.components == 3) {
            target[0] = source[0];
            target[1] = source[1];
            target[2] = source[2];
        } else if (image.components == 2) {
            target[0] = source[0];
            target[1] = source[0];
            target[2] = source[0];
            target[3] = source[1];
        } else if (image.components == 1) {
            target[0] = target[1] = target[2] = source[0];
        } else {
            return {};
        }
    }
    return result;
}

bool makeTexture(const std::vector<std::uint8_t>& rgba, std::uint32_t width,
                 std::uint32_t height, bgfx::TextureHandle& handle) {
    if (width == 0 || height == 0 || width > 65535 || height > 65535 ||
        rgba.size() != std::size_t(width) * height * 4)
        return false;
    handle = bgfx::createTexture2D(
        std::uint16_t(width), std::uint16_t(height), false, 1,
        bgfx::TextureFormat::RGBA8,
        BGFX_TEXTURE_NONE | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP |
            BGFX_SAMPLER_MIP_POINT,
        bgfx::copy(rgba.data(), std::uint32_t(rgba.size())));
    return bgfx::isValid(handle);
}

std::array<float, 16> identityTransform() {
    std::array<float, 16> result{};
    result[0] = result[5] = result[10] = result[15] = 1.0f;
    return result;
}

}  // namespace

ItemIconRenderer::ItemIconRenderer(ResourceManager& resources,
                                   std::filesystem::path assetRoot,
                                   std::filesystem::path cacheDirectory)
    : resources_(resources),
      assetRoot_(std::move(assetRoot)),
      cache_(std::move(cacheDirectory)) {}

ItemIconRenderer::~ItemIconRenderer() { clear(); }

void ItemIconRenderer::fail(std::string itemKey, std::string message) {
    failed_.insert(itemKey);
    diagnostics_[itemKey] = std::move(message);
}

bool ItemIconRenderer::ensureResources() {
    if (resourcesReady_) return true;
    const bgfx::Caps* caps = bgfx::getCaps();
    if (!caps || (caps->supported & BGFX_CAPS_TEXTURE_READ_BACK) == 0) {
        return false;
    }
    program_ = resources_.findProgram("item_icon");
    if (!bgfx::isValid(program_)) return false;

    const std::uint16_t size = std::uint16_t(settings_.width);
    if (settings_.width != settings_.height || size == 0) return false;

    colorTarget_ = bgfx::createTexture2D(
        size, size, false, 1, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_RT);
    depthTarget_ = bgfx::createTexture2D(
        size, size, false, 1, bgfx::TextureFormat::D24S8, BGFX_TEXTURE_RT);
    readback_ =
        bgfx::createTexture2D(size, size, false, 1, bgfx::TextureFormat::RGBA8,
                              BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK);
    if (!bgfx::isValid(colorTarget_) || !bgfx::isValid(depthTarget_) ||
        !bgfx::isValid(readback_)) {
        releaseResources();
        return false;
    }
    const bgfx::TextureHandle attachments[] = {colorTarget_, depthTarget_};
    framebuffer_ = bgfx::createFrameBuffer(2, attachments, true);
    if (!bgfx::isValid(framebuffer_)) {
        releaseResources();
        return false;
    }

    uBaseColor_ = bgfx::createUniform("u_baseColor", bgfx::UniformType::Vec4);
    uIconParams_ = bgfx::createUniform("u_iconParams", bgfx::UniformType::Vec4);
    uIconLight_ = bgfx::createUniform("u_iconLight", bgfx::UniformType::Vec4);
    uIconFill_ = bgfx::createUniform("u_iconFill", bgfx::UniformType::Vec4);
    uTexture_ = bgfx::createUniform("u_texture", bgfx::UniformType::Sampler);
    if (!bgfx::isValid(uBaseColor_) || !bgfx::isValid(uIconParams_) ||
        !bgfx::isValid(uIconLight_) || !bgfx::isValid(uIconFill_) ||
        !bgfx::isValid(uTexture_)) {
        releaseResources();
        return false;
    }

    const std::uint8_t white[4] = {255, 255, 255, 255};
    whiteTexture_ = bgfx::createTexture2D(
        1, 1, false, 1, bgfx::TextureFormat::RGBA8,
        BGFX_TEXTURE_NONE | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP,
        bgfx::copy(white, sizeof(white)));
    if (!bgfx::isValid(whiteTexture_)) {
        releaseResources();
        return false;
    }

    resourcesReady_ = true;
    return true;
}

void ItemIconRenderer::releaseResources() {
    if (bgfx::isValid(framebuffer_))
        bgfx::destroy(framebuffer_);
    else {
        if (bgfx::isValid(colorTarget_)) bgfx::destroy(colorTarget_);
        if (bgfx::isValid(depthTarget_)) bgfx::destroy(depthTarget_);
    }
    if (bgfx::isValid(readback_)) bgfx::destroy(readback_);
    if (bgfx::isValid(whiteTexture_)) bgfx::destroy(whiteTexture_);
    for (bgfx::UniformHandle handle :
         {uBaseColor_, uIconParams_, uIconLight_, uIconFill_, uTexture_})
        if (bgfx::isValid(handle)) bgfx::destroy(handle);

    whiteTexture_ = BGFX_INVALID_HANDLE;
    readback_ = BGFX_INVALID_HANDLE;
    framebuffer_ = BGFX_INVALID_HANDLE;
    colorTarget_ = BGFX_INVALID_HANDLE;
    depthTarget_ = BGFX_INVALID_HANDLE;
    uBaseColor_ = BGFX_INVALID_HANDLE;
    uIconParams_ = BGFX_INVALID_HANDLE;
    uIconLight_ = BGFX_INVALID_HANDLE;
    uIconFill_ = BGFX_INVALID_HANDLE;
    uTexture_ = BGFX_INVALID_HANDLE;
    program_ = BGFX_INVALID_HANDLE;
    resourcesReady_ = false;
}

bool ItemIconRenderer::request(std::string itemKey, std::string explicitIcon,
                               std::shared_ptr<const ModelAsset> model) {
    if (itemKey.empty()) return false;
    if (textures_.contains(itemKey)) return true;
    if (failed_.contains(itemKey)) return false;
    if (pendingKeys_.contains(itemKey)) return true;
    diagnostics_.erase(itemKey);

    if (!explicitIcon.empty())
        return requestExplicit(std::move(itemKey), std::move(explicitIcon));

    if (!model) {
        fail(std::move(itemKey), "item has no imported model");
        return false;
    }

    ItemIconImage cached;
    std::string cacheError;
    if (cache_.fetch(*model, settings_, cached, &cacheError) &&
        uploadCached(itemKey, cached, true)) {
        return true;
    }
    if (pending_.size() >= MaxQueuedIcons) {
        diagnostics_[itemKey] = "icon queue is full; request again later";
        return false;
    }

    pending_.push_back(Pending{.itemKey = std::move(itemKey),
                               .model = std::move(model),
                               .fingerprint = {},
                               .settings = settings_});
    pending_.back().fingerprint =
        itemIconFingerprint(*pending_.back().model, settings_);
    pendingKeys_.insert(pending_.back().itemKey);
    return true;
}

bool ItemIconRenderer::requestExplicit(std::string itemKey,
                                       std::string explicitIcon) {
    const ItemIconSourceKind kind = classifyItemIconSource(explicitIcon);
    if (kind == ItemIconSourceKind::ExplicitKey) {
        try {
            const bgfx::TextureHandle handle =
                resources_.getTexture(explicitIcon);
            if (!bgfx::isValid(handle)) {
                fail(itemKey,
                     "explicit icon texture is missing: " + explicitIcon);
                return false;
            }
            const Vec2u size = resources_.getTextureSize(explicitIcon);
            textures_[itemKey] = Texture{.handle = handle,
                                         .width = std::uint16_t(size.x),
                                         .height = std::uint16_t(size.y),
                                         .generated = false};
            return true;
        } catch (const std::exception& error) {
            fail(itemKey, "explicit icon texture is missing: " +
                              std::string(error.what()));
            return false;
        }
    }

    if (const auto found = explicitTextures_.find(explicitIcon);
        found != explicitTextures_.end()) {
        textures_[itemKey] = found->second;
        return true;
    }

    std::string error;
    const std::filesystem::path resolved =
        resolveAssetPath(assetRoot_, explicitIcon, &error);
    if (resolved.empty()) {
        fail(itemKey,
             "cannot resolve explicit icon '" + explicitIcon + "': " + error);
        return false;
    }
    std::vector<std::uint8_t> png;
    try {
        const Bytes bytes = FileIO::readBytes(resolved);
        if (bytes.empty()) throw std::runtime_error("empty explicit icon file");
        png.resize(bytes.size());
        std::memcpy(png.data(), bytes.data(), bytes.size());
    } catch (const std::exception& failure) {
        fail(itemKey, "cannot read explicit icon '" + explicitIcon +
                          "': " + failure.what());
        return false;
    }
    ItemIconImage decoded;
    std::string decodeError;
    if (!decodeRgbaPng(png, decoded, &decodeError)) {
        fail(itemKey, "cannot decode explicit icon '" + explicitIcon +
                          "': " + decodeError);
        return false;
    }

    Texture texture{.generated = false};
    if (!makeTexture(decoded.rgba, decoded.width, decoded.height,
                     texture.handle)) {
        fail(itemKey, "cannot upload explicit icon '" + explicitIcon + "'");
        return false;
    }
    texture.width = std::uint16_t(decoded.width);
    texture.height = std::uint16_t(decoded.height);
    explicitTextures_[explicitIcon] = texture;
    textures_[itemKey] = texture;
    return true;
}

bool ItemIconRenderer::uploadCached(std::string itemKey,
                                    const ItemIconImage& image,
                                    bool generated) {
    if (image.width == 0 || image.height == 0 ||
        image.rgba.size() != std::size_t(image.width) * image.height * 4)
        return false;
    Texture texture{.generated = generated};
    if (!makeTexture(image.rgba, image.width, image.height, texture.handle))
        return false;
    texture.width = std::uint16_t(image.width);
    texture.height = std::uint16_t(image.height);
    auto& destination = textures_[itemKey];
    releaseTexture(destination);
    destination = texture;
    return true;
}

bool ItemIconRenderer::startCapture(Pending pending) {
    if (!ensureResources()) {
        fail(pending.itemKey, "item icon rendering is unavailable");
        return false;
    }
    if (!pending.model || pending.model->lods.empty() ||
        pending.model->vertices.empty() ||
        pending.model->lods.front().indices.empty()) {
        fail(pending.itemKey, "item model has no renderable LOD0");
        return false;
    }
    const ModelLod& lod = pending.model->lods.front();
    std::vector<IconVertex> vertices;
    vertices.reserve(pending.model->vertices.size());
    for (const ModelVertex& source : pending.model->vertices) {
        vertices.push_back(IconVertex{
            .x = source.position.x,
            .y = source.position.y,
            .z = source.position.z,
            .nx = source.normal.x,
            .ny = source.normal.y,
            .nz = source.normal.z,
            .u = source.u,
            .v = source.v,
        });
    }

    ActiveCapture capture;
    capture.pending = std::move(pending);
    capture.model.draws.reserve(lod.submeshes.size());
    capture.model.textures.reserve(capture.pending.model->images.size());
    for (const ModelImage& image : capture.pending.model->images) {
        const std::vector<std::uint8_t> rgba = toRgba(image);
        bgfx::TextureHandle handle = BGFX_INVALID_HANDLE;
        if (rgba.empty() || !makeTexture(rgba, std::uint32_t(image.width),
                                         std::uint32_t(image.height), handle)) {
            handle = BGFX_INVALID_HANDLE;
        }
        capture.model.textures.push_back(handle);
    }

    bgfx::VertexLayout layout;
    IconVertex::init(layout);
    capture.model.vertexBuffer = bgfx::createVertexBuffer(
        bgfx::copy(vertices.data(),
                   std::uint32_t(vertices.size() * sizeof(IconVertex))),
        layout);
    capture.model.indexBuffer = bgfx::createIndexBuffer(
        bgfx::copy(lod.indices.data(),
                   std::uint32_t(lod.indices.size() * sizeof(std::uint32_t))),
        BGFX_BUFFER_INDEX32);
    if (!bgfx::isValid(capture.model.vertexBuffer) ||
        !bgfx::isValid(capture.model.indexBuffer)) {
        release(capture.model);
        fail(capture.pending.itemKey, "cannot upload item icon mesh");
        return false;
    }

    for (const ModelSubmeshRange& range : lod.submeshes) {
        if (range.index_count == 0 ||
            std::size_t(range.first_index) + range.index_count >
                lod.indices.size())
            continue;
        Draw draw;
        draw.firstIndex = range.first_index;
        draw.indexCount = range.index_count;
        if (range.material < capture.pending.model->materials.size()) {
            const ModelMaterial& material =
                capture.pending.model->materials[range.material];
            draw.baseColor = material.base_color;
            draw.image = material.base_color_image;
            draw.alphaMode = material.alpha_mode;
            draw.alphaCutoff = material.alpha_cutoff;
        }
        capture.model.draws.push_back(draw);
    }
    if (capture.model.draws.empty()) {
        release(capture.model);
        fail(capture.pending.itemKey, "item model has no icon submeshes");
        return false;
    }

    capture.pixels.resize(std::size_t(capture.pending.settings.width) *
                              capture.pending.settings.height * 4,
                          0);
    active_ = std::move(capture);
    return true;
}

void ItemIconRenderer::submitFrame() {
    if (active_.submitted) return;
    if (pending_.empty()) return;
    if (!ensureResources()) {
        Pending pending = std::move(pending_.front());
        pending_.pop_front();
        pendingKeys_.erase(pending.itemKey);
        fail(pending.itemKey, "item icon rendering is unavailable");
        return;
    }

    Pending pending = std::move(pending_.front());
    pending_.pop_front();
    pendingKeys_.erase(pending.itemKey);
    if (!startCapture(std::move(pending))) return;

    const ItemIconSettings& settings = active_.pending.settings;
    const ItemIconView view = itemIconView(
        active_.pending.model->render_bounds, settings,
        bgfx::getCaps() ? bgfx::getCaps()->homogeneousDepth : true);
    if (!view.valid || !(view.halfWidth > 0.0) || !(view.halfHeight > 0.0)) {
        release(active_.model);
        fail(active_.pending.itemKey, "cannot fit item icon view");
        active_ = {};
        return;
    }

    const std::uint16_t size = std::uint16_t(settings.width);
    bgfx::setViewFrameBuffer(RenderViews::ItemIcon, framebuffer_);
    bgfx::setViewRect(RenderViews::ItemIcon, 0, 0, size, size);
    bgfx::setViewClear(RenderViews::ItemIcon,
                       BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH, 0x00000000, 1.0f,
                       0);
    bgfx::setViewTransform(RenderViews::ItemIcon, view.view.data(),
                           view.projection.data());
    bgfx::setScissor(BGFX_INVALID_HANDLE);
    bgfx::touch(RenderViews::ItemIcon);

    const std::array<float, 16> identity = identityTransform();
    bgfx::setTransform(identity.data());

    const float light[4] = {
        float(settings.key_light[0]), float(settings.key_light[1]),
        float(settings.key_light[2]), float(settings.ambient)};
    const float fill[4] = {float(settings.fill), 0.0f, 0.0f, 0.0f};

    for (const Draw& draw : active_.model.draws) {
        bgfx::TextureHandle source{bgfx::kInvalidHandle};
        if (draw.image >= 0 &&
            std::size_t(draw.image) < active_.model.textures.size())
            source = active_.model.textures[std::size_t(draw.image)];
        const bgfx::TextureHandle texture =
            bgfx::isValid(source) ? source : whiteTexture_;
        const bool hasTexture = bgfx::isValid(source);
        const float mode = draw.alphaMode == ModelAlphaMode::Mask    ? 1.0f
                           : draw.alphaMode == ModelAlphaMode::Blend ? 2.0f
                                                                     : 0.0f;
        const float params[4] = {hasTexture ? 1.0f : 0.0f, mode,
                                 draw.alphaCutoff, 0.0f};
        const std::array<float, 4> color = draw.baseColor;
        bgfx::setTexture(0, uTexture_, texture);
        bgfx::setUniform(uBaseColor_, color.data());
        bgfx::setUniform(uIconParams_, params);
        bgfx::setUniform(uIconLight_, light);
        bgfx::setUniform(uIconFill_, fill);
        bgfx::setVertexBuffer(0, active_.model.vertexBuffer);
        bgfx::setIndexBuffer(active_.model.indexBuffer, draw.firstIndex,
                             draw.indexCount);
        std::uint64_t state = BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A |
                              BGFX_STATE_DEPTH_TEST_LESS | BGFX_STATE_WRITE_Z;
        if (draw.alphaMode == ModelAlphaMode::Blend)
            state |= BGFX_STATE_BLEND_ALPHA;
        bgfx::setState(state);
        bgfx::submit(RenderViews::ItemIcon, program_);
    }

    bgfx::blit(RenderViews::ItemIconReadback, readback_, 0, 0, colorTarget_);
    active_.readyFrame = bgfx::readTexture(readback_, active_.pixels.data());
    active_.submitted = true;
    active_.readbackQueued = true;
}

void ItemIconRenderer::collect(std::uint32_t frame) {
    if (!active_.submitted || !active_.readbackQueued) return;
    if (frame < active_.readyFrame) return;

    // A readback that produced only transparent pixels is a failed capture,
    // not a valid icon. Never publish a cache entry that looks usable.
    bool visible = false;
    for (std::size_t index = 3; index < active_.pixels.size(); index += 4) {
        if (active_.pixels[index] != 0) {
            visible = true;
            break;
        }
    }
    if (!visible) {
        release(active_.model);
        fail(active_.pending.itemKey,
             "item icon readback returned no visible pixels");
        active_ = {};
        return;
    }

    ItemIconImage image;
    std::string error;
    if (!cache_.storeFingerprint(
            active_.pending.fingerprint, *active_.pending.model,
            active_.pending.settings, active_.pixels.data(),
            active_.pending.settings.width, active_.pending.settings.height,
            image, &error)) {
        diagnostics_[active_.pending.itemKey] =
            "generated icon was not cached: " + error;
        image.rgba = active_.pixels;
        image.width = active_.pending.settings.width;
        image.height = active_.pending.settings.height;
    }
    if (!uploadCached(active_.pending.itemKey, image, true)) {
        fail(active_.pending.itemKey, "cannot upload generated icon");
    }
    release(active_.model);
    active_ = {};
}

bool ItemIconRenderer::find(std::string_view itemKey, Texture& out) const {
    const auto found = textures_.find(std::string(itemKey));
    if (found == textures_.end() || !bgfx::isValid(found->second.handle))
        return false;
    out = found->second;
    return true;
}

std::string ItemIconRenderer::diagnostic(std::string_view itemKey) const {
    const auto found = diagnostics_.find(std::string(itemKey));
    return found == diagnostics_.end() ? std::string() : found->second;
}

void ItemIconRenderer::release(GpuModel& model) {
    if (bgfx::isValid(model.vertexBuffer)) bgfx::destroy(model.vertexBuffer);
    if (bgfx::isValid(model.indexBuffer)) bgfx::destroy(model.indexBuffer);
    for (bgfx::TextureHandle& texture : model.textures)
        if (bgfx::isValid(texture)) bgfx::destroy(texture);
    model = {};
}

void ItemIconRenderer::releaseTexture(Texture& texture) {
    if (texture.generated && bgfx::isValid(texture.handle))
        bgfx::destroy(texture.handle);
    texture = {};
}

void ItemIconRenderer::clear() {
    release(active_.model);
    active_ = {};
    pending_.clear();
    pendingKeys_.clear();
    failed_.clear();
    diagnostics_.clear();
    for (auto& [_, texture] : textures_) releaseTexture(texture);
    textures_.clear();
    for (auto& [_, texture] : explicitTextures_)
        if (bgfx::isValid(texture.handle)) bgfx::destroy(texture.handle);
    explicitTextures_.clear();

    releaseResources();
}

}  // namespace anym::render
