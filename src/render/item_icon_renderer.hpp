#pragma once

#include <bgfx/bgfx.h>

#include <array>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "render/item_icon.hpp"
#include "render/model_asset.hpp"

class ResourceManager;

namespace anym::render {

// On-demand generated item icons (docs/handoff/items.md, step 7).
//
// The service owns a small offscreen bgfx target, one bounded capture at a
// time, the persistent cache and the caller-visible runtime textures. The
// renderer submits it once per frame before bgfx::frame and calls collect()
// with the frame number afterwards. Explicit PNG icons never enter this
// system.
class ItemIconRenderer {
   public:
    struct Texture {
        bgfx::TextureHandle handle = BGFX_INVALID_HANDLE;
        std::uint16_t width = 0;
        std::uint16_t height = 0;
        bool generated = false;
    };

    explicit ItemIconRenderer(ResourceManager& resources,
                              std::filesystem::path assetRoot = {},
                              std::filesystem::path cacheDirectory = {});
    ~ItemIconRenderer();

    ItemIconRenderer(const ItemIconRenderer&) = delete;
    ItemIconRenderer& operator=(const ItemIconRenderer&) = delete;

    // Starts resolving an item icon. Safe to call every frame: resolved and
    // queued keys are ignored. `explicitIcon` is the definition's icon key or
    // asset-relative PNG path; empty generates one. Returns true when the
    // texture is available now or a bounded capture was queued.
    bool request(std::string itemKey, std::string explicitIcon,
                 std::shared_ptr<const ModelAsset> model);

    bool find(std::string_view itemKey, Texture& out) const;

    // Submits at most one offscreen capture and queues its readback. Called
    // before bgfx::frame().
    void submitFrame();
    // Collects a completed readback, publishes the cache entry and uploads the
    // runtime texture. Called after bgfx::frame() returned `frame`.
    void collect(std::uint32_t frame);

    std::string diagnostic(std::string_view itemKey) const;

    void clear();

    std::size_t queued() const { return pending_.size(); }
    std::size_t resolved() const { return textures_.size(); }

   private:
    struct Pending {
        std::string itemKey;
        std::shared_ptr<const ModelAsset> model;
        std::string fingerprint;
        ItemIconSettings settings;
    };

    struct Draw {
        std::uint32_t firstIndex = 0;
        std::uint32_t indexCount = 0;
        std::array<float, 4> baseColor{1, 1, 1, 1};
        int image = -1;
        ModelAlphaMode alphaMode = ModelAlphaMode::Opaque;
        float alphaCutoff = 0.5f;
    };

    struct GpuModel {
        bgfx::VertexBufferHandle vertexBuffer = BGFX_INVALID_HANDLE;
        bgfx::IndexBufferHandle indexBuffer = BGFX_INVALID_HANDLE;
        std::vector<Draw> draws;
        std::vector<bgfx::TextureHandle> textures;
    };

    struct ActiveCapture {
        Pending pending;
        GpuModel model;
        std::vector<std::uint8_t> pixels;
        bool submitted = false;
        bool readbackQueued = false;
        std::uint32_t readyFrame = 0;
    };

    bool ensureResources();
    void releaseResources();
    void fail(std::string itemKey, std::string message);
    bool requestExplicit(std::string itemKey, std::string explicitIcon);
    bool uploadCached(std::string itemKey, const ItemIconImage& image,
                      bool generated);
    bool startCapture(Pending pending);
    void release(GpuModel& model);
    void releaseTexture(Texture& texture);

    ResourceManager& resources_;
    std::filesystem::path assetRoot_;
    ItemIconCache cache_;
    ItemIconSettings settings_;

    bgfx::ProgramHandle program_ = BGFX_INVALID_HANDLE;
    bgfx::UniformHandle uBaseColor_ = BGFX_INVALID_HANDLE;
    bgfx::UniformHandle uIconParams_ = BGFX_INVALID_HANDLE;
    bgfx::UniformHandle uIconLight_ = BGFX_INVALID_HANDLE;
    bgfx::UniformHandle uIconFill_ = BGFX_INVALID_HANDLE;
    bgfx::UniformHandle uTexture_ = BGFX_INVALID_HANDLE;
    bgfx::TextureHandle whiteTexture_ = BGFX_INVALID_HANDLE;
    bgfx::TextureHandle colorTarget_ = BGFX_INVALID_HANDLE;
    bgfx::TextureHandle depthTarget_ = BGFX_INVALID_HANDLE;
    bgfx::TextureHandle readback_ = BGFX_INVALID_HANDLE;
    bgfx::FrameBufferHandle framebuffer_ = BGFX_INVALID_HANDLE;
    bool resourcesReady_ = false;

    std::deque<Pending> pending_;
    std::unordered_set<std::string> pendingKeys_;
    std::unordered_map<std::string, Texture> textures_;
    std::unordered_map<std::string, std::string> diagnostics_;
    std::unordered_set<std::string> failed_;
    ActiveCapture active_;

    std::unordered_map<std::string, Texture> explicitTextures_;
};

}  // namespace anym::render
