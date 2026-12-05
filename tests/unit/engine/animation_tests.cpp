#include <array>
#include <cmath>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "animation/locomotion.hpp"
#include "animation/skeletal.hpp"
#include "animation/tween.hpp"
#include "test.hpp"

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kEpsilon = 2e-3f;

void require(bool condition, const std::string& context = "") {
    if (condition) return;
    throw std::runtime_error(context.empty() ? "check failed" : context);
}

template <typename T>
void require(const T& value, const std::string& context = "") {
    require(bool(value), context);
}

void near(float actual, float expected, const std::string& context) {
    if (std::abs(actual - expected) <= kEpsilon) return;
    std::ostringstream message;
    message << context << ": expected " << expected << ", actual " << actual;
    throw std::runtime_error(message.str());
}

void near(const Vec3& actual, const Vec3& expected,
          const std::string& context) {
    near(actual.x, expected.x, context + " x");
    near(actual.y, expected.y, context + " y");
    near(actual.z, expected.z, context + " z");
}

void near(const anym::animation::Quat& actual,
          const anym::animation::Quat& expected, const std::string& context) {
    near(actual.x, expected.x, context + " x");
    near(actual.y, expected.y, context + " y");
    near(actual.z, expected.z, context + " z");
    near(actual.w, expected.w, context + " w");
}

anym::animation::Quat yawDegrees(float degrees) {
    const float half = degrees * kPi / 360.0f;
    return {0.0f, std::sin(half), 0.0f, std::cos(half)};
}

anym::animation::SkeletonDefinition makeSkeletonDefinition() {
    anym::animation::SkeletonDefinition definition;
    definition.name = "test_skeleton";

    anym::animation::JointDefinition root;
    root.name = "root";
    root.rest_pose.translation = {0.0f, 0.0f, 0.0f};

    anym::animation::JointDefinition hand;
    hand.name = "hand";
    hand.parent = 0;
    hand.rest_pose.translation = {1.0f, 0.0f, 0.0f};

    definition.joints = {root, hand};
    return definition;
}

anym::animation::AnimationClipDefinition makeWaveClip() {
    anym::animation::AnimationClipDefinition clip;
    clip.name = "wave";
    clip.duration = 2.0f;
    clip.tracks.resize(2);
    clip.tracks[0].translations = {
        {0.0f, {0.0f, 0.0f, 0.0f}},
        {2.0f, {0.0f, 2.0f, 0.0f}},
    };
    clip.tracks[1].rotations = {
        {0.0f, {}},
        {2.0f, yawDegrees(90.0f)},
    };
    return clip;
}

struct TestRig {
    std::shared_ptr<const anym::animation::SkeletonAsset> skeleton;
    std::shared_ptr<const anym::animation::AnimationClipAsset> wave;
};

TestRig makeRig() {
    TestRig rig;
    rig.skeleton =
        anym::animation::SkeletonAsset::build(makeSkeletonDefinition());
    if (!rig.skeleton)
        throw std::runtime_error("failed to build test skeleton");
    rig.wave = anym::animation::AnimationClipAsset::build(rig.skeleton,
                                                          makeWaveClip());
    if (!rig.wave) throw std::runtime_error("failed to build test clip");
    return rig;
}

std::shared_ptr<const anym::animation::AnimationClipAsset> makeLoopClip(
    const std::shared_ptr<const anym::animation::SkeletonAsset>& skeleton,
    const std::string& name, float hand_y) {
    anym::animation::AnimationClipDefinition clip;
    clip.name = name;
    clip.duration = 1.0f;
    clip.tracks.resize(2);
    clip.tracks[1].translations = {
        {0.0f, {1.0f, 0.0f, 0.0f}},
        {1.0f, {1.0f, hand_y, 0.0f}},
    };
    auto asset = anym::animation::AnimationClipAsset::build(skeleton, clip);
    if (!asset) throw std::runtime_error("failed to build loop clip " + name);
    return asset;
}

void checkFinite(const anym::animation::Transform& transform,
                 const std::string& context) {
    require(anym::animation::isFinite(transform));
    near(transform.scale.x, 1.0f, context + " scale x");
    near(transform.scale.y, 1.0f, context + " scale y");
    near(transform.scale.z, 1.0f, context + " scale z");
}

}  // namespace

