#include "animation/skeletal.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "ozz/animation/offline/animation_builder.h"
#include "ozz/animation/offline/motion_extractor.h"
#include "ozz/animation/offline/raw_animation.h"
#include "ozz/animation/offline/raw_skeleton.h"
#include "ozz/animation/offline/raw_track.h"
#include "ozz/animation/offline/skeleton_builder.h"
#include "ozz/animation/offline/track_builder.h"
#include "ozz/animation/runtime/animation.h"
#include "ozz/animation/runtime/blending_job.h"
#include "ozz/animation/runtime/local_to_model_job.h"
#include "ozz/animation/runtime/sampling_job.h"
#include "ozz/animation/runtime/skeleton.h"
#include "ozz/animation/runtime/skeleton_utils.h"
#include "ozz/animation/runtime/track.h"
#include "ozz/animation/runtime/track_sampling_job.h"
#include "ozz/base/maths/simd_math.h"
#include "ozz/base/maths/soa_transform.h"

namespace anym::animation {
namespace {

constexpr float kScaleEpsilon = 1e-6f;
constexpr float kQuaternionEpsilon = 1e-8f;

void setError(std::string* error, std::string message) {
    if (error) *error = std::move(message);
}

bool finiteRatio(float ratio) { return std::isfinite(ratio); }

float clamp01(float value) {
    if (!std::isfinite(value)) return 0.0f;
    return std::clamp(value, 0.0f, 1.0f);
}

bool validScale(const Vec3& scale) {
    return isFinite(scale) && scale.x > kScaleEpsilon &&
           scale.y > kScaleEpsilon && scale.z > kScaleEpsilon;
}

ozz::math::Float3 toOzz(const Vec3& value) {
    return {value.x, value.y, value.z};
}

ozz::math::Quaternion toOzz(const Quat& value) {
    return {value.x, value.y, value.z, value.w};
}

ozz::math::Transform toOzz(const Transform& value) {
    return {toOzz(value.translation), toOzz(normalized(value.rotation)),
            toOzz(value.scale)};
}

Vec3 fromOzz(const ozz::math::Float3& value) {
    return {value.x, value.y, value.z};
}

Quat fromOzz(const ozz::math::Quaternion& value) {
    return {value.x, value.y, value.z, value.w};
}

Transform fromOzz(const ozz::math::Transform& value) {
    return {fromOzz(value.translation), fromOzz(value.rotation),
            fromOzz(value.scale)};
}

Transform fromOzz(const ozz::math::Float4x4& matrix) {
    ozz::math::Transform transform;
    if (!ozz::math::ToAffine(matrix, &transform)) return {};
    return fromOzz(transform);
}

bool validateVectorKeys(const std::vector<VectorKey>& keys, float duration,
                        const char* label, int joint, std::string* error) {
    float previous = -1.0f;
    for (const auto& key : keys) {
        if (!std::isfinite(key.time) || key.time < 0.0f ||
            key.time > duration) {
            setError(error, std::string(label) + " key time is outside [0, " +
                                std::to_string(duration) + "] for joint " +
                                std::to_string(joint));
            return false;
        }
        if (key.time <= previous) {
            setError(error, std::string(label) +
                                " keys are not strictly ordered for joint " +
                                std::to_string(joint));
            return false;
        }
        if (!isFinite(key.value)) {
            setError(error, std::string(label) +
                                " key has a non-finite value for joint " +
                                std::to_string(joint));
            return false;
        }
        previous = key.time;
    }
    return true;
}

bool validateQuaternionKeys(const std::vector<QuaternionKey>& keys,
                            float duration, int joint, std::string* error) {
    float previous = -1.0f;
    for (const auto& key : keys) {
        if (!std::isfinite(key.time) || key.time < 0.0f ||
            key.time > duration) {
            setError(error, "rotation key time is outside [0, " +
                                std::to_string(duration) + "] for joint " +
                                std::to_string(joint));
            return false;
        }
        if (key.time <= previous) {
            setError(error,
                     "rotation keys are not strictly ordered for joint " +
                         std::to_string(joint));
            return false;
        }
        if (!isFinite(key.value)) {
            setError(error, "rotation key is non-finite for joint " +
                                std::to_string(joint));
            return false;
        }
        const float lengthSquared =
            key.value.x * key.value.x + key.value.y * key.value.y +
            key.value.z * key.value.z + key.value.w * key.value.w;
        if (!(lengthSquared > kQuaternionEpsilon)) {
            setError(error, "rotation key is degenerate for joint " +
                                std::to_string(joint));
            return false;
        }
        previous = key.time;
    }
    return true;
}

bool buildRawAnimation(const ozz::animation::Skeleton& skeleton,
                       const AnimationClipDefinition& definition,
                       ozz::animation::offline::RawAnimation* raw,
                       std::string* error) {
    if (!std::isfinite(definition.duration) || definition.duration <= 0.0f) {
        setError(error, "animation duration must be finite and positive");
        return false;
    }
    if (static_cast<int>(definition.tracks.size()) != skeleton.num_joints()) {
        setError(error, "animation has " +
                            std::to_string(definition.tracks.size()) +
                            " joint tracks but the skeleton has " +
                            std::to_string(skeleton.num_joints()));
        return false;
    }

    raw->duration = definition.duration;
    raw->name = definition.name.c_str();
    raw->tracks.resize(definition.tracks.size());

    for (int joint = 0; joint < skeleton.num_joints(); ++joint) {
        const auto& track = definition.tracks[static_cast<size_t>(joint)];
        auto& output = raw->tracks[static_cast<size_t>(joint)];
        const ozz::math::Transform rest =
            ozz::animation::GetJointRestPoseLocalSpace(skeleton, joint);

        if (!validateVectorKeys(track.translations, definition.duration,
                                "translation", joint, error) ||
            !validateVectorKeys(track.scales, definition.duration, "scale",
                                joint, error) ||
            !validateQuaternionKeys(track.rotations, definition.duration, joint,
                                    error)) {
            return false;
        }

        output.translations.resize(track.translations.size());
        for (size_t i = 0; i < track.translations.size(); ++i) {
            output.translations[i] = {
                track.translations[i].time,
                toOzz(track.translations[i].value),
            };
        }
        if (output.translations.empty()) {
            output.translations = {
                {0.0f, rest.translation},
                {definition.duration, rest.translation},
            };
        }

        output.rotations.resize(track.rotations.size());
        for (size_t i = 0; i < track.rotations.size(); ++i) {
            output.rotations[i] = {
                track.rotations[i].time,
                toOzz(normalized(track.rotations[i].value)),
            };
        }
        if (output.rotations.empty()) {
            output.rotations = {
                {0.0f, rest.rotation},
                {definition.duration, rest.rotation},
            };
        }

        output.scales.resize(track.scales.size());
        for (size_t i = 0; i < track.scales.size(); ++i) {
            output.scales[i] = {
                track.scales[i].time,
                toOzz(track.scales[i].value),
            };
        }
        if (output.scales.empty()) {
            output.scales = {
                {0.0f, rest.scale},
                {definition.duration, rest.scale},
            };
        }
    }

    if (!raw->Validate()) {
        setError(error, "ozz rejected the raw animation definition");
        return false;
    }
    return true;
}

AnimationClipDefinition toDefinition(
    const ozz::animation::offline::RawAnimation& raw,
    const std::string& fallback_name) {
    AnimationClipDefinition definition;
    definition.name = raw.name.empty() ? fallback_name : raw.name.c_str();
    definition.duration = raw.duration;
    definition.tracks.resize(raw.tracks.size());
    for (size_t joint = 0; joint < raw.tracks.size(); ++joint) {
        const auto& source = raw.tracks[joint];
        auto& target = definition.tracks[joint];
        target.translations.reserve(source.translations.size());
        for (const auto& key : source.translations)
            target.translations.push_back({key.time, fromOzz(key.value)});
        target.rotations.reserve(source.rotations.size());
        for (const auto& key : source.rotations)
            target.rotations.push_back(
                {key.time, normalized(fromOzz(key.value))});
        target.scales.reserve(source.scales.size());
        for (const auto& key : source.scales)
            target.scales.push_back({key.time, fromOzz(key.value)});
    }
    return definition;
}

MotionDelta relativeMotion(const MotionDelta& from, const MotionDelta& to) {
    return {
        {to.translation.x - from.translation.x,
         to.translation.y - from.translation.y,
         to.translation.z - from.translation.z},
        normalized(to.rotation * conjugate(from.rotation)),
    };
}

MotionDelta addMotion(const MotionDelta& a, const MotionDelta& b) {
    return {
        {a.translation.x + b.translation.x, a.translation.y + b.translation.y,
         a.translation.z + b.translation.z},
        normalized(b.rotation * a.rotation),
    };
}

}  // namespace

struct SkeletonAsset::Impl {
    std::string name;
    ozz::unique_ptr<ozz::animation::Skeleton> skeleton;
    std::vector<std::string> joint_names;
    std::vector<int> parents;
    std::vector<Transform> rest_poses;
    std::unordered_map<std::string, int> joint_by_name;
};

struct AnimationClipAsset::Impl {
    std::shared_ptr<const SkeletonAsset> skeleton;
    std::string name;
    ozz::unique_ptr<ozz::animation::Animation> animation;
};

struct Pose::Impl {
    explicit Impl(std::shared_ptr<const SkeletonAsset> source)
        : skeleton(std::move(source)),
          sampling(skeleton ? skeleton->jointCount() : 0) {
        if (!skeleton) return;
        model_matrices.resize(static_cast<size_t>(skeleton->jointCount()));
        model_transforms.resize(static_cast<size_t>(skeleton->jointCount()));
        local_transforms.resize(static_cast<size_t>(skeleton->jointCount()));
    }

