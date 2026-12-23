#include "engine/anim/Retarget.hpp"

#include <algorithm>
#include <cmath>
#include <optional>

#include <glm/gtc/quaternion.hpp>

namespace anim {

namespace {

constexpr Quat kIdentity { 1.0f, 0.0f, 0.0f, 0.0f };

// Model-space rotation of every joint, scale left out: a rotation carried
// to another skeleton must not drag the source's scale along.
void modelRotations(const Skeleton& skeleton, const Pose& pose,
                    vector<Quat>& out) {
    out.resize(skeleton.joints.size());
    for (size_t i = 0; i < skeleton.joints.size(); ++i) {
        const i32 parent = skeleton.joints[i].parent;
        out[i] = glm::normalize(parent >= 0
                                    ? out[static_cast<size_t>(parent)] *
                                          pose[i].rotation
                                    : pose[i].rotation);
    }
}

vector<Vec3> modelPositions(const Skeleton& skeleton, const Pose& pose) {
    vector<Mat4> matrices;
    modelMatrices(skeleton, pose, matrices);
    vector<Vec3> positions(matrices.size());
    for (size_t i = 0; i < matrices.size(); ++i) {
        positions[i] = Vec3 { matrices[i][3] };
    }
    return positions;
}

bool descendsFrom(const Skeleton& skeleton, i32 joint, i32 ancestor) {
    for (i32 at = skeleton.joints[static_cast<size_t>(joint)].parent; at >= 0;
         at = skeleton.joints[static_cast<size_t>(at)].parent) {
        if (at == ancestor) {
            return true;
        }
    }
    return false;
}

// The three knuckles a palm's frame is built on, by the joint names of the
// rig retargeted onto.
struct Palm {
    i32 index { -1 };
    i32 middle { -1 };
    i32 pinky { -1 };
    bool complete() const { return index >= 0 && middle >= 0 && pinky >= 0; }
};

// The palm as a rotation: +y toward the middle knuckle, +x from the little
// finger's to the index's. nullopt when the knuckles are in line with the
// wrist.
std::optional<Quat> palmFrame(const Vec3& wrist, const Vec3& index,
                              const Vec3& middle, const Vec3& pinky) {
    const Vec3 forward = middle - wrist;
    if (glm::length(forward) < 1.0e-5f) {
        return std::nullopt;
    }
    const Vec3 y = glm::normalize(forward);
    Vec3 x = index - pinky;
    x -= y * glm::dot(x, y);
    if (glm::length(x) < 1.0e-4f) {
        return std::nullopt;
    }
    x = glm::normalize(x);
    return glm::normalize(glm::quat_cast(Mat3 { x, y, glm::cross(x, y) }));
}

// What the two skeletons and the table settle once, before any frame.
struct Binding {
    vector<i32> sourceOf;        // per target joint, -1 = left at rest
    vector<Quat> restCorrection; // per target joint, model space
    vector<Quat> sourceRestInverse; // per source joint, model space
    vector<Quat> targetRest;        // per target joint, model space
    vector<Vec3> sourceRestPosition;
    vector<Vec3> targetRestPosition;
    i32 hips { -1 };
    f32 hipsScale { 1.0f };
};

Binding bind(const Skeleton& source, const Skeleton& target,
             const RetargetMap& map) {
    Binding binding;
    const size_t targets = target.joints.size();
    binding.sourceOf.assign(targets, -1);
    for (const auto& [sourceName, targetName] : map.bones) {
        const i32 s = source.findJoint(sourceName);
        const i32 t = target.findJoint(targetName);
        if (s >= 0 && t >= 0) {
            binding.sourceOf[static_cast<size_t>(t)] = s;
        }
    }

    Pose sourceRest;
    Pose targetRest;
    bindPose(source, sourceRest);
    bindPose(target, targetRest);
    vector<Quat> sourceRestWorld;
    modelRotations(source, sourceRest, sourceRestWorld);
    modelRotations(target, targetRest, binding.targetRest);
    binding.sourceRestInverse.resize(sourceRestWorld.size());
    for (size_t i = 0; i < sourceRestWorld.size(); ++i) {
        binding.sourceRestInverse[i] = glm::inverse(sourceRestWorld[i]);
    }
    binding.sourceRestPosition = modelPositions(source, sourceRest);
    binding.targetRestPosition = modelPositions(target, targetRest);

    // A bone points at its one mapped child. A bone that branches (hand,
    // pelvis) or ends (head, toes) points nowhere of its own: it continues
    // the chain it hangs from and takes its parent's correction.
    binding.restCorrection.assign(targets, kIdentity);
    vector<u32> mappedChildren(targets, 0);
    vector<i32> onlyChild(targets, -1);
    for (size_t t = 0; t < targets; ++t) {
        const i32 parent = target.joints[t].parent;
        const i32 s = binding.sourceOf[t];
        if (parent < 0 || s < 0) {
            continue;
        }
        const i32 parentSource = binding.sourceOf[static_cast<size_t>(parent)];
        if (parentSource < 0 || !descendsFrom(source, s, parentSource)) {
            continue;
        }
        ++mappedChildren[static_cast<size_t>(parent)];
        onlyChild[static_cast<size_t>(parent)] = static_cast<i32>(t);
    }
    // The hands: a wrist branches, so no single direction says how it lies —
    // but its knuckles do, roll included.
    vector<Palm> palms(targets);
    for (size_t t = 0; t < targets; ++t) {
        const i32 parent = target.joints[t].parent;
        if (parent < 0 || binding.sourceOf[t] < 0 ||
            binding.sourceOf[static_cast<size_t>(parent)] < 0) {
            continue;
        }
        const str& name = target.joints[t].name;
        Palm& palm = palms[static_cast<size_t>(parent)];
        if (name.starts_with("index_01")) {
            palm.index = static_cast<i32>(t);
        } else if (name.starts_with("middle_01")) {
            palm.middle = static_cast<i32>(t);
        } else if (name.starts_with("pinky_01")) {
            palm.pinky = static_cast<i32>(t);
        }
    }
    vector<u8> ofHand(targets, 0); // the wrist and all that hangs from it
    for (size_t t = 0; t < targets; ++t) {
        const i32 parent = target.joints[t].parent;
        const i32 s = binding.sourceOf[t];
        const bool inHand = parent >= 0 && ofHand[static_cast<size_t>(parent)];
        ofHand[t] = inHand;
        if (s < 0) {
            continue;
        }
        if (palms[t].complete()) {
            const auto from = [&](i32 joint) {
                return binding.targetRestPosition[static_cast<size_t>(joint)];
            };
            const auto onto = [&](i32 joint) {
                return binding.sourceRestPosition[static_cast<size_t>(
                    binding.sourceOf[static_cast<size_t>(joint)])];
            };
            const Palm& palm = palms[t];
            const auto own = palmFrame(from(static_cast<i32>(t)),
                                       from(palm.index), from(palm.middle),
                                       from(palm.pinky));
            const auto wanted = palmFrame(onto(static_cast<i32>(t)),
                                          onto(palm.index), onto(palm.middle),
                                          onto(palm.pinky));
            if (own && wanted) {
                binding.restCorrection[t] =
                    glm::normalize(*wanted * glm::inverse(*own));
                ofHand[t] = 1;
                continue;
            }
        }
        if (mappedChildren[t] == 1) {
            const size_t child = static_cast<size_t>(onlyChild[t]);
            const size_t childSource =
                static_cast<size_t>(binding.sourceOf[child]);
            const Vec3 sourceDirection =
                binding.sourceRestPosition[childSource] -
                binding.sourceRestPosition[static_cast<size_t>(s)];
            const Vec3 targetDirection = binding.targetRestPosition[child] -
                                         binding.targetRestPosition[t];
            // Applied to the target's rest, it lays the target bone along
            // the source's.
            if (inHand) {
                // A finger rolls with its palm, then points its own way.
                const Quat palm =
                    binding.restCorrection[static_cast<size_t>(parent)];
                binding.restCorrection[t] = glm::normalize(
                    shortestArc(palm * targetDirection, sourceDirection) *
                    palm);
            } else {
                binding.restCorrection[t] =
                    shortestArc(targetDirection, sourceDirection);
            }
        } else if (parent >= 0) {
            binding.restCorrection[t] =
                binding.restCorrection[static_cast<size_t>(parent)];
        }
    }

    for (size_t t = 0; t < targets; ++t) {
        if (binding.sourceOf[t] >= 0 && mappedChildren[t] >= 2) {
            binding.hips = static_cast<i32>(t);
            break;
        }
    }
    if (binding.hips < 0) {
        for (size_t t = 0; t < targets; ++t) {
            if (binding.sourceOf[t] >= 0) {
                binding.hips = static_cast<i32>(t);
                break;
            }
        }
    }
    if (binding.hips >= 0) {
        const size_t hips = static_cast<size_t>(binding.hips);
        const f32 sourceHeight =
            binding.sourceRestPosition[static_cast<size_t>(
                binding.sourceOf[hips])].y;
        const f32 targetHeight = binding.targetRestPosition[hips].y;
        if (sourceHeight > 1.0e-4f && targetHeight > 1.0e-4f) {
            binding.hipsScale = targetHeight / sourceHeight;
        }
    }
    return binding;
}

} // namespace

Vec3 JointPath::at(f32 time) const {
    if (keys.empty()) {
        return Vec3 { 0.0f };
    }
    const f32 key = std::clamp(time * rate, 0.0f,
                               static_cast<f32>(keys.size() - 1));
    const size_t before = static_cast<size_t>(key);
    const size_t after = std::min(before + 1, keys.size() - 1);
    return glm::mix(keys[before], keys[after],
                    key - static_cast<f32>(before));
}

JointPath jointPath(const Skeleton& source, const AnimClip& clip, i32 joint,
                    const Vec3& origin, f32 scale, f32 rate) {
    JointPath path;
    path.rate = std::max(rate, 1.0f);
    if (joint < 0 || static_cast<size_t>(joint) >= source.joints.size()) {
        return path;
    }
    Pose pose;
    bindPose(source, pose);
    const Vec3 rootRest = modelPositions(source, pose)[0];
    const u32 keys = 1 + static_cast<u32>(std::ceil(
                             std::max(clip.duration, 0.0f) * path.rate));
    path.keys.reserve(keys);
    for (u32 k = 0; k < keys; ++k) {
        bindPose(source, pose);
        samplePose(clip, std::min(static_cast<f32>(k) / path.rate,
                                  clip.duration), pose);
        const vector<Vec3> positions = modelPositions(source, pose);
        path.keys.push_back((positions[static_cast<size_t>(joint)] -
                             (positions[0] - rootRest) - origin) * scale);
    }
    return path;
}

i32 retargetHips(const Skeleton& source, const Skeleton& target,
                 const RetargetMap& map) {
    return bind(source, target, map).hips;
}

Quat retargetSourceFrame(const Skeleton& source, const Skeleton& target,
                         const RetargetMap& map, i32 targetJoint) {
    const Binding binding = bind(source, target, map);
    if (targetJoint < 0 ||
        static_cast<size_t>(targetJoint) >= binding.sourceOf.size()) {
        return kIdentity;
    }
    const size_t t = static_cast<size_t>(targetJoint);
    const i32 s = binding.sourceOf[t];
    if (s < 0) {
        return kIdentity;
    }
    // target = turned * correction * targetRest and source = turned *
    // sourceRest: what is left between the two is constant.
    return glm::normalize(
        glm::inverse(binding.restCorrection[t] * binding.targetRest[t]) *
        glm::inverse(binding.sourceRestInverse[static_cast<size_t>(s)]));
}

AnimClip retargetClip(const Skeleton& source, const AnimClip& clip,
                      const Skeleton& target, const RetargetMap& map,
                      f32 sampleRate) {
    const Binding binding = bind(source, target, map);
    const size_t targets = target.joints.size();

    AnimClip out;
    out.name = clip.name;
    out.duration = clip.duration;
    out.tracks.resize(targets);

    const f32 step = 1.0f / std::max(sampleRate, 1.0f);
    const u32 intervals = clip.duration > 0.0f
                              ? static_cast<u32>(std::ceil(
                                    clip.duration / step - 1.0e-4f))
                              : 0;
    const u32 keys = intervals + 1;

    Pose sourcePose;
    vector<Quat> sourceWorld;
    vector<Quat> targetWorld(targets);
    vector<Vec3> targetPosition(targets);
    for (u32 k = 0; k < keys; ++k) {
        const f32 time =
            k == intervals ? clip.duration : static_cast<f32>(k) * step;
        bindPose(source, sourcePose);
        samplePose(clip, time, sourcePose);
        modelRotations(source, sourcePose, sourceWorld);
        const vector<Vec3> sourcePosition =
            modelPositions(source, sourcePose);

        for (size_t t = 0; t < targets; ++t) {
            const Joint& joint = target.joints[t];
            const i32 parent = joint.parent;
            const Quat parentWorld =
                parent >= 0 ? targetWorld[static_cast<size_t>(parent)]
                            : kIdentity;
            const Vec3 parentPosition =
                parent >= 0 ? targetPosition[static_cast<size_t>(parent)]
                            : Vec3 { 0.0f };
            targetPosition[t] = parentPosition +
                                parentWorld * joint.bindPosition;

            const i32 s = binding.sourceOf[t];
            if (s < 0) {
                targetWorld[t] =
                    glm::normalize(parentWorld * joint.bindRotation);
                continue;
            }
            const size_t sourceJoint = static_cast<size_t>(s);
            // How far the source turned from its rest, in model space...
            const Quat turned =
                sourceWorld[sourceJoint] * binding.sourceRestInverse[sourceJoint];
            // ...applied to the target's rest once laid along the source's.
            targetWorld[t] = glm::normalize(
                turned * binding.restCorrection[t] * binding.targetRest[t]);

            JointTrack& track = out.tracks[t];
            Quat local = glm::normalize(glm::inverse(parentWorld) *
                                        targetWorld[t]);
            // Keys stay on one side of the sphere: the runtime interpolates
            // neighbours without a detour.
            if (!track.rotations.empty() &&
                glm::dot(track.rotations.back(), local) < 0.0f) {
                local = -local;
            }
            track.rotationTimes.push_back(time);
            track.rotations.push_back(local);

            if (static_cast<i32>(t) == binding.hips) {
                const Vec3 travel = sourcePosition[sourceJoint] -
                                    binding.sourceRestPosition[sourceJoint];
                targetPosition[t] = binding.targetRestPosition[t] +
                                    travel * binding.hipsScale;
                track.positionTimes.push_back(time);
                track.positions.push_back(
                    glm::inverse(parentWorld) *
                    (targetPosition[t] - parentPosition));
            }
        }
    }
    return out;
}

void rescaleHips(Pose& pose, i32 hips, const Skeleton& reference,
                 const Skeleton& own) {
    if (hips < 0 || static_cast<size_t>(hips) >= pose.size() ||
        reference.joints.size() != own.joints.size()) {
        return;
    }
    // Hip height at rest: the hips' offset summed up their unrotated chain.
    const auto height = [hips](const Skeleton& skeleton) {
        f32 y = 0.0f;
        for (i32 at = hips; at >= 0;
             at = skeleton.joints[static_cast<size_t>(at)].parent) {
            y += skeleton.joints[static_cast<size_t>(at)].bindPosition.y;
        }
        return y;
    };
    const f32 referenceHeight = height(reference);
    if (referenceHeight <= 1.0e-4f) {
        return;
    }
    const size_t joint = static_cast<size_t>(hips);
    const Vec3 referenceRest = reference.joints[joint].bindPosition;
    const Vec3 ownRest = own.joints[joint].bindPosition;
    pose[joint].position =
        ownRest + (pose[joint].position - referenceRest) *
                      (height(own) / referenceHeight);
}

} // namespace anim
