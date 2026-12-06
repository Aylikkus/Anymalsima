#pragma once

#include <algorithm>
#include <optional>

#include "render/model_asset.hpp"

namespace anym::render {

// meshoptimizer reports error relative to the largest extent. Keep the same
// one-pixel error budget for every model and choose the coarsest qualifying
// LOD.
inline std::optional<size_t> selectModelLod(const ModelAsset& model,
                                            double projectedPixels) {
    if (projectedPixels < 0.75 || model.lods.empty()) return std::nullopt;
    if (projectedPixels >= 64.0) return 0;
    for (size_t i = model.lods.size() - 1; i > 0; --i) {
        if (model.lods[i].error * projectedPixels <= 1.0) return i;
    }
    return 0;
}

// Rest mesh vertices are already baked into model coordinates by the importer.
inline ModelVertex skinModelVertex(
    ModelVertex vertex, std::span<const animation::Transform> rest,
    std::span<const animation::Transform> animated) {
    const auto source = vertex;
    vertex.position = vertex.normal = vertex.tangent = {};
    float total = 0;
    for (size_t i = 0; i < source.weights.size(); ++i) {
        const float weight = source.weights[i];
        if (weight <= 0) continue;
        const auto& bind = rest[source.joints[i]];
        const auto& posed = animated[source.joints[i]];
        const auto inverseRotation = animation::conjugate(bind.rotation);
        const Vec3 local = animation::rotate(
            inverseRotation, source.position - bind.translation);
        const Vec3 scale{posed.scale.x / bind.scale.x,
                         posed.scale.y / bind.scale.y,
                         posed.scale.z / bind.scale.z};
        const auto scaled = [&](Vec3 v) {
            return Vec3{v.x * scale.x, v.y * scale.y, v.z * scale.z};
        };
        const Vec3 normal = animation::rotate(inverseRotation, source.normal);
        const auto unscale = [](float value, float factor) {
            return std::abs(factor) > 1e-6f ? value / factor : 0.f;
        };
        vertex.position = vertex.position +
                          (animation::rotate(posed.rotation, scaled(local)) +
                           posed.translation) *
                              weight;
        vertex.normal =
            vertex.normal +
            animation::rotate(posed.rotation, {unscale(normal.x, scale.x),
                                               unscale(normal.y, scale.y),
                                               unscale(normal.z, scale.z)}) *
                weight;
        vertex.tangent =
            vertex.tangent +
            animation::rotate(
                posed.rotation,
                scaled(animation::rotate(inverseRotation, source.tangent))) *
                weight;
        total += weight;
    }
    return total > 0 ? vertex : source;
}

// The debug actor can provide the same named socket a skeletal actor resolves
// from its pose once its mesh is present.
inline std::optional<animation::Transform> modelAttachment(
    const animation::Pose* pose, std::string_view name,
    const animation::Transform& local, const animation::Transform& debugHand) {
    if (pose) return pose->attachmentTransform(name, local);
    if (name == "hand_right") return animation::compose(debugHand, local);
    return std::nullopt;
}

}  // namespace anym::render