TEST(skeletal_sampling_known_transforms) {
    const TestRig rig = makeRig();
    EQUAL(rig.skeleton->name(), "test_skeleton", "skeleton name");
    EQUAL(rig.skeleton->jointCount(), 2, "skeleton joint count");
    EQUAL(rig.skeleton->findJoint("hand"), 1, "named joint lookup");
    EQUAL(rig.skeleton->findJoint("missing"), -1, "missing joint lookup");
    EQUAL(rig.skeleton->parent(1), 0, "joint parent");

    anym::animation::Pose pose(rig.skeleton);
    require(pose.sample(*rig.wave, 0.5f), "sample midpoint");

    const auto& local = pose.localTransforms();
    near(local[0].translation, {0.0f, 1.0f, 0.0f}, "root local translation");
    near(local[1].translation, {1.0f, 0.0f, 0.0f}, "static hand rest");
    near(local[1].rotation, yawDegrees(45.0f), "hand midpoint rotation");

    const auto& model = pose.modelTransforms();
    near(model[0].translation, {0.0f, 1.0f, 0.0f}, "root model translation");
    near(model[1].translation, {1.0f, 1.0f, 0.0f}, "hand model translation");
    near(model[1].rotation, yawDegrees(45.0f), "hand model rotation");

    require(!pose.sample(*rig.wave, std::nanf("")), "reject non-finite ratio");
    require(pose.sample(*rig.wave, -10.0f), "clamp low ratio");
    near(pose.localTransforms()[0].translation.y, 0.0f,
         "clamped low ratio translation");
    require(pose.sample(*rig.wave, 10.0f), "clamp high ratio");
    near(pose.localTransforms()[0].translation.y, 2.0f,
         "clamped high ratio translation");
}

TEST(skeletal_blend_normalizes_and_crossfades) {
    const TestRig rig = makeRig();
    anym::animation::Pose from(rig.skeleton);
    anym::animation::Pose to(rig.skeleton);
    anym::animation::Pose output(rig.skeleton);
    require(from.sample(*rig.wave, 0.0f), "sample from");
    require(to.sample(*rig.wave, 1.0f), "sample to");

    std::vector<anym::animation::BlendLayer> partial = {
        {&from, 0.2f},
        {&to, 0.3f},
    };
    require(output.blend(partial), "blend partial weights");
    const auto partial_pose = output.localTransforms();

    std::vector<anym::animation::BlendLayer> normalized = {
        {&from, 0.4f},
        {&to, 0.6f},
    };
    require(output.blend(normalized), "blend normalized weights");
    const auto normalized_pose = output.localTransforms();
    for (size_t joint = 0; joint < partial_pose.size(); ++joint) {
        near(normalized_pose[joint].translation,
             partial_pose[joint].translation, "normalized translation");
        near(normalized_pose[joint].rotation, partial_pose[joint].rotation,
             "normalized rotation");
    }

    std::vector<anym::animation::BlendLayer> zero = {
        {&from, 0.0f},
        {&to, 0.0f},
    };
    require(output.blend(zero), "blend zero weights");
    for (size_t joint = 0; joint < output.localTransforms().size(); ++joint) {
        near(output.localTransforms()[joint].rotation, {}, "zero weight rest");
    }
    near(output.localTransforms()[1].translation, {1.0f, 0.0f, 0.0f},
         "zero weight keeps rest translation");

    std::vector<anym::animation::BlendLayer> start = {{&from, 1.0f}};
    require(output.blend(start), "cross-fade start");
    for (size_t joint = 0; joint < from.localTransforms().size(); ++joint) {
        near(output.localTransforms()[joint].translation,
             from.localTransforms()[joint].translation,
             "cross-fade start translation");
        near(output.localTransforms()[joint].rotation,
             from.localTransforms()[joint].rotation,
             "cross-fade start rotation");
    }

    std::vector<anym::animation::BlendLayer> middle = {
        {&from, 0.5f},
        {&to, 0.5f},
    };
    require(output.blend(middle), "cross-fade middle");
    for (const auto& transform : output.modelTransforms())
        checkFinite(transform, "cross-fade midpoint");

    std::vector<anym::animation::BlendLayer> end = {{&to, 1.0f}};
    require(output.blend(end), "cross-fade end");
    for (size_t joint = 0; joint < to.localTransforms().size(); ++joint) {
        near(output.localTransforms()[joint].translation,
             to.localTransforms()[joint].translation,
             "cross-fade end translation");
        near(output.localTransforms()[joint].rotation,
             to.localTransforms()[joint].rotation, "cross-fade end rotation");
    }

    std::vector<anym::animation::BlendLayer> self = {{&output, 1.0f}};
    require(!output.blend(self), "reject blending a pose into itself");

    std::array<float, 2> from_joint_weights = {1.0f, 0.0f};
    std::array<float, 2> to_joint_weights = {0.0f, 1.0f};
    std::vector<anym::animation::BlendLayer> joint_weights = {
        {&from, 1.0f, from_joint_weights},
        {&to, 1.0f, to_joint_weights},
    };
    require(output.blend(joint_weights), "per-joint weights");
    near(output.localTransforms()[0].translation,
         from.localTransforms()[0].translation, "joint weight selects from");
    near(output.localTransforms()[1].rotation, to.localTransforms()[1].rotation,
         "joint weight selects to");
}

