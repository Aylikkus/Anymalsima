#pragma once

// Native in-place locomotion blend controller.
//
// The controller consumes actual character velocity and grounded state, then
// blends synthetic idle/walk/run clips into one pose. Physics still moves the
// capsule; this module never writes a Jolt body. Use RootMotionClip when an
// authored clip moves the character instead of an in-place cycle.

#include <memory>
#include <vector>

#include "animation/skeletal.hpp"
#include "core/geometry.hpp"

namespace anym::animation {

struct LocomotionInput {
    // World-space or character-local velocity in metres per second. Only the
    // horizontal XZ magnitude drives the locomotion blend.
    Vec3 velocity{};
    // Grounded motion advances the cycle. Airborne motion keeps the last pose
    // phase while still reflecting horizontal speed in the blend weights.
    bool grounded = true;
};

struct LocomotionSettings {
    float walk_speed = 1.6f;
    float run_speed = 5.0f;
    // Metres of travel per full locomotion cycle. All three clips share one
    // phase so a walk/run blend does not slide against itself.
    float cycle_distance = 2.0f;
    float idle_playback_speed = 1.0f;
};

struct LocomotionWeights {
    float idle = 1.0f;
    float walk = 0.0f;
    float run = 0.0f;
};

class LocomotionController {
   public:
    LocomotionController(std::shared_ptr<const SkeletonAsset> skeleton,
                         std::shared_ptr<const AnimationClipAsset> idle,
                         std::shared_ptr<const AnimationClipAsset> walk,
                         std::shared_ptr<const AnimationClipAsset> run,
                         LocomotionSettings settings = {});

    bool valid() const { return valid_; }
    const LocomotionInput& input() const { return input_; }
    const LocomotionWeights& weights() const { return weights_; }
    const LocomotionSettings& settings() const { return settings_; }

    float speed() const { return speed_; }
    float idlePhase() const { return idle_phase_; }
    float locomotionPhase() const { return locomotion_phase_; }

    // Advances phases and recomputes weights. Non-finite or negative `dt` and
    // velocities are clamped to zero; this method is deterministic.
    void update(float dt, const LocomotionInput& input);

    // Samples the positive-weight clips at the current phases and blends them
    // into `output`. Returns false when the controller or output skeleton is
    // invalid. Repeated calls without update return the same pose.
    bool evaluate(Pose& output);

   private:
    std::shared_ptr<const SkeletonAsset> skeleton_;
    std::shared_ptr<const AnimationClipAsset> idle_clip_;
    std::shared_ptr<const AnimationClipAsset> walk_clip_;
    std::shared_ptr<const AnimationClipAsset> run_clip_;
    LocomotionSettings settings_{};
    LocomotionInput input_{};
    LocomotionWeights weights_{};
    float speed_ = 0.0f;
    float idle_phase_ = 0.0f;
    float locomotion_phase_ = 0.0f;
    bool valid_ = false;
    std::unique_ptr<Pose> idle_pose_;
    std::unique_ptr<Pose> walk_pose_;
    std::unique_ptr<Pose> run_pose_;
    std::vector<BlendLayer> layers_;
};

}  // namespace anym::animation
