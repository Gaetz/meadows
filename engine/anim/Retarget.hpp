#pragma once

#include "engine/anim/Anim.hpp"

// Retargeting: a clip made for one humanoid skeleton, replayed on another
// (docs/PERSONNAGES.md §3.4). Any source works that a bone table can
// describe: the two skeletons may differ in bone count, bone names, rest
// pose (T against A), joint axes, scale and proportions.
//
// How: rotations are carried over in MODEL space, where the axes of a
// joint no longer matter, then brought back to the target's local frames.
// The rest poses are aligned bone by bone, on the direction each bone
// points in, so a source at rest in a T shows a T on the target. A hand is
// aligned on its knuckles, roll included: what it grips depends on it.
//
// Assumptions: both skeletons face the same way and stand on y = 0; the
// target's joints are unscaled. A target bone the table leaves out keeps
// its rest rotation; a source bone left out still moves its descendants.
//
// Only the hips carry a position track. It is in the TARGET skeleton's
// metres: to play the clip on a character of other proportions, call
// rescaleHips after evaluating the pose.

namespace anim {

struct RetargetMap {
    // Source joint name -> target joint name. Pairs naming a joint absent
    // from its skeleton are ignored.
    vector<std::pair<str, str>> bones;
};

// The target joint whose position the retargeting drives: the first mapped
// joint that branches into two or more mapped children (the pelvis). -1
// when the map binds nothing.
i32 retargetHips(const Skeleton& source, const Skeleton& target,
                 const RetargetMap& map);

// The clip resampled at `sampleRate` keys a second onto `target`. Tracks
// are indexed like target.joints. The rate is a sword cut's need: its tip
// covers half a metre in a sixtieth of a second.
AnimClip retargetClip(const Skeleton& source, const AnimClip& clip,
                      const Skeleton& target, const RetargetMap& map,
                      f32 sampleRate = 60.0f);

// What to turn a retargeted joint's frame by to get the frame the SOURCE
// joint has in the same pose: `targetJointRotation * retargetSourceFrame`
// is the source joint's model-space rotation. A prop authored against the
// source rig (a sword gripped in its hand) attaches through it; without it
// the prop would sit in the target joint's own axes. Identity when the
// joint is not mapped.
Quat retargetSourceFrame(const Skeleton& source, const Skeleton& target,
                         const RetargetMap& map, i32 targetJoint);

// Where a joint of the SOURCE goes over a clip, from `origin` (a point of
// its model space: its eye), scaled. Retargeting carries rotations, so on a
// body of other proportions the hands end up elsewhere before the eyes;
// this is what brings them back (TwoBoneIk). The travel of the skeleton's
// first joint is left out: the character controller owns movement.
struct JointPath {
    f32 rate { 60.0f }; // keys a second
    vector<Vec3> keys;
    Vec3 at(f32 time) const; // clamped to the path
};
JointPath jointPath(const Skeleton& source, const AnimClip& clip, i32 joint,
                    const Vec3& origin, f32 scale, f32 rate = 60.0f);

// Fits the hips of a pose evaluated from clips retargeted onto `reference`
// to a skeleton of the same joints and other proportions: the travel of
// the hips around their rest place is scaled by the ratio of hip heights.
void rescaleHips(Pose& pose, i32 hips, const Skeleton& reference,
                 const Skeleton& own);

} // namespace anim