TEST(skeletal_named_joints_and_attachments) {
    const TestRig rig = makeRig();
    anym::animation::Pose pose(rig.skeleton);
    require(pose.sample(*rig.wave, 0.5f), "sample for attachment");

    const auto joint = pose.jointModelTransform("hand");
    require(joint.has_value());
    near(joint->translation, {1.0f, 1.0f, 0.0f}, "named joint model");

    anym::animation::Transform local;
    local.translation = {0.0f, 0.0f, 1.0f};
    const auto attachment = pose.attachmentTransform("hand", local);
    require(attachment.has_value());
    near(attachment->translation,
         {1.0f + std::sin(kPi / 4.0f), 1.0f, std::cos(kPi / 4.0f)},
         "attachment rotates its local offset");

    require(!pose.jointModelTransform("missing").has_value());
    require(!pose.attachmentTransform("missing", local).has_value());
}

TEST(skeletal_asset_validation) {
    std::string error;
    auto definition = makeSkeletonDefinition();
    definition.joints[1].name = "root";
    require(!anym::animation::SkeletonAsset::build(definition, &error));
    require(!error.empty());

    definition = makeSkeletonDefinition();
    definition.joints[1].parent = 1;
    require(!anym::animation::SkeletonAsset::build(definition, &error));

    definition = makeSkeletonDefinition();
    definition.joints[0].rest_pose.scale = {1.0f, 0.0f, 1.0f};
    require(!anym::animation::SkeletonAsset::build(definition, &error));

    const TestRig rig = makeRig();
    auto clip = makeWaveClip();
    clip.duration = 0.0f;
    require(!anym::animation::AnimationClipAsset::build(rig.skeleton, clip,
                                                        &error));

    clip = makeWaveClip();
    clip.tracks.resize(1);
    require(!anym::animation::AnimationClipAsset::build(rig.skeleton, clip,
                                                        &error));

    clip = makeWaveClip();
    clip.tracks[1].rotations[1].value = {0.0f, 0.0f, 0.0f, 0.0f};
    require(!anym::animation::AnimationClipAsset::build(rig.skeleton, clip,
                                                        &error));

    clip = makeWaveClip();
    clip.tracks[0].translations[1].value = {std::nanf(""), 0.0f, 0.0f};
    require(!anym::animation::AnimationClipAsset::build(rig.skeleton, clip,
                                                        &error));

    auto other_skeleton =
        anym::animation::SkeletonAsset::build(makeSkeletonDefinition());
    require(other_skeleton);
    anym::animation::Pose pose(other_skeleton);
    require(!pose.sample(*rig.wave, 0.5f), "reject mismatched skeleton");
    EQUAL(rig.wave->trackCount(), 2, "clip track count");
    EQUAL(rig.wave->duration(), 2.0f, "clip duration");
}

