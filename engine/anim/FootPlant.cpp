#include "engine/anim/FootPlant.hpp"

#include <algorithm>
#include <cmath>

#include <glm/gtc/quaternion.hpp>

#include "engine/anim/TwoBoneIk.hpp"

namespace anim {

namespace {

constexpr f32 kReach = 0.45f;     // a foot follows the ground this far, m
constexpr f32 kEase = 14.0f;      // 1/s
constexpr f32 kPlanted = 0.03f;   // an ankle this near its rest is planted...
constexpr f32 kLifted = 0.16f;    // ...and this far off it is in the air
constexpr f32 kMostTilt = 0.6f;   // radians

} // namespace

bool FootPlanter::bind(const Skeleton& skeleton) {
    foot_ = { skeleton.findJoint("foot_l"), skeleton.findJoint("foot_r") };
    fresh_ = true;
    if (!ready()) {
        return false;
    }
    Pose rest;
    bindPose(skeleton, rest);
    modelMatrices(skeleton, rest, model_);
    for (size_t side = 0; side < 2; ++side) {
        rest_[side] = model_[static_cast<size_t>(foot_[side])][3].y;
    }
    return true;
}

array<Vec3, 2> FootPlanter::feet(const Skeleton& skeleton, const Pose& pose,
                                 const Stance& stance) {
    array<Vec3, 2> at { Vec3 { 0.0f }, Vec3 { 0.0f } };
    if (!ready()) {
        return at;
    }
    modelMatrices(skeleton, pose, model_);
    const Vec3 hips =
        stance.hips >= 0
            ? Vec3 { model_[static_cast<size_t>(stance.hips)][3] }
            : Vec3 { 0.0f };
    for (size_t side = 0; side < 2; ++side) {
        at[side] = Vec3 { model_[static_cast<size_t>(foot_[side])][3] };
        // A longer stride, along the way he goes only.
        at[side] += stance.ahead * (glm::dot(at[side] - hips, stance.ahead) *
                                    (stance.stride - 1.0f));
    }
    return at;
}

void FootPlanter::apply(const Skeleton& skeleton, Pose& pose,
                        const Stance& stance, const array<Ground, 2>& ground,
                        f32 dt) {
    if (!ready() || stance.hips < 0) {
        return;
    }
    const array<Vec3, 2> posed = feet(skeleton, pose, stance);
    const f32 ease = fresh_ ? 1.0f : 1.0f - std::exp(-kEase * dt);
    fresh_ = false;
    weight_ += (stance.weight - weight_) * ease;
    for (size_t side = 0; side < 2; ++side) {
        const f32 lift = std::clamp(ground[side].height, -kReach, kReach);
        lift_[side] += (lift - lift_[side]) * ease;
        normal_[side] = glm::normalize(
            glm::mix(normal_[side], ground[side].normal, ease));
    }
    drop_ += (std::min(lift_[0], lift_[1]) - drop_) * ease;

    // The ankles' own turns and knees, before the hips move.
    array<Quat, 2> turn;
    array<Vec3, 2> knee;
    for (size_t side = 0; side < 2; ++side) {
        const size_t joint = static_cast<size_t>(foot_[side]);
        turn[side] = glm::normalize(glm::quat_cast(Mat3 { model_[joint] }));
        knee[side] = Vec3 { model_[static_cast<size_t>(
            skeleton.joints[joint].parent)][3] };
    }
    const f32 hipShift = stance.floor + stance.rise + drop_ * weight_;
    {
        const size_t hips = static_cast<size_t>(stance.hips);
        const i32 parent = skeleton.joints[hips].parent;
        const Vec3 up =
            parent >= 0
                ? glm::inverse(glm::quat_cast(Mat3 {
                      model_[static_cast<size_t>(parent)] })) *
                      Vec3 { 0.0f, hipShift, 0.0f }
                : Vec3 { 0.0f, hipShift, 0.0f };
        pose[hips].position += up;
    }
    for (size_t side = 0; side < 2; ++side) {
        const f32 off = posed[side].y - rest_[side];
        const f32 planted =
            (1.0f - glm::smoothstep(kPlanted, kLifted, off)) * weight_;
        Quat lie = shortestArc({ 0.0f, 1.0f, 0.0f }, normal_[side]);
        const f32 angle = glm::angle(lie);
        if (angle > kMostTilt) {
            lie = glm::angleAxis(kMostTilt, glm::axis(lie));
        }
        lie = glm::slerp(Quat { 1.0f, 0.0f, 0.0f, 0.0f }, lie, planted);
        const Vec3 target =
            posed[side] +
            Vec3 { 0.0f, stance.floor + lift_[side] * weight_, 0.0f };
        const Vec3 pole = knee[side] + Vec3 { 0.0f, hipShift, 0.0f } +
                          stance.ahead * 0.25f;
        reachWithLimb(skeleton, pose, foot_[side], target,
                      glm::normalize(lie * turn[side]), pole, model_);
    }
}

} // namespace anim
