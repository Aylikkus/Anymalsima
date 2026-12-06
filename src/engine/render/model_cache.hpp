#pragma once

// Shared CPU model cache.
//
// Parsed immutable ModelAssets are shared by model key. A cache hit verifies
// the source and every external buffer/image dependency by content hash, not
// by path or timestamp, so an edited GLB or texture re-imports even when its
// name is unchanged. GPU upload remains the renderer's concern and uses the
// same shared CPU result.

#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

#include "render/model_import.hpp"

namespace anym::render {

class ModelCache {
   public:
    explicit ModelCache(ModelImportOptions options = {});
    ~ModelCache();

    ModelCache(const ModelCache&) = delete;
    ModelCache& operator=(const ModelCache&) = delete;

    // Loads a definition-relative path beneath `<asset_root>/assets`.
    // Returns null with a diagnostic when resolution or import fails.
    std::shared_ptr<const ModelAsset> load(
        const std::filesystem::path& asset_root, std::string_view relative_path,
        std::string* error = nullptr);

    void clear();
    std::size_t size() const;
    const ModelImportOptions& options() const;

   private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace anym::render