TEST(locomotion_blend_weights_and_grounded_phase) {
    const TestRig rig = makeRig();
    auto idle = makeLoopClip(rig.skeleton, "idle", 0.0f);
    auto walk = makeLoopClip(rig.skeleton, "walk", 0.2f);
    auto run = makeLoopClip(rig.skeleton, "run", 0.4f);

    anym::animation::LocomotionSettings settings;
    settings.walk_speed = 2.0f;
    settings.run_speed = 6.0f;
    settings.cycle_distance = 2.0f;

    anym::animation::LocomotionController controller(rig.skeleton, idle, walk,
                                                     run, settings);
    require(controller.valid());

    controller.update(0.0f, {});
    near(controller.weights().idle, 1.0f, "idle weight at rest");
    near(controller.weights().walk, 0.0f, "walk weight at rest");
    near(controller.weights().run, 0.0f, "run weight at rest");

    controller.update(0.5f, {{0.0f, 0.0f, 2.0f}, true});
    near(controller.weights().idle, 0.0f, "idle weight at walk speed");
    near(controller.weights().walk, 1.0f, "walk weight at walk speed");
    near(controller.locomotionPhase(), 0.5f, "locomotion phase");

    controller.update(0.0f, {{0.0f, 0.0f, 4.0f}, true});
    near(controller.weights().walk, 0.5f, "walk weight between speeds");
    near(controller.weights().run, 0.5f, "run weight between speeds");

    controller.update(0.0f, {{0.0f, 0.0f, 10.0f}, true});
    near(controller.weights().run, 1.0f, "run weight above run speed");

    const float phase = controller.locomotionPhase();
    controller.update(0.5f, {{0.0f, 0.0f, 2.0f}, false});
    near(controller.locomotionPhase(), phase, "airborne freezes phase");

    controller.update(0.1f, {{0.0f, 50.0f, 0.0f}, true});
    near(controller.speed(), 0.0f, "vertical motion does not drive speed");
    near(controller.weights().idle, 1.0f, "vertical motion stays idle");

    anym::animation::Pose output(rig.skeleton);
    controller.update(0.0f, {{0.0f, 0.0f, 4.0f}, true});
    require(controller.evaluate(output));
    const auto first = output.localTransforms();
    require(controller.evaluate(output));
    const auto second = output.localTransforms();
    for (size_t joint = 0; joint < first.size(); ++joint) {
        near(second[joint].translation, first[joint].translation,
             "repeatable locomotion translation");
        near(second[joint].rotation, first[joint].rotation,
             "repeatable locomotion rotation");
    }

    auto other_skeleton =
        anym::animation::SkeletonAsset::build(makeSkeletonDefinition());
    anym::animation::LocomotionController invalid(other_skeleton, idle, walk,
                                                  run, settings);
    require(!invalid.valid());
    require(!invalid.evaluate(output));
}

TEST(root_motion_extraction_and_fixed_step_delta) {
    const TestRig rig = makeRig();

    anym::animation::AnimationClipDefinition run;
    run.name = "run";
    run.duration = 2.0f;
    run.tracks.resize(2);
    run.tracks[0].translations = {
        {0.0f, {0.0f, 0.0f, 0.0f}},
        {1.0f, {1.0f, 0.0f, 0.0f}},
        {2.0f, {2.0f, 0.0f, 0.0f}},
    };
    run.tracks[0].rotations = {
        {0.0f, {}},
        {2.0f, yawDegrees(90.0f)},
    };

    anym::animation::RootMotionExtractionSettings settings;
    settings.root_joint = 0;
    settings.loop = false;
    settings.cyclic = false;

    auto extracted =
        anym::animation::RootMotionClip::extract(rig.skeleton, run, settings);
    require(extracted);
    require(extracted.error.empty());

    require(extracted.in_place);
    anym::animation::Pose in_place(rig.skeleton);
    require(in_place.sample(*extracted.in_place, 0.5f));
    near(in_place.localTransforms()[0].translation, {0.0f, 0.0f, 0.0f},
         "baked in-place root translation");

    const auto& motion = *extracted.motion;
    near(motion.duration(), 2.0f, "motion duration");
    require(!motion.loops());
    near(motion.sample(0.5f).translation, {1.0f, 0.0f, 0.0f},
         "motion sample midpoint");
    near(motion.sample(1.0f).translation, {2.0f, 0.0f, 0.0f},
         "motion sample end");
    near(motion.cycleDelta().translation, {2.0f, 0.0f, 0.0f},
         "motion cycle delta");

    const auto first_half = motion.delta(0.0f, 0.5f);
    near(first_half.translation, {1.0f, 0.0f, 0.0f}, "fixed-step first half");
    near(motion.delta(0.5f, 1.0f).translation, {1.0f, 0.0f, 0.0f},
         "fixed-step second half");
    near(motion.delta(0.0f, 1.0f).rotation, yawDegrees(90.0f),
         "root motion rotation delta");

    Vec3 accumulated{0.0f, 0.0f, 0.0f};
    for (int step = 0; step < 10; ++step) {
        const auto delta = motion.delta(static_cast<float>(step) / 10.0f,
                                        static_cast<float>(step + 1) / 10.0f);
        accumulated = accumulated + delta.translation;
    }
    near(accumulated, {2.0f, 0.0f, 0.0f}, "fixed-step accumulation");

    auto cyclic_settings = settings;
    cyclic_settings.cyclic = true;
    auto cyclic = anym::animation::RootMotionClip::extract(rig.skeleton, run,
                                                           cyclic_settings);
    require(cyclic);
    require(cyclic.motion->loops());
    near(cyclic.motion->delta(0.9f, 0.1f, true).translation, {0.4f, 0.0f, 0.0f},
         "wrapped cyclic delta");
    near(cyclic.motion->delta(0.9f, 0.1f, false).translation,
         {-1.6f, 0.0f, 0.0f}, "unwrapped cyclic delta");
}

