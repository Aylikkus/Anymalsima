#pragma once

// Validated glTF 2.0 / OBJ import for item models.
//
// The importer is deliberately CPU-only. It resolves named COLLIDER_* helper
// nodes, builds item-local gameplay bounds from exactly one COLLIDER_BOUNDS
// marker, generates discrete meshoptimizer LODs, and converts glTF skins/clips
// into the engine's ozz-backed assets. Import owns one explicit Y-up metre
// conversion; definition transforms are applied by the caller.

#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "render/model_asset.hpp"

namespace anym::render {

struct ModelImportLimits {
    std::uintmax_t max_source_bytes = 64ull * 1024ull * 1024ull;
    std::uintmax_t max_dependency_bytes = 128ull * 1024ull * 1024ull;
    std::size_t max_vertices = 2'000'000;
    std::size_t max_indices = 8'000'000;
    std::size_t max_materials = 256;
    std::size_t max_images = 512;
    std::size_t max_image_bytes = 64ull * 1024ull * 1024ull;
    std::size_t max_nodes = 65'536;
    std::size_t max_joints = 512;
    std::size_t max_clips = 256;
    std::size_t max_clip_tracks = 65'536;
    std::size_t max_colliders = 128;
    std::size_t max_support_regions = 256;
    std::size_t max_lods = 8;
    // The gameplay marker must not exceed the item-local 16-tile cap.
    double max_bounds_extent = 16.0;
};

struct ModelImportOptions {
    // Absolute directory containing the model files (normally .../assets).
    // External buffer/image URIs must resolve beneath it.
    std::filesystem::path asset_root;

    // One explicit conversion. The default matches glTF/Blender Y-up metre
    // exports. `z_up` rotates source X/Y/Z into the engine's Y-up frame.
    double unit_scale = 1.0;
    bool z_up = false;

    bool generate_lods = true;
    // Index-count ratios for discrete LODs after LOD0, largest first.
    std::vector<float> lod_ratios{0.5f, 0.25f, 0.125f};
    float max_lod_error = 0.05f;

    bool extract_root_motion = false;
    int root_motion_joint = 0;
    bool root_motion_loop = true;
    std::string skeleton_name;

    ModelImportLimits limits{};

    // Included in the content/cache hash so different import settings never
    // share a parsed asset.
    std::string pipeline_tag;
};

struct ModelImportResult {
    std::shared_ptr<const ModelAsset> asset;
    std::string error;

    explicit operator bool() const { return asset != nullptr; }
};

// Resolves a definition-relative asset path (for example
// "models/items/book.glb") beneath `<asset_root>/assets`. An empty asset root
// means the current working directory. Escaping, absolute and network paths
// are rejected. `error` receives a human-readable reason on failure.
std::filesystem::path resolveAssetPath(const std::filesystem::path& asset_root,
                                       std::string_view relative_path,
                                       std::string* error = nullptr);

// Imports an already-resolved absolute model path. External dependencies are
// constrained beneath options.asset_root. Never throws; failures return an
// empty asset and a diagnostic in `error`.
ModelImportResult importModel(const std::filesystem::path& source_path,
                              const ModelImportOptions& options = {});

}  // namespace anym::render
