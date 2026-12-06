#pragma once

// Neutral CPU model data shared by import, item validation and rendering.
//
// This layer deliberately contains no bgfx handles, tinygltf or tinyobjloader
// types. Workers may build an immutable ModelAsset; the renderer later uploads
// its LODs using the normal deferred GPU lifetime rules. Coordinates are
// item-local metres with Y up, after the single axis/unit conversion performed
// by the importer.

#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "animation/skeletal.hpp"
#include "core/geometry.hpp"

namespace anym::render {

// Bump when the import result changes meaning or layout. The model cache keys
// include this value so stale parsed assets are never reused across code
// changes.
inline constexpr int ModelPipelineVersion = 1;

// Materials intentionally support a small, documented glTF subset. Texture
// image indices refer to ModelAsset::images rather than GPU resources.
struct ModelBounds {
    Vec3d min{0, 0, 0};
    Vec3d max{0, 0, 0};

    double extentX() const { return max.x - min.x; }
    double extentY() const { return max.y - min.y; }
    double extentZ() const { return max.z - min.z; }
    Vec3d center() const {
        return {(min.x + max.x) * 0.5, (min.y + max.y) * 0.5,
                (min.z + max.z) * 0.5};
    }
    Vec3d extent() const { return {extentX(), extentY(), extentZ()}; }
};

inline bool isValid(const ModelBounds& bounds) {
    return std::isfinite(bounds.min.x) && std::isfinite(bounds.min.y) &&
           std::isfinite(bounds.min.z) && std::isfinite(bounds.max.x) &&
           std::isfinite(bounds.max.y) && std::isfinite(bounds.max.z) &&
           bounds.extentX() > 0.0 && bounds.extentY() > 0.0 &&
           bounds.extentZ() > 0.0;
}

enum class ModelSourceFormat : uint8_t { Gltf, Obj };

enum class ModelAlphaMode : uint8_t { Opaque, Mask, Blend };

struct ModelImage {
    std::string uri;        // Original relative URI, or empty when embedded.
    std::string cache_key;  // Stable diagnostic/cache key, e.g. embedded:0.
    int width = 0;
    int height = 0;
    int components = 0;
    bool embedded = false;
    // Decoded texel bytes in the component order reported above. Keeping the
    // CPU result here lets the renderer upload embedded glTF images without
    // re-parsing the model or resolving an external path again.
    std::vector<std::uint8_t> pixels;
};

struct ModelMaterial {
    std::string name;
    std::array<float, 4> base_color{1.0f, 1.0f, 1.0f, 1.0f};
    std::array<float, 3> emissive{0.0f, 0.0f, 0.0f};
    float metallic = 1.0f;
    float roughness = 1.0f;
    float alpha_cutoff = 0.5f;
    ModelAlphaMode alpha_mode = ModelAlphaMode::Opaque;
    bool double_sided = false;
    // -1 means the material does not reference that texture.
    int base_color_image = -1;
    int normal_image = -1;
    int emissive_image = -1;
};

// Skinned vertices use up to four weights. Joint indices are already remapped
// into the one supported skeleton's joint order.
struct ModelVertex {
    Vec3 position{};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    float u = 0.0f;
    float v = 0.0f;
    Vec3 tangent{1.0f, 0.0f, 0.0f};
    std::array<std::uint16_t, 4> joints{0, 0, 0, 0};
    std::array<float, 4> weights{0.0f, 0.0f, 0.0f, 0.0f};
};

struct ModelSubmeshRange {
    std::uint32_t first_index = 0;
    std::uint32_t index_count = 0;
    std::uint32_t material = 0;
};

struct ModelLod {
    // Indices into ModelAsset::vertices. LOD 0 preserves the authored index
    // order; higher LODs are discrete meshoptimizer results. Collision never
    // depends on this data.
    std::vector<std::uint32_t> indices;
    std::vector<ModelSubmeshRange> submeshes;
    float error = 0.0f;
};

enum class ModelSupportRole : uint8_t { None, Floor, Wall };

// A convex support patch in item-local space. Floor patches face upward; wall
// patches face horizontally. `boundary` is ordered around the patch and the
// region lies on the plane dot(normal, point) == offset.
struct ModelSupportRegion {
    ModelSupportRole role = ModelSupportRole::None;
    Vec3d normal{0.0, 1.0, 0.0};
    double offset = 0.0;
    std::vector<Vec3d> boundary;
};

enum class ModelColliderKind : uint8_t { Box, Hull };

// A physical collider inferred from a COLLIDER_* model node. Box colliders
// retain their oriented corners; every other shape stores a convex point hull.
// Both are physically solid. Support regions are exposed separately so a
// rounded cylinder top supports items across its disk without pretending the
// whole AABB is a table-top provider.
struct ModelCollider {
    std::string name;
    ModelSupportRole role = ModelSupportRole::None;
    ModelColliderKind kind = ModelColliderKind::Box;
    ModelBounds bounds{};
    std::array<Vec3d, 8> box{};
    std::vector<Vec3d> hull;
    std::vector<ModelSupportRegion> support_regions;
};

struct ModelDependency {
    std::string relative_path;
    std::uint64_t hash = 0;
};

struct ModelAnimation {
    std::string name;
    // When root motion extraction ran, `clip` is the in-place clip and
    // `motion` carries the fixed-step delta. Otherwise `motion` is null.
    std::shared_ptr<const animation::AnimationClipAsset> clip;
    std::shared_ptr<const animation::RootMotionClip> motion;
};

struct ModelAsset {
    std::string source_path;
    std::string content_hash;
    ModelSourceFormat format = ModelSourceFormat::Gltf;

    std::vector<ModelVertex> vertices;
    std::vector<ModelLod> lods;

    // Visible render geometry only. Collider helper nodes never contribute.
    ModelBounds render_bounds{};
    // The COLLIDER_BOUNDS marker resolved from its transformed mesh-local AABB.
    // Explicit item bounds may override it, but a marker still validates as a
    // box mesh and never becomes a physical collider.
    std::optional<ModelBounds> bounds_marker;

    std::vector<ModelCollider> colliders;
    std::vector<ModelMaterial> materials;
    std::vector<ModelImage> images;
    std::vector<ModelDependency> dependencies;

    std::shared_ptr<const animation::SkeletonAsset> skeleton;
    std::vector<ModelAnimation> animations;

    bool skinned() const { return skeleton != nullptr; }
};

// True when `point` lies on the support plane and inside its ordered convex
// boundary. Useful for placement tests and later Jolt support queries.
bool supportRegionContains(const ModelSupportRegion& region, const Vec3d& point,
                           double epsilon = 1e-5);

// Finds the first support region of `role` containing `point`, or null.
const ModelSupportRegion* findSupportRegion(const ModelCollider& collider,
                                            ModelSupportRole role,
                                            const Vec3d& point,
                                            double epsilon = 1e-5);

}  // namespace anym::render