TEST(root_motion_loopify_and_cycle_delta) {
    const TestRig rig = makeRig();

    anym::animation::AnimationClipDefinition run;
    run.name = "looping_run";
    run.duration = 2.0f;
    run.tracks.resize(2);
    run.tracks[0].translations = {
        {0.0f, {0.0f, 0.0f, 0.0f}},
        {1.0f, {1.0f, 0.0f, 0.0f}},
        {2.0f, {2.0f, 0.0f, 0.0f}},
    };

    anym::animation::RootMotionExtractionSettings settings;
    settings.root_joint = 0;
    settings.loop = true;

    auto extracted =
        anym::animation::RootMotionClip::extract(rig.skeleton, run, settings);
    require(extracted);
    require(extracted.motion->loops());
    near(extracted.motion->sample(0.0f).translation,
         extracted.motion->sample(1.0f).translation,
         "loopified motion returns to start");
    near(extracted.motion->cycleDelta().translation, {0.0f, 0.0f, 0.0f},
         "loopified cycle delta is zero");
}

TEST(skeletal_sampling_is_worker_independent) {
    const TestRig rig = makeRig();
    constexpr int kWorkers = 4;
    std::array<std::array<anym::animation::Transform, 2>, kWorkers> results;
    std::array<std::thread, kWorkers> threads;
    std::array<bool, kWorkers> sampled{};

    for (int worker = 0; worker < kWorkers; ++worker) {
        threads[worker] = std::thread([&, worker] {
            anym::animation::Pose pose(rig.skeleton);
            sampled[worker] = pose.sample(*rig.wave, 0.375f);
            const auto& transforms = pose.modelTransforms();
            for (size_t joint = 0; joint < results[worker].size(); ++joint)
                results[worker][joint] = transforms[joint];
        });
    }
    for (auto& thread : threads) thread.join();
    for (int worker = 0; worker < kWorkers; ++worker) {
        require(sampled[worker]);
        for (size_t joint = 0; joint < results[worker].size(); ++joint) {
            near(results[worker][joint].translation,
                 results[0][joint].translation,
                 "worker independent translation");
            near(results[worker][joint].rotation, results[0][joint].rotation,
                 "worker independent rotation");
        }
    }
}

TEST(ui_tween_still_independent) {
    Tween tween;
    tween.duration = 2.0f;
    float value = -1.0f;
    int finished = 0;
    tween.apply = [&](float t) { value = t; };
    tween.onFinish = [&] { ++finished; };

    tween.update(0.5f);
    near(value, 0.25f, "tween half step");
    EQUAL(finished, 0, "tween not finished early");
    tween.update(2.0f);
    near(value, 1.0f, "tween clamps at the end");
    EQUAL(finished, 1, "tween finishes once");
    tween.update(1.0f);
    EQUAL(finished, 1, "finished tween stays finished");
}
