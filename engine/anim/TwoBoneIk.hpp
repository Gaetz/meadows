#pragma once

#include "engine/anim/Anim.hpp"

// Two-bone inverse kinematics: an arm (or a leg) bent so its end stands
// where it is asked to. Headless, plain math; the bones keep their lengths.

namespace anim {

// The chain's three joints in model space, once solved.
struct TwoBoneSolution {
    Vec3 mid { 0.0f };
    Vec3 end { 0.0f }; // the target, or as far toward it as the bones go
};

// `root`, `mid`, `end` are the joints as posed (they give the lengths).
// `pole` is a point the middle joint leans toward: an elbow's place in the
// clip, a spot below the shoulder. On the root-target line it says nothing,
// and the pose's own bend is kept.
TwoBoneSolution solveTwoBone(const Vec3& root, const Vec3& mid,
                             const Vec3& end, const Vec3& target,
                             const Vec3& pole);

// Bends `pose` so `endJoint` stands at `target`, turned as `endRotation`
// (both in model space). The chain is the joint, its parent and its
// grandparent; everything hanging from them follows. Assumes unscaled
// joints. `scratch` receives the model matrices of the pose handed in.
void reachWithLimb(const Skeleton& skeleton, Pose& pose, i32 endJoint,
                   const Vec3& target, const Quat& endRotation,
                   const Vec3& pole, vector<Mat4>& scratch);

// Brings the root of a limb (the shoulder) nearer to `target` by just what
// its length lacks, so that reachWithLimb gets there exactly: for a hand
// whose place matters more than its shoulder's.
void loosenLimb(const Skeleton& skeleton, Pose& pose, i32 endJoint,
                const Vec3& target, vector<Mat4>& scratch);

} // namespace anim
