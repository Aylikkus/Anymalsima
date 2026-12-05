#include "animation/locomotion.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace anym::animation {
namespace {

float wrappedPhase(float phase) {
    if (!std::isfinite(phase)) return 0.0f;
    phase = std::fmod(phase, 1.0f);
    return phase < 0.0f ? phase + 1.0f : phase;
}

bool validSettings(const LocomotionSettings& settings) {
    return std::isfinite(settings.walk_speed) && settings.walk_speed > 0.0f &&
           std::isfinite(settings.run_speed) &&
           settings.run_speed > settings.walk_speed &&
           std::isfinite(settings.cycle_distance) &&
           settings.cycle_distance > 0.0f &&
           std::isfinite(settings.idle_playback_speed) &&
           settings.idle_playback_speed >= 0.0f;
}

}  // namespace

LocomotionController::LocomotionController(
    std::shared_ptr<const SkeletonAsset> skeleton,
    std::shared_ptr<const AnimationClipAsset> idle,
    std::shared_ptr<const AnimationClipAsset> walk,
    std::shared_ptr<const AnimationClipAsset> run, LocomotionSettings settings)
    : skeleton_(std::move(skeleton)),
      idle_clip_(std::move(idle)),
      walk_clip_(std::move(walk)),
      run_clip_(std::move(run)),
      settings_(settings) {
    if (!skeleton_ || !idle_clip_ || !walk_clip_ || !run_clip_) return;
    if (idle_clip_->skeletonRef().get() != skeleton_.get() ||
        walk_clip_->skeletonRef().get() != skeleton_.get() ||
        run_clip_->skeletonRef().get() != skeleton_.get())
        return;
    if (!validSettings(settings_)) return;
    if (!(idle_clip_->duration() > 0.0f) || !(walk_clip_->duration() > 0.0f) ||
        !(run_clip_->duration() > 0.0f))
        return;

    idle_pose_ = std::make_unique<Pose>(skeleton_);
    walk_pose_ = std::make_unique<Pose>(skeleton_);
    run_pose_ = std::make_unique<Pose>(skeleton_);
    layers_.reserve(3);
    valid_ = true;
    update(0.0f, {});
}

void LocomotionController::update(float dt, const LocomotionInput& input) {
    if (!valid_) return;

    input_ = input;
    const float safe_dt =
        std::isfinite(dt) && dt > 0.0f ? std::min(dt, 3600.0f) : 0.0f;
    const float velocity_x =
        std::isfinite(input.velocity.x) ? input.velocity.x : 0.0f;
    const float velocity_z =
        std::isfinite(input.velocity.z) ? input.velocity.z : 0.0f;
    speed_ = std::sqrt(velocity_x * velocity_x + velocity_z * velocity_z);
    if (!std::isfinite(speed_)) speed_ = 0.0f;

    if (input.grounded && speed_ > 0.0f) {
        locomotion_phase_ = wrappedPhase(
            locomotion_phase_ + safe_dt * speed_ / settings_.cycle_distance);
    }
    if (!(idle_clip_->duration() > 0.0f)) return;
    idle_phase_ =
        wrappedPhase(idle_phase_ + safe_dt * settings_.idle_playback_speed /
                                       idle_clip_->duration());

    if (speed_ <= 1e-4f) {
        weights_ = {1.0f, 0.0f, 0.0f};
    } else if (speed_ <= settings_.walk_speed) {
        const float blend = speed_ / settings_.walk_speed;
        weights_ = {1.0f - blend, blend, 0.0f};
    } else if (speed_ <= settings_.run_speed) {
        const float blend = (speed_ - settings_.walk_speed) /
                            (settings_.run_speed - settings_.walk_speed);
        weights_ = {0.0f, 1.0f - blend, blend};
    } else {
        weights_ = {0.0f, 0.0f, 1.0f};
    }
}

bool LocomotionController::evaluate(Pose& output) {
    if (!valid_) return false;
    if (&output.skeleton() != skeleton_.get()) return false;

    layers_.clear();
    if (weights_.idle > 0.0f) {
        if (!idle_pose_->sample(*idle_clip_, idle_phase_)) return false;
        layers_.push_back({idle_pose_.get(), weights_.idle});
    }
    if (weights_.walk > 0.0f) {
        if (!walk_pose_->sample(*walk_clip_, locomotion_phase_)) return false;
        layers_.push_back({walk_pose_.get(), weights_.walk});
    }
    if (weights_.run > 0.0f) {
        if (!run_pose_->sample(*run_clip_, locomotion_phase_)) return false;
        layers_.push_back({run_pose_.get(), weights_.run});
    }

    if (layers_.empty()) {
        if (!idle_pose_->sample(*idle_clip_, idle_phase_)) return false;
        layers_.push_back({idle_pose_.get(), 1.0f});
    }
    return output.blend(layers_);
}

}  // namespace anym::animation
