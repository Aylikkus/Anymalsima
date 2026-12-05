#pragma once

// Engine-owned skeletal animation assets and runtime poses.
//
// This header deliberately exposes neutral engine types only. ozz-animation
// stays behind the implementation boundary so gameplay, rendering and tools do
// not inherit its headers or ownership rules. Assets are immutable after
// construction and may be shared between actors on any thread; a Pose owns the
// per-actor buckets needed by sampling and blending.

#include <cmath>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/geometry.hpp"

namespace anym::animation {

struct Quat {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 1.0f;
};

inline bool isFinite(const Quat& q) {
    return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) &&
           std::isfinite(q.w);
}

inline Quat conjugate(const Quat& q) { return {-q.x, -q.y, -q.z, q.w}; }

inline Quat normalized(const Quat& q) {
    const float lengthSquared = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
    if (!(lengthSquared > 1e-12f)) return {};
    const float inverse = 1.0f / std::sqrt(lengthSquared);
    return {q.x * inverse, q.y * inverse, q.z * inverse, q.w * inverse};
}

inline Quat operator*(const Quat& a, const Quat& b) {
    return {
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y + a.y * b.w + a.z * b.x - a.x * b.z,
        a.w * b.z + a.z * b.w + a.x * b.y - a.y * b.x,
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
    };
}

inline Vec3 rotate(const Quat& q, const Vec3& v) {
    const Vec3 axis{q.x, q.y, q.z};
    const Vec3 cross{axis.y * v.z - axis.z * v.y, axis.z * v.x - axis.x * v.z,
                     axis.x * v.y - axis.y * v.x};
    const Vec3 secondCross{axis.y * cross.z - axis.z * cross.y,
                           axis.z * cross.x - axis.x * cross.z,
                           axis.x * cross.y - axis.y * cross.x};
    return {v.x + 2.0f * (q.w * cross.x + secondCross.x),
            v.y + 2.0f * (q.w * cross.y + secondCross.y),
            v.z + 2.0f * (q.w * cross.z + secondCross.z)};
}

// Affine transform with a separate translation, rotation and scale. Scale is
// stored for completeness, but attachments and skeletal composition assume
// uniform scale for their translation component.
struct Transform {
    Vec3 translation{};
    Quat rotation{};
    Vec3 scale{1.0f, 1.0f, 1.0f};
};

