#include "engine/anim/TwoBoneIk.hpp"

#include <algorithm>
#include <cmath>

#include <glm/gtc/quaternion.hpp>

namespace anim {

namespace {

constexpr f32 kTiny = 1.0e-5f;

// The part of `v` square to the unit direction `along`.
Vec3 squareTo(const Vec3& v, const Vec3& along) {
    return v - along * glm::dot(v, along);
}

} // namespace

TwoBoneSolution solveTwoBone(const Vec3& root, const Vec3& mid,
                             const Vec3& end, const Vec3& target,
                             const Vec3& pole) {
    const f32 upper = glm::length(mid - root);
    const f32 lower = glm::length(end - mid);
    if (upper < kTiny || lower < kTiny) {
        return { mid, end };
    }
    Vec3 direction = target - root;
    f32 distance = glm::length(direction);
    if (distance < kTiny) {
        direction = end - root; // asked onto its own root: any way will do
        const f32 posed = glm::length(direction);
        direction = posed > kTiny ? direction / posed : (mid - root) / upper;
    } else {
        direction /= distance;
    }
    // Never quite straight nor folded shut: a limb that snaps flat pops.
    distance = std::clamp(distance, std::abs(upper - lower) * 1.001f + kTiny,
                          (upper + lower) * 0.999f);

    Vec3 bend = squareTo(pole - root, direction);
    if (glm::length(bend) < 1.0e-3f) {
        bend = squareTo(mid - root, direction);
    }
    if (glm::length(bend) < 1.0e-3f) {
        const Vec3 axis = std::abs(direction.y) < 0.9f
                              ? Vec3 { 0.0f, -1.0f, 0.0f }
                              : Vec3 { 0.0f, 0.0f, -1.0f };
        bend = squareTo(axis, direction);
    }
    bend = glm::normalize(bend);
    // Law of cosines: how far along the line, how far off it.
    const f32 along = (upper * upper - lower * lower + distance * distance) /
                      (2.0f * distance);
    const f32 off = std::sqrt(std::max(upper * upper - along * along, 0.0f));
    return { root + direction * along + bend * off,
             root + direction * distance };
}

void reachWithLimb(const Skeleton& skeleton, Pose& pose, i32 endJoint,
                   const Vec3& target, const Quat& endRotation,
                   const Vec3& pole, vector<Mat4>& scratch) {
    if (endJoint < 0 || static_cast<size_t>(endJoint) >= pose.size()) {
        return;
    }
    const i32 midJoint = skeleton.joints[static_cast<size_t>(endJoint)].parent;
    const i32 rootJoint =
        midJoint >= 0 ? skeleton.joints[static_cast<size_t>(midJoint)].parent
                      : -1;
    if (rootJoint < 0) {
        return;
    }
    modelMatrices(skeleton, pose, scratch);
    const auto position = [&](i32 joint) {
        return Vec3 { scratch[static_cast<size_t>(joint)][3] };
    };
    const auto rotation = [&](i32 joint) {
        return glm::normalize(
            glm::quat_cast(Mat3 { scratch[static_cast<size_t>(joint)] }));
    };
    const Vec3 root = position(rootJoint);
    const Vec3 mid = position(midJoint);
    const Vec3 end = position(endJoint);
    const TwoBoneSolution solved = solveTwoBone(root, mid, end, target, pole);

    const Quat rootTurn = shortestArc(mid - root, solved.mid - root);
    const Quat rootWorld = glm::normalize(rootTurn * rotation(rootJoint));
    const Vec3 carried = rootTurn * (end - mid);
    const Quat midTurn = shortestArc(carried, solved.end - solved.mid);
    const Quat midWorld =
        glm::normalize(midTurn * rootTurn * rotation(midJoint));
    const i32 above = skeleton.joints[static_cast<size_t>(rootJoint)].parent;
    const Quat aboveWorld =
        above >= 0 ? rotation(above) : Quat { 1.0f, 0.0f, 0.0f, 0.0f };
    pose[static_cast<size_t>(rootJoint)].rotation =
        glm::normalize(glm::inverse(aboveWorld) * rootWorld);
    pose[static_cast<size_t>(midJoint)].rotation =
        glm::normalize(glm::inverse(rootWorld) * midWorld);
    pose[static_cast<size_t>(endJoint)].rotation =
        glm::normalize(glm::inverse(midWorld) * endRotation);
}

void loosenLimb(const Skeleton& skeleton, Pose& pose, i32 endJoint,
                const Vec3& target, vector<Mat4>& scratch) {
    if (endJoint < 0 || static_cast<size_t>(endJoint) >= pose.size()) {
        return;
    }
    const i32 midJoint = skeleton.joints[static_cast<size_t>(endJoint)].parent;
    const i32 rootJoint =
        midJoint >= 0 ? skeleton.joints[static_cast<size_t>(midJoint)].parent
                      : -1;
    if (rootJoint < 0) {
        return;
    }
    modelMatrices(skeleton, pose, scratch);
    const auto position = [&](i32 joint) {
        return Vec3 { scratch[static_cast<size_t>(joint)][3] };
    };
    const Vec3 root = position(rootJoint);
    const Vec3 mid = position(midJoint);
    // A hair inside what solveTwoBone takes for the limb's length.
    const f32 length = (glm::length(mid - root) +
                        glm::length(position(endJoint) - mid)) *
                       0.998f;
    const Vec3 way = target - root;
    const f32 distance = glm::length(way);
    if (distance <= length) {
        return;
    }
    const Vec3 moved = root + way * ((distance - length) / distance);
    const i32 above = skeleton.joints[static_cast<size_t>(rootJoint)].parent;
    pose[static_cast<size_t>(rootJoint)].position =
        above >= 0 ? Vec3 { glm::inverse(scratch[static_cast<size_t>(above)]) *
                            Vec4 { moved, 1.0f } }
                   : moved;
}

} // namespace anim