    void reset(ozz::span<const ozz::math::SoaTransform> rest) {
        local.assign(rest.begin(), rest.end());
        markDirty();
    }

    void markDirty() {
        model_dirty = true;
        local_dirty = true;
    }

    std::shared_ptr<const SkeletonAsset> skeleton;
    std::vector<ozz::math::SoaTransform> local;
    ozz::animation::SamplingJob::Context sampling;
    std::vector<ozz::math::Float4x4> model_matrices;
    std::vector<Transform> model_transforms;
    std::vector<Transform> local_transforms;
    std::vector<ozz::animation::BlendingJob::Layer> blend_layers;
    std::vector<std::vector<ozz::math::SimdFloat4>> joint_weights;
    bool model_dirty = true;
    bool local_dirty = true;
};

struct RootMotionClip::Impl {
    ozz::unique_ptr<ozz::animation::Float3Track> position;
    ozz::unique_ptr<ozz::animation::QuaternionTrack> rotation;
    float duration = 0.0f;
    bool loops = false;
};

SkeletonAsset::SkeletonAsset() = default;
SkeletonAsset::~SkeletonAsset() = default;

AnimationClipAsset::AnimationClipAsset() = default;
AnimationClipAsset::~AnimationClipAsset() = default;

RootMotionClip::RootMotionClip() = default;
RootMotionClip::~RootMotionClip() = default;

std::shared_ptr<const SkeletonAsset> SkeletonAsset::build(
    const SkeletonDefinition& definition, std::string* error) {
    if (error) error->clear();
    if (definition.joints.empty()) {
        setError(error, "skeleton must contain at least one joint");
        return nullptr;
    }
    if (definition.joints.size() >
        static_cast<size_t>(ozz::animation::Skeleton::kMaxJoints)) {
        setError(error, "skeleton exceeds ozz's joint limit");
        return nullptr;
    }

    std::unordered_set<std::string> names;
    names.reserve(definition.joints.size());
    std::vector<std::vector<int>> children(definition.joints.size());
    std::vector<int> roots;
    for (int index = 0; index < static_cast<int>(definition.joints.size());
         ++index) {
        const auto& joint = definition.joints[static_cast<size_t>(index)];
        if (joint.name.empty()) {
            setError(error, "skeleton joint " + std::to_string(index) +
                                " has an empty name");
            return nullptr;
        }
        if (!names.insert(joint.name).second) {
            setError(error,
                     "duplicate skeleton joint name '" + joint.name + "'");
            return nullptr;
        }
        if (joint.parent < -1 || joint.parent >= index ||
            joint.parent >= static_cast<int>(definition.joints.size())) {
            setError(error, "joint '" + joint.name +
                                "' must reference an earlier parent");
            return nullptr;
        }
        if (!isFinite(joint.rest_pose) || !validScale(joint.rest_pose.scale)) {
            setError(error, "joint '" + joint.name +
                                "' has a non-finite or non-positive rest pose");
            return nullptr;
        }
        const float rotationLength =
            joint.rest_pose.rotation.x * joint.rest_pose.rotation.x +
            joint.rest_pose.rotation.y * joint.rest_pose.rotation.y +
            joint.rest_pose.rotation.z * joint.rest_pose.rotation.z +
            joint.rest_pose.rotation.w * joint.rest_pose.rotation.w;
        if (!(rotationLength > kQuaternionEpsilon)) {
            setError(error, "joint '" + joint.name +
                                "' has a degenerate rest rotation");
            return nullptr;
        }
        if (joint.parent < 0)
            roots.push_back(index);
        else
            children[static_cast<size_t>(joint.parent)].push_back(index);
    }

    ozz::animation::offline::RawSkeleton raw;
    const auto addJoint =
        [&](auto&& self, int index,
            ozz::animation::offline::RawSkeleton::Joint::Children& output)
        -> void {
        output.emplace_back();
        auto& target = output.back();
        const auto& source = definition.joints[static_cast<size_t>(index)];
        target.name = source.name.c_str();
        target.transform = toOzz(source.rest_pose);
        for (int child : children[static_cast<size_t>(index)])
            self(self, child, target.children);
    };
    for (int root : roots) addJoint(addJoint, root, raw.roots);

    if (!raw.Validate()) {
        setError(error, "ozz rejected the raw skeleton definition");
        return nullptr;
    }

    ozz::animation::offline::SkeletonBuilder builder;
    auto runtime = builder(raw);
    if (!runtime) {
        setError(error, "ozz failed to build the runtime skeleton");
        return nullptr;
    }
    if (runtime->num_joints() != static_cast<int>(definition.joints.size())) {
        setError(error, "ozz flattened a different number of skeleton joints");
        return nullptr;
    }

    auto asset = std::shared_ptr<SkeletonAsset>(new SkeletonAsset());
    asset->impl_ = std::make_unique<Impl>();
    auto& impl = *asset->impl_;
    impl.name = definition.name;
    impl.skeleton = std::move(runtime);
    impl.joint_names.resize(definition.joints.size());
    impl.parents.resize(definition.joints.size());
    impl.rest_poses.resize(definition.joints.size());
    impl.joint_by_name.reserve(definition.joints.size());

    const auto runtime_names = impl.skeleton->joint_names();
    const auto runtime_parents = impl.skeleton->joint_parents();
    for (int index = 0; index < static_cast<int>(definition.joints.size());
         ++index) {
        const auto& source = definition.joints[static_cast<size_t>(index)];
        if (std::string_view(runtime_names[static_cast<size_t>(index)]) !=
            source.name) {
            setError(error,
                     "ozz reordered skeleton joint '" + source.name + "'");
            return nullptr;
        }
        if (runtime_parents[static_cast<size_t>(index)] != source.parent) {
            setError(error,
                     "ozz changed the parent of joint '" + source.name + "'");
            return nullptr;
        }
        impl.joint_names[static_cast<size_t>(index)] = source.name;
        impl.parents[static_cast<size_t>(index)] = source.parent;
        impl.rest_poses[static_cast<size_t>(index)] = source.rest_pose;
        impl.rest_poses[static_cast<size_t>(index)].rotation =
            normalized(source.rest_pose.rotation);
        impl.joint_by_name.emplace(source.name, index);
    }
    return asset;
}

const std::string& SkeletonAsset::name() const { return impl_->name; }

int SkeletonAsset::jointCount() const { return impl_->skeleton->num_joints(); }

int SkeletonAsset::findJoint(std::string_view name) const {
    const auto found = impl_->joint_by_name.find(std::string(name));
    return found == impl_->joint_by_name.end() ? -1 : found->second;
}

std::string_view SkeletonAsset::jointName(int joint) const {
    if (joint < 0 || joint >= jointCount())
        throw std::out_of_range("skeleton joint index");
    return impl_->joint_names[static_cast<size_t>(joint)];
}

int SkeletonAsset::parent(int joint) const {
    if (joint < 0 || joint >= jointCount())
        throw std::out_of_range("skeleton joint index");
    return impl_->parents[static_cast<size_t>(joint)];
}

const Transform& SkeletonAsset::restPose(int joint) const {
    if (joint < 0 || joint >= jointCount())
        throw std::out_of_range("skeleton joint index");
    return impl_->rest_poses[static_cast<size_t>(joint)];
}

std::shared_ptr<const AnimationClipAsset> AnimationClipAsset::build(
    std::shared_ptr<const SkeletonAsset> skeleton,
    const AnimationClipDefinition& definition, std::string* error) {
    if (error) error->clear();
    if (!skeleton) {
        setError(error, "animation clip requires a skeleton");
        return nullptr;
    }

    ozz::animation::offline::RawAnimation raw;
    if (!buildRawAnimation(*skeleton->impl_->skeleton, definition, &raw, error))
        return nullptr;

    ozz::animation::offline::AnimationBuilder builder;
    auto animation = builder(raw);
    if (!animation) {
        setError(error, "ozz failed to build the runtime animation");
        return nullptr;
    }
    if (animation->num_tracks() != skeleton->jointCount()) {
        setError(error, "runtime animation does not match skeleton joints");
        return nullptr;
    }

    auto asset = std::shared_ptr<AnimationClipAsset>(new AnimationClipAsset());
    asset->impl_ = std::make_unique<Impl>();
    asset->impl_->skeleton = std::move(skeleton);
    asset->impl_->name = definition.name;
    asset->impl_->animation = std::move(animation);
    return asset;
}

const std::string& AnimationClipAsset::name() const { return impl_->name; }

float AnimationClipAsset::duration() const {
    return impl_->animation->duration();
}

int AnimationClipAsset::trackCount() const {
    return impl_->animation->num_tracks();
}

const SkeletonAsset& AnimationClipAsset::skeleton() const {
    return *impl_->skeleton;
}

const std::shared_ptr<const SkeletonAsset>& AnimationClipAsset::skeletonRef()
    const {
    return impl_->skeleton;
}

Pose::Pose(std::shared_ptr<const SkeletonAsset> skeleton)
    : impl_(std::make_unique<Impl>(std::move(skeleton))) {
    if (!impl_->skeleton)
        throw std::invalid_argument("Pose requires a skeleton");
    resetToRest();
}

Pose::~Pose() = default;
Pose::Pose(Pose&&) noexcept = default;
Pose& Pose::operator=(Pose&&) noexcept = default;

const SkeletonAsset& Pose::skeleton() const { return *impl_->skeleton; }

void Pose::resetToRest() {
    impl_->reset(impl_->skeleton->impl_->skeleton->joint_rest_poses());
}

bool Pose::sample(const AnimationClipAsset& clip, float time_ratio) {
    if (!finiteRatio(time_ratio)) return false;
    if (clip.impl_->skeleton.get() != impl_->skeleton.get()) return false;

    resetToRest();
    ozz::animation::SamplingJob job;
    job.animation = clip.impl_->animation.get();
    job.context = &impl_->sampling;
    job.ratio = clamp01(time_ratio);
    job.output = ozz::make_span(impl_->local);
    if (!job.Run()) return false;
    impl_->markDirty();
    return true;
}

bool Pose::blend(std::span<const BlendLayer> layers) {
    if (layers.empty()) {
        resetToRest();
        return true;
    }

    float total_weight = 0.0f;
    for (const auto& layer : layers) {
        if (!layer.pose || layer.pose == this) return false;
        if (layer.pose->impl_->skeleton.get() != impl_->skeleton.get())
            return false;
        if (!std::isfinite(layer.weight)) return false;
        if (!layer.joint_weights.empty() &&
            layer.joint_weights.size() !=
                static_cast<size_t>(skeleton().jointCount()))
            return false;
        if (layer.weight > 0.0f) total_weight += layer.weight;
    }

    if (!(total_weight > 0.0f)) {
        resetToRest();
        return true;
    }

    const float inverse_weight = 1.0f / total_weight;
    impl_->blend_layers.clear();
    impl_->blend_layers.reserve(layers.size());
    impl_->joint_weights.resize(layers.size());

    const int num_soa = impl_->skeleton->impl_->skeleton->num_soa_joints();
    for (size_t layer_index = 0; layer_index < layers.size(); ++layer_index) {
        const auto& source = layers[layer_index];
        if (!(source.weight > 0.0f)) continue;

        ozz::animation::BlendingJob::Layer layer;
        layer.weight = source.weight * inverse_weight;
        layer.transform = ozz::make_span(source.pose->impl_->local);

        auto& weights = impl_->joint_weights[layer_index];
        if (!source.joint_weights.empty()) {
            weights.resize(static_cast<size_t>(num_soa));
            for (int soa = 0; soa < num_soa; ++soa) {
                float values[4] = {1.0f, 1.0f, 1.0f, 1.0f};
                for (int lane = 0; lane < 4; ++lane) {
                    const int joint = soa * 4 + lane;
                    if (joint >= skeleton().jointCount()) continue;
                    const float value =
                        source.joint_weights[static_cast<size_t>(joint)];
                    if (!std::isfinite(value)) return false;
                    values[lane] = std::max(0.0f, value);
                }
                weights[static_cast<size_t>(soa)] =
                    ozz::math::simd_float4::Load(values[0], values[1],
                                                 values[2], values[3]);
            }
            layer.joint_weights = ozz::make_span(weights);
        }
        impl_->blend_layers.push_back(layer);
    }

    if (impl_->blend_layers.empty()) {
        resetToRest();
        return true;
    }

    ozz::animation::BlendingJob job;
    job.threshold = 0.1f;
    job.layers = ozz::make_span(impl_->blend_layers);
    job.rest_pose = impl_->skeleton->impl_->skeleton->joint_rest_poses();
    job.output = ozz::make_span(impl_->local);
    if (!job.Run()) return false;
    impl_->markDirty();
    return true;
}

const std::vector<Transform>& Pose::localTransforms() const {
    if (impl_->local_dirty) {
        for (int joint = 0; joint < skeleton().jointCount(); ++joint) {
            const size_t soa_index = static_cast<size_t>(joint / 4);
            const int lane = joint % 4;
            const auto& soa = impl_->local[soa_index];
            const auto laneValue = [lane](const ozz::math::SimdFloat4& value) {
                switch (lane) {
                    case 0:
                        return ozz::math::GetX(value);
                    case 1:
                        return ozz::math::GetY(value);
                    case 2:
                        return ozz::math::GetZ(value);
                    default:
                        return ozz::math::GetW(value);
                }
            };
            Transform transform;
            transform.translation = {laneValue(soa.translation.x),
                                     laneValue(soa.translation.y),
                                     laneValue(soa.translation.z)};
            transform.rotation = {
                laneValue(soa.rotation.x), laneValue(soa.rotation.y),
                laneValue(soa.rotation.z), laneValue(soa.rotation.w)};
            transform.scale = {laneValue(soa.scale.x), laneValue(soa.scale.y),
                               laneValue(soa.scale.z)};
            impl_->local_transforms[static_cast<size_t>(joint)] = transform;
        }
        impl_->local_dirty = false;
    }
    return impl_->local_transforms;
}

const std::vector<Transform>& Pose::modelTransforms() const {
    if (impl_->model_dirty) {
        ozz::animation::LocalToModelJob job;
        job.skeleton = impl_->skeleton->impl_->skeleton.get();
        job.input = ozz::make_span(impl_->local);
        job.output = ozz::make_span(impl_->model_matrices);
        if (!job.Run()) {
            impl_->model_transforms.assign(
                static_cast<size_t>(skeleton().jointCount()), Transform{});
        } else {
            for (int joint = 0; joint < skeleton().jointCount(); ++joint) {
                impl_->model_transforms[static_cast<size_t>(joint)] =
                    fromOzz(impl_->model_matrices[static_cast<size_t>(joint)]);
            }
        }
        impl_->model_dirty = false;
    }
    return impl_->model_transforms;
}

std::optional<Transform> Pose::jointModelTransform(
    std::string_view name) const {
    const int joint = skeleton().findJoint(name);
    if (joint < 0) return std::nullopt;
    return modelTransforms()[static_cast<size_t>(joint)];
}

std::optional<Transform> Pose::attachmentTransform(
    std::string_view joint_name, const Transform& local) const {
    const auto joint = jointModelTransform(joint_name);
    if (!joint) return std::nullopt;
    return compose(*joint, local);
}

RootMotionExtractionResult RootMotionClip::extract(
    std::shared_ptr<const SkeletonAsset> skeleton,
    const AnimationClipDefinition& definition,
    const RootMotionExtractionSettings& settings) {
    RootMotionExtractionResult result;
    if (!skeleton) {
        setError(&result.error, "root motion requires a skeleton");
        return result;
    }
    if (settings.root_joint < 0 ||
        settings.root_joint >= skeleton->jointCount()) {
        setError(&result.error, "root motion joint is out of range");
        return result;
    }

    ozz::animation::offline::RawAnimation raw;
    if (!buildRawAnimation(*skeleton->impl_->skeleton, definition, &raw,
                           &result.error))
        return result;

    ozz::animation::offline::MotionExtractor extractor;
    extractor.root_joint = settings.root_joint;
    extractor.position_settings.x = settings.position_x;
    extractor.position_settings.y = settings.position_y;
    extractor.position_settings.z = settings.position_z;
    extractor.position_settings.reference =
        ozz::animation::offline::MotionExtractor::Reference::kSkeleton;
    extractor.position_settings.bake = true;
    extractor.position_settings.loop = settings.loop;
    extractor.rotation_settings.x = settings.rotation_x;
    extractor.rotation_settings.y = settings.rotation_y;
    extractor.rotation_settings.z = settings.rotation_z;
    extractor.rotation_settings.reference =
        ozz::animation::offline::MotionExtractor::Reference::kSkeleton;
    extractor.rotation_settings.bake = true;
    extractor.rotation_settings.loop = settings.loop;

    ozz::animation::offline::RawFloat3Track position;
    ozz::animation::offline::RawQuaternionTrack rotation;
    ozz::animation::offline::RawAnimation in_place;
    if (!extractor(raw, *skeleton->impl_->skeleton, &position, &rotation,
                   &in_place)) {
        setError(&result.error, "ozz failed to extract root motion");
        return result;
    }

    const AnimationClipDefinition in_place_definition =
        toDefinition(in_place, definition.name);
    result.in_place = AnimationClipAsset::build(
        std::move(skeleton), in_place_definition, &result.error);
    if (!result.in_place) return result;

    ozz::animation::offline::TrackBuilder track_builder;
    auto position_track = track_builder(position);
    auto rotation_track = track_builder(rotation);
    if (!position_track || !rotation_track) {
        setError(&result.error, "ozz failed to build root motion tracks");
        result.in_place.reset();
        return result;
    }

    auto motion = std::shared_ptr<RootMotionClip>(new RootMotionClip());
    motion->impl_ = std::make_unique<RootMotionClip::Impl>();
    motion->impl_->position = std::move(position_track);
    motion->impl_->rotation = std::move(rotation_track);
    motion->impl_->duration = definition.duration;
    motion->impl_->loops = settings.loop || settings.cyclic;
    result.motion = std::move(motion);
    return result;
}

float RootMotionClip::duration() const { return impl_->duration; }

bool RootMotionClip::loops() const { return impl_->loops; }

MotionDelta RootMotionClip::sample(float time_ratio) const {
    const float ratio = clamp01(time_ratio);

    ozz::math::Float3 translation;
    ozz::animation::Float3TrackSamplingJob position_job;
    position_job.track = impl_->position.get();
    position_job.result = &translation;
    position_job.ratio = ratio;
    if (!position_job.Run()) return {};

    ozz::math::Quaternion rotation;
    ozz::animation::QuaternionTrackSamplingJob rotation_job;
    rotation_job.track = impl_->rotation.get();
    rotation_job.result = &rotation;
    rotation_job.ratio = ratio;
    if (!rotation_job.Run()) return {};

    return {fromOzz(translation), normalized(fromOzz(rotation))};
}

MotionDelta RootMotionClip::delta(float from_ratio, float to_ratio,
                                  bool wrap) const {
    const float from = clamp01(from_ratio);
    const float to = clamp01(to_ratio);
    if (wrap && impl_->loops && to < from) {
        const MotionDelta start = sample(0.0f);
        const MotionDelta end = sample(1.0f);
        return addMotion(relativeMotion(sample(from), end),
                         relativeMotion(start, sample(to)));
    }
    return relativeMotion(sample(from), sample(to));
}

MotionDelta RootMotionClip::cycleDelta() const {
    return relativeMotion(sample(0.0f), sample(1.0f));
}

}  // namespace anym::animation