inline bool isFinite(const Vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

inline bool isFinite(const Transform& transform) {
    return isFinite(transform.translation) && isFinite(transform.rotation) &&
           isFinite(transform.scale);
}

inline Transform compose(const Transform& parent, const Transform& local) {
    const Vec3 scaled{local.translation.x * parent.scale.x,
                      local.translation.y * parent.scale.y,
                      local.translation.z * parent.scale.z};
    const Vec3 rotated = rotate(parent.rotation, scaled);
    return {
        {parent.translation.x + rotated.x, parent.translation.y + rotated.y,
         parent.translation.z + rotated.z},
        normalized(parent.rotation * local.rotation),
        {parent.scale.x * local.scale.x, parent.scale.y * local.scale.y,
         parent.scale.z * local.scale.z},
    };
}

struct JointDefinition {
    std::string name;
    // Parent joint index in skeleton depth-first order, or -1 for a root.
    // Parents must precede their children.
    int parent = -1;
    Transform rest_pose{};
};

struct SkeletonDefinition {
    std::string name;
    std::vector<JointDefinition> joints;
};

struct VectorKey {
    float time = 0.0f;
    Vec3 value{};
};

struct QuaternionKey {
    float time = 0.0f;
    Quat value{};
};

struct JointTrackDefinition {
    // Keys are local-space and strictly ordered by time. Empty tracks keep the
    // joint at its skeleton rest pose.
    std::vector<VectorKey> translations;
    std::vector<QuaternionKey> rotations;
    std::vector<VectorKey> scales;
};

struct AnimationClipDefinition {
    std::string name;
    float duration = 1.0f;
    // One entry per skeleton joint, in skeleton order. Use an empty entry for
    // an unanimated joint.
    std::vector<JointTrackDefinition> tracks;
};

class AnimationClipAsset;
class Pose;
class RootMotionClip;

class SkeletonAsset {
   public:
    // Returns an immutable skeleton, or null with a diagnostic in `error`.
    static std::shared_ptr<const SkeletonAsset> build(
        const SkeletonDefinition& definition, std::string* error = nullptr);

    ~SkeletonAsset();
    SkeletonAsset(const SkeletonAsset&) = delete;
    SkeletonAsset& operator=(const SkeletonAsset&) = delete;

    const std::string& name() const;
    int jointCount() const;

    // Case-sensitive lookup. Returns -1 when no joint has the name.
    int findJoint(std::string_view name) const;
    std::string_view jointName(int joint) const;
    int parent(int joint) const;
    const Transform& restPose(int joint) const;

   private:
    friend class AnimationClipAsset;
    friend class Pose;
    friend class RootMotionClip;

    SkeletonAsset();

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class AnimationClipAsset {
   public:
    // The clip remains tied to `skeleton`; a mismatched runtime skeleton is
    // rejected by Pose::sample instead of silently sampling the wrong joints.
    static std::shared_ptr<const AnimationClipAsset> build(
        std::shared_ptr<const SkeletonAsset> skeleton,
        const AnimationClipDefinition& definition,
        std::string* error = nullptr);

    ~AnimationClipAsset();
    AnimationClipAsset(const AnimationClipAsset&) = delete;
    AnimationClipAsset& operator=(const AnimationClipAsset&) = delete;

    const std::string& name() const;
    float duration() const;
    int trackCount() const;
    const SkeletonAsset& skeleton() const;
    const std::shared_ptr<const SkeletonAsset>& skeletonRef() const;

   private:
    friend class Pose;
    friend class RootMotionClip;

    AnimationClipAsset();

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct BlendLayer {
    const Pose* pose = nullptr;
    // Negative weights contribute nothing. Positive weights are normalized
    // across the layers before blending; non-finite weights are rejected.
    float weight = 0.0f;
    // Optional per-joint weights, one per skeleton joint. Empty means every
    // joint uses the layer weight. Negative values are treated as zero.
    std::span<const float> joint_weights{};
};

// One actor's local-space pose, sampling context and cached model-space
// transforms. A pose is not thread-safe; separate actors own separate poses,
// while immutable assets may be shared freely.
class Pose {
   public:
    explicit Pose(std::shared_ptr<const SkeletonAsset> skeleton);
    ~Pose();
    Pose(Pose&&) noexcept;
    Pose& operator=(Pose&&) noexcept;
    Pose(const Pose&) = delete;
    Pose& operator=(const Pose&) = delete;

    const SkeletonAsset& skeleton() const;

    void resetToRest();

    // Samples `clip` at a clamped [0,1] time ratio. Returns false for a
    // mismatched skeleton or non-finite ratio.
    bool sample(const AnimationClipAsset& clip, float time_ratio);

    // Blends source poses. An empty set or a non-positive total weight yields
    // the rest pose. Zero/partial weights are normalized, so (0.2, 0.3)
    // produces the same pose as (0.4, 0.6). `this` may not also be a layer.
    bool blend(std::span<const BlendLayer> layers);

    const std::vector<Transform>& localTransforms() const;
    // Model-space transforms for the current local pose. Computed lazily and
    // cached until the next sampling or blend.
    const std::vector<Transform>& modelTransforms() const;

    std::optional<Transform> jointModelTransform(std::string_view name) const;

    // Composes a named joint's model transform with a local attachment. Missing
    // joints return nullopt. The result is in model space.
    std::optional<Transform> attachmentTransform(std::string_view joint_name,
                                                 const Transform& local) const;

   private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct MotionDelta {
    Vec3 translation{};
    Quat rotation{};
};

struct RootMotionExtractionSettings {
    int root_joint = 0;
    bool position_x = true;
    bool position_y = false;
    bool position_z = true;
    bool rotation_x = false;
    bool rotation_y = true;
    bool rotation_z = false;
    // Distributes the difference between the first and last extracted keys so
    // the clip loops without accumulating motion. When false, the motion track
    // keeps its net displacement and full cycles can accumulate.
    bool loop = false;
    // Treat the clip as cyclic for delta sampling. A wrapped delta then
    // includes the track's net cycle displacement even when `loop` is false.
    bool cyclic = false;
};

struct RootMotionExtractionResult {
    std::shared_ptr<const AnimationClipAsset> in_place;
    std::shared_ptr<const RootMotionClip> motion;
    std::string error;

    explicit operator bool() const { return in_place && motion; }
};

class RootMotionClip {
   public:
    // Extracts root motion offline, returning an in-place clip and a runtime
    // motion track. The animation module never writes Jolt state; callers feed
    // MotionDelta through their character controller's fixed-step sweep.
    static RootMotionExtractionResult extract(
        std::shared_ptr<const SkeletonAsset> skeleton,
        const AnimationClipDefinition& definition,
        const RootMotionExtractionSettings& settings = {});

    ~RootMotionClip();
    RootMotionClip(const RootMotionClip&) = delete;
    RootMotionClip& operator=(const RootMotionClip&) = delete;

    float duration() const;
    // True when deltas may wrap across the clip seam.
    bool loops() const;

    // Absolute extracted motion at a clamped [0,1] ratio. Translation is in
    // metres; rotation is a normalized quaternion.
    MotionDelta sample(float time_ratio) const;

    // Motion between two ratios. With `wrap` and a looping track, a decreasing
    // ratio crosses the loop seam and includes the full cycle displacement.
    MotionDelta delta(float from_ratio, float to_ratio, bool wrap = true) const;

    // Total displacement of one full cycle. Zero for a loopified track.
    MotionDelta cycleDelta() const;

   private:
    RootMotionClip();

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace anym::animation
