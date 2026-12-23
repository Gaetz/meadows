#pragma once

#include "engine/anim/Anim.hpp"

// Feet on the ground that is really there: a cycle is animated on a flat
// floor, the world is not one. Each foot is carried by the ground under it,
// the hips come down as far as the lower of the two needs, the legs bend to
// it (TwoBoneIk) and a planted foot lies along the slope. Headless: the
// caller asks the world what is under the feet.

namespace anim {

class FootPlanter {
public:
    // What lies under a foot: its height off the floor the pose stands on
    // (model space, metres) and its normal.
    struct Ground {
        f32 height { 0.0f };
        Vec3 normal { 0.0f, 1.0f, 0.0f };
    };
    struct Stance {
        i32 hips { -1 };
        f32 floor { 0.0f };  // model height the pose is to stand at
        f32 rise { 0.0f };   // the hips alone, over that: the knees make up for it
        f32 stride { 1.0f }; // the feet are thrown this much further (gait)
        Vec3 ahead { 0.0f, 0.0f, 1.0f }; // the way the legs go, model space
        f32 weight { 1.0f }; // 0 = off the ground: the pose as it is
    };

    // The joints, once per skeleton. false = no such legs.
    bool bind(const Skeleton& skeleton);
    bool ready() const { return foot_[0] >= 0 && foot_[1] >= 0; }

    // Where the feet of `pose` come down (model space, left then right):
    // what to ask the ground under.
    array<Vec3, 2> feet(const Skeleton& skeleton, const Pose& pose,
                        const Stance& stance);
    void apply(const Skeleton& skeleton, Pose& pose, const Stance& stance,
               const array<Ground, 2>& ground, f32 dt);
    // Forgets the ground of the last frames (a teleport).
    void reset() { fresh_ = true; }

private:
    array<i32, 2> foot_ { -1, -1 }; // left, right
    array<f32, 2> rest_ { 0.0f, 0.0f }; // the ankles' height at rest
    // Eased: a step edge is climbed, not jumped to.
    array<f32, 2> lift_ { 0.0f, 0.0f };
    array<Vec3, 2> normal_ { Vec3 { 0.0f, 1.0f, 0.0f },
                             Vec3 { 0.0f, 1.0f, 0.0f } };
    f32 drop_ { 0.0f };
    f32 weight_ { 0.0f };
    bool fresh_ { true };
    vector<Mat4> model_;
};

} // namespace anim
