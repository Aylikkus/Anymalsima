#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "render/model_asset.hpp"

// Deterministic generated item icons and their persistent disk cache
// (docs/handoff/items.md, step 7).
//
// This layer is CPU-only: it computes the icon view, builds a cryptographic
// cache fingerprint, encodes/decodes RGBA PNGs through bimg, and publishes
// entries atomically. The render module owns the bgfx offscreen target,
// readback and runtime texture handles.
namespace anym::render {

// Bump when the rendered result changes meaning or layout. The fingerprint
// includes this value, so a pipeline change invalidates every generated icon.
inline constexpr int ItemIconPipelineVersion = 1;
inline constexpr std::uint32_t ItemIconDefaultSize = 128;
inline constexpr int ItemIconCacheFormatVersion = 1;

struct ItemIconSettings {
    std::uint32_t width = ItemIconDefaultSize;
    std::uint32_t height = ItemIconDefaultSize;
    // Deterministic three-quarter view. Radians, Y up, camera looks at the
    // visible render-bounds centre.
    double yaw = 0.62;
    double pitch = 0.42;
    double margin = 1.12;
    // Direction from the surface towards the key light, in item space.
    std::array<double, 3> key_light{-0.45, 0.8, 0.55};
    // Ambient and hemisphere fill strengths used by the icon shader.
    double ambient = 0.30;
    double fill = 0.16;
};

struct ItemIconView {
    bool valid = false;
    Vec3d center{};
    Vec3d eye{};
    Vec3d up{};
    double halfWidth = 1.0;
    double halfHeight = 1.0;
    double nearPlane = 0.01;
    double farPlane = 10.0;
    std::array<float, 16> view{};
    std::array<float, 16> projection{};
};

// Fits the visible render bounds (never COLLIDER_BOUNDS) into a square
// orthographic icon view. Deterministic for identical bounds and settings.
ItemIconView itemIconView(const ModelBounds& renderBounds,
                          const ItemIconSettings& settings,
                          bool homogeneousDepth = true);

// Stable fingerprint over the imported model content hash (which already
// covers the model source, external buffers/images and import options), the
// icon camera/resolution/lighting settings and the icon pipeline version.
std::string itemIconFingerprint(const ModelAsset& model,
                                const ItemIconSettings& settings,
                                int pipelineVersion = ItemIconPipelineVersion);

enum class ItemIconSourceKind { Generated, ExplicitKey, ExplicitPath };

// An explicit PNG key or path always wins and bypasses generated capture and
// the item-icon cache. Empty means generate from the model.
ItemIconSourceKind classifyItemIconSource(std::string_view icon);

struct ItemIconImage {
    std::vector<std::uint8_t> rgba;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

// Atomically published cache entry under `cache/item_icons/`. A sidecar
// records the full fingerprint and the PNG's SHA-256; an entry is only valid
// when both files exist, the fingerprint matches, and the PNG decodes to the
// recorded dimensions and pixels.
class ItemIconCache {
   public:
    explicit ItemIconCache(std::filesystem::path directory = {});

    const std::filesystem::path& directory() const { return directory_; }
    std::filesystem::path pngPath(std::string_view fingerprint) const;
    std::filesystem::path metadataPath(std::string_view fingerprint) const;

    // Loads a valid cached RGBA image. Corrupt, partial or mismatched entries
    // return false without blocking play; the caller regenerates them.
    bool fetch(const ModelAsset& model, const ItemIconSettings& settings,
               ItemIconImage& image, std::string* error = nullptr) const;
    bool fetchFingerprint(std::string_view fingerprint, ItemIconImage& image,
                          std::string* error = nullptr) const;

    // Encodes `rgba` as PNG, publishes the PNG first and then its sidecar so a
    // crash can leave at most a harmless orphan PNG, never a valid-looking
    // partial entry. The fingerprint is the same one `fetch` validates.
    bool store(const ModelAsset& model, const ItemIconSettings& settings,
               const std::uint8_t* rgba, std::uint32_t width,
               std::uint32_t height, ItemIconImage& image,
               std::string* error = nullptr);
    bool storeFingerprint(std::string_view fingerprint, const ModelAsset& model,
                          const ItemIconSettings& settings,
                          const std::uint8_t* rgba, std::uint32_t width,
                          std::uint32_t height, ItemIconImage& image,
                          std::string* error = nullptr);

   private:
    std::filesystem::path directory_;
};

// Encodes an RGBA8 buffer to PNG bytes through bimg. Exposed for cache tests
// and diagnostics; normal callers use ItemIconCache::store.
bool encodeRgbaPng(const std::uint8_t* rgba, std::uint32_t width,
                   std::uint32_t height, std::vector<std::uint8_t>& png,
                   std::string* error = nullptr);

// Decodes PNG bytes to RGBA8 through bimg. Explicit icon paths use this too.
bool decodeRgbaPng(const std::vector<std::uint8_t>& png, ItemIconImage& image,
                   std::string* error = nullptr);

}  // namespace anym::render
