#include "engine/anim/Inertialize.hpp"

#include <algorithm>
#include <cmath>

#include <glm/gtc/quaternion.hpp>

namespace anim {

namespace {

// The rotation as axis x angle, by the short way round.
Vec3 turnOf(Quat q) {
    if (q.w < 0.0f) {
        q = -q;
    }
    const Vec3 v { q.x, q.y, q.z };
    const f32 sine = glm::length(v);
    if (sine < 1.0e-6f) {
        return v * 2.0f;
    }
    return v * (2.0f * std::atan2(sine, q.w) / sine);
}

Quat rotationOf(const Vec3& turn) {
    const f32 angle = glm::length(turn);
    return angle < 1.0e-6f ? Quat { 1.0f, 0.0f, 0.0f, 0.0f }
                           : glm::angleAxis(angle, turn / angle);
}

// A limb thrown hard coasts, it does not fly off: the most a gap may be
// carried on by its speed, over the whole transition.
Vec3 limited(const Vec3& speed, f32 seconds, f32 most) {
    const f32 carried = glm::length(speed) * seconds;
    return carried > most ? speed * (most / carried) : speed;
}

} // namespace

void Inertializer::start(const Pose& shown, const Pose& before, f32 dt,
                         const Pose& target, f32 seconds) {
    gaps_.clear();
    if (shown.size() != target.size() || seconds <= 0.0f) {
        return;
    }
    time_ = 0.0f;
    seconds_ = seconds;
    gaps_.resize(target.size());
    const bool moving = dt > 1.0e-5f && before.size() == shown.size();
    for (size_t i = 0; i < gaps_.size(); ++i) {
        Gap& gap = gaps_[i];
        gap.position = shown[i].position - target[i].position;
        gap.turn = turnOf(shown[i].rotation * glm::inverse(target[i].rotation));
        if (moving) {
            gap.positionSpeed =
                limited((shown[i].position - before[i].position) / dt, seconds,
                        0.5f);
            gap.turnSpeed = limited(
                turnOf(shown[i].rotation * glm::inverse(before[i].rotation)) /
                    dt,
                seconds, 3.0f);
        }
    }
}

void Inertializer::apply(Pose& pose, f32 dt) {
    if (gaps_.empty()) {
        return;
    }
    time_ += dt;
    if (time_ >= seconds_ || pose.size() != gaps_.size()) {
        gaps_.clear();
        return;
    }
    const f32 u = time_ / seconds_;
    const f32 u3 = u * u * u;
    const f32 gapLeft = 1.0f - u3 * (10.0f - 15.0f * u + 6.0f * u * u);
    const f32 speedLeft =
        (u - u3 * (6.0f - 8.0f * u + 3.0f * u * u)) * seconds_;
    for (size_t i = 0; i < gaps_.size(); ++i) {
        const Gap& gap = gaps_[i];
        pose[i].position +=
            gap.position * gapLeft + gap.positionSpeed * speedLeft;
        pose[i].rotation = glm::normalize(
            rotationOf(gap.turn * gapLeft + gap.turnSpeed * speedLeft) *
            pose[i].rotation);
    }
}

} // namespace anim
