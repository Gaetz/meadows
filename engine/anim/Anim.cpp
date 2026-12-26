#include "engine/anim/Anim.hpp"

#include <algorithm>
#include <cmath>

#include <glm/gtc/matrix_transform.hpp>

namespace anim {

namespace {

// Keyframe interpolation: index of the key at or before `time`, plus the
// normalized fraction toward the next key.
template<typename T>
T sampleChannel(const vector<f32>& times, const vector<T>& values, f32 time,
                const T& fallback) {
    if (times.empty()) {
        return fallback;
    }
    if (time <= times.front()) {
        return values.front();
    }
    if (time >= times.back()) {
        return values.back();
    }
    const auto upper = std::upper_bound(times.begin(), times.end(), time);
    const size_t index = static_cast<size_t>(upper - times.begin()) - 1;
    const f32 span = times[index + 1] - times[index];
    const f32 alpha = span > 1e-8f ? (time - times[index]) / span : 0.0f;
    if constexpr (std::is_same_v<T, Quat>) {
        return glm::slerp(values[index], values[index + 1], alpha);
    } else {
        return glm::mix(values[index], values[index + 1], alpha);
    }
}

} // namespace

i32 Skeleton::findJoint(std::string_view name) const {
    for (size_t i = 0; i < joints.size(); ++i) {
        if (joints[i].name == name) {
            return static_cast<i32>(i);
        }
    }
    return -1;
}

Quat shortestArc(Vec3 from, Vec3 to) {
    const f32 fromLength = glm::length(from);
    const f32 toLength = glm::length(to);
    if (fromLength < 1.0e-6f || toLength < 1.0e-6f) {
        return Quat { 1.0f, 0.0f, 0.0f, 0.0f };
    }
    from /= fromLength;
    to /= toLength;
    const f32 cosine = glm::dot(from, to);
    if (cosine > 0.999999f) {
        return Quat { 1.0f, 0.0f, 0.0f, 0.0f };
    }
    if (cosine < -0.999999f) {
        // Opposite: half a turn about any axis square to `from`.
        Vec3 axis = glm::cross(from, Vec3 { 1.0f, 0.0f, 0.0f });
        if (glm::length(axis) < 1.0e-3f) {
            axis = glm::cross(from, Vec3 { 0.0f, 1.0f, 0.0f });
        }
        return glm::angleAxis(3.14159265f, glm::normalize(axis));
    }
    const Vec3 axis = glm::cross(from, to);
    return glm::normalize(Quat { 1.0f + cosine, axis.x, axis.y, axis.z });
}

void bindPose(const Skeleton& skeleton, Pose& out) {
    out.resize(skeleton.joints.size());
    for (size_t i = 0; i < skeleton.joints.size(); ++i) {
        out[i] = { skeleton.joints[i].bindPosition,
                   skeleton.joints[i].bindRotation,
                   skeleton.joints[i].bindScale };
    }
}

void samplePose(const AnimClip& clip, f32 time, Pose& inOut) {
    const size_t joints = std::min(inOut.size(), clip.tracks.size());
    for (size_t i = 0; i < joints; ++i) {
        const JointTrack& track = clip.tracks[i];
        if (!track.positions.empty()) {
            inOut[i].position = sampleChannel(track.positionTimes,
                                              track.positions, time,
                                              inOut[i].position);
        }
        if (!track.rotations.empty()) {
            inOut[i].rotation = sampleChannel(track.rotationTimes,
                                              track.rotations, time,
                                              inOut[i].rotation);
        }
        if (!track.scales.empty()) {
            inOut[i].scale = sampleChannel(track.scaleTimes, track.scales,
                                           time, inOut[i].scale);
        }
    }
}

void blendPose(const Pose& from, const Pose& to, f32 alpha, Pose& out) {
    const size_t joints = std::min(from.size(), to.size());
    out.resize(joints);
    for (size_t i = 0; i < joints; ++i) {
        out[i].position = glm::mix(from[i].position, to[i].position, alpha);
        out[i].rotation = glm::slerp(from[i].rotation, to[i].rotation,
                                     alpha);
        out[i].scale = glm::mix(from[i].scale, to[i].scale, alpha);
    }
}

void layerPose(const Pose& over, const vector<f32>& weights, Pose& inOut) {
    const size_t joints =
        std::min({ over.size(), inOut.size(), weights.size() });
    for (size_t i = 0; i < joints; ++i) {
        const f32 weight = weights[i];
        if (weight <= 0.0f) {
            continue;
        }
        inOut[i].position =
            glm::mix(inOut[i].position, over[i].position, weight);
        inOut[i].rotation =
            glm::slerp(inOut[i].rotation, over[i].rotation, weight);
        inOut[i].scale = glm::mix(inOut[i].scale, over[i].scale, weight);
    }
}

f32 gaitPhase(const Skeleton& skeleton, const AnimClip& clip,
              std::string_view leftFoot, std::string_view rightFoot) {
    const i32 left = skeleton.findJoint(leftFoot);
    const i32 right = skeleton.findJoint(rightFoot);
    if (left < 0 || right < 0 || clip.duration <= 0.0f) {
        return 0.0f;
    }
    // The first harmonic of how far one foot leads the other (a character
    // faces +z): steadier than looking for the widest step.
    constexpr u32 kSamples = 32;
    f32 cosine = 0.0f;
    f32 sine = 0.0f;
    Pose pose;
    vector<Mat4> model;
    for (u32 i = 0; i < kSamples; ++i) {
        const f32 share = static_cast<f32>(i) / kSamples;
        bindPose(skeleton, pose);
        samplePose(clip, share * clip.duration, pose);
        modelMatrices(skeleton, pose, model);
        const f32 lead = model[static_cast<size_t>(left)][3].z -
                         model[static_cast<size_t>(right)][3].z;
        cosine += lead * std::cos(share * 6.2831853f);
        sine += lead * std::sin(share * 6.2831853f);
    }
    if (std::abs(cosine) + std::abs(sine) < 1.0e-5f) {
        return 0.0f;
    }
    return glm::fract(std::atan2(sine, cosine) / 6.2831853f);
}

vector<f32> footfalls(const Skeleton& skeleton, const AnimClip& clip,
                      std::string_view leftFoot, std::string_view rightFoot) {
    vector<f32> falls;
    const array<i32, 2> feet { skeleton.findJoint(leftFoot),
                               skeleton.findJoint(rightFoot) };
    if (feet[0] < 0 || feet[1] < 0 || clip.duration <= 0.0f) {
        return falls;
    }
    constexpr u32 kSamples = 64;
    // Past this share of the foot's rise it is in the air; back within so
    // many metres of its lowest it has landed. Two bounds, so a wobble near
    // the ground is no step.
    constexpr f32 kLifted = 0.5f;
    constexpr f32 kLanded = 0.015f;
    constexpr f32 kLeastRise = 0.02f; // m; less is a shuffle on the spot
    array<array<f32, kSamples>, 2> heights;
    Pose pose;
    vector<Mat4> model;
    for (u32 i = 0; i < kSamples; ++i) {
        bindPose(skeleton, pose);
        samplePose(clip, clip.duration * static_cast<f32>(i) / kSamples, pose);
        modelMatrices(skeleton, pose, model);
        for (size_t side = 0; side < 2; ++side) {
            heights[side][i] = model[static_cast<size_t>(feet[side])][3].y;
        }
    }
    for (const array<f32, kSamples>& height : heights) {
        const auto [lowest, highest] =
            std::minmax_element(height.begin(), height.end());
        const f32 rise = *highest - *lowest;
        if (rise < kLeastRise) {
            continue;
        }
        const f32 landed = *lowest + std::min(kLanded, 0.25f * rise);
        const u32 top = static_cast<u32>(highest - height.begin());
        bool lifted = true;
        for (u32 k = 1; k <= kSamples; ++k) {
            const f32 before = height[(top + k - 1) % kSamples];
            const f32 now = height[(top + k) % kSamples];
            lifted |= now > *lowest + kLifted * rise;
            if (!lifted || now > landed) {
                continue;
            }
            lifted = false;
            const f32 part = (before - landed) / std::max(before - now, 1.0e-6f);
            const f32 at = static_cast<f32>(top + k - 1) +
                           glm::clamp(part, 0.0f, 1.0f);
            falls.push_back(glm::fract(at / kSamples) * clip.duration);
        }
    }
    std::sort(falls.begin(), falls.end());
    return falls;
}

void modelMatrices(const Skeleton& skeleton, const Pose& pose,
                   vector<Mat4>& out) {
    out.resize(skeleton.joints.size());
    for (size_t i = 0; i < skeleton.joints.size(); ++i) {
        Mat4 local = glm::translate(Mat4 { 1.0f }, pose[i].position) *
                     glm::mat4_cast(pose[i].rotation) *
                     glm::scale(Mat4 { 1.0f }, pose[i].scale);
        const i32 parent = skeleton.joints[i].parent;
        // Parents precede children: out[parent] is already final.
        out[i] = parent >= 0 ? out[parent] * local : local;
    }
}

void skinMatrices(const Skeleton& skeleton, const Pose& pose,
                  vector<Mat4>& out) {
    modelMatrices(skeleton, pose, out);
    for (size_t i = 0; i < skeleton.joints.size(); ++i) {
        out[i] = out[i] * skeleton.joints[i].inverseBind;
    }
}

namespace {
template<typename T>
void sliceChannel(vector<f32>& times, vector<T>& values, f32 start, f32 end,
                  const T& fallback) {
    if (times.empty()) {
        return;
    }
    vector<f32> outTimes { 0.0f };
    vector<T> outValues { sampleChannel(times, values, start, fallback) };
    if (end > start) {
        for (size_t k = 0; k < times.size(); ++k) {
            if (times[k] > start && times[k] < end) {
                outTimes.push_back(times[k] - start);
                outValues.push_back(values[k]);
            }
        }
        outTimes.push_back(end - start);
        outValues.push_back(sampleChannel(times, values, end, fallback));
    }
    times = std::move(outTimes);
    values = std::move(outValues);
}
} // namespace

AnimClip sliceClip(const AnimClip& clip, f32 start, f32 end) {
    const f32 from = std::clamp(start, 0.0f, clip.duration);
    const f32 to = end < 0.0f ? clip.duration
                              : std::clamp(end, from, clip.duration);
    AnimClip out = clip;
    out.duration = to - from;
    for (JointTrack& track : out.tracks) {
        sliceChannel(track.positionTimes, track.positions, from, to,
                     Vec3 { 0.0f });
        sliceChannel(track.rotationTimes, track.rotations, from, to,
                     Quat { 1.0f, 0.0f, 0.0f, 0.0f });
        sliceChannel(track.scaleTimes, track.scales, from, to, Vec3 { 1.0f });
    }
    return out;
}

// --- GraphInstance --------------------------------------------------------------

GraphInstance::GraphInstance(const GraphDesc& desc)
    : desc { desc }, current { desc.initialState } {}

void GraphInstance::setParam(std::string_view name, f32 value) {
    params[str { name }] = value;
}

f32 GraphInstance::param(std::string_view name) const {
    const auto it = params.find(str { name });
    return it != params.end() ? it->second : 0.0f;
}

f32 GraphInstance::playbackRate(const GraphState& state,
                                f32 entitySpeed) const {
    f32 rate = state.speed;
    if (state.referenceSpeed > 0.0f && entitySpeed > 0.0f) {
        rate *= entitySpeed / state.referenceSpeed; // anti foot-sliding
    }
    return rate;
}

GaitMix gaitMixAt(const vector<GraphGait>& gaits, f32 speed) {
    GaitMix mix;
    for (u32 i = 0; i + 1 < gaits.size(); ++i) {
        mix = { i, i + 1,
                std::clamp((speed - gaits[i].speed) /
                               std::max(gaits[i + 1].speed - gaits[i].speed,
                                        1.0e-3f),
                           0.0f, 1.0f) };
        if (speed <= gaits[i + 1].speed) {
            break;
        }
    }
    return mix;
}

void GraphInstance::advanceGait(const GraphState& state, f32& phase, f32 dt,
                                f32 entitySpeed, bool fireEvents) {
    const GaitMix mix = gaitMixAt(state.gaits, std::abs(entitySpeed));
    // Ground covered by one cycle: what keeps a planted foot planted.
    const auto stride = [&](u32 gait) {
        const GraphGait& g = state.gaits[gait];
        return g.speed * desc.clips[g.clip].duration;
    };
    const f32 cycle =
        std::max(glm::mix(stride(mix.from), stride(mix.to), mix.weight),
                 1.0e-3f);
    const f32 step = dt * state.speed * entitySpeed / cycle;
    const f32 before = phase;
    phase = glm::fract(phase + step);
    if (!fireEvents || !eventSink || step == 0.0f) {
        return;
    }
    // The heavier gait speaks for both: its feet are the ones seen.
    const GraphGait& heard =
        state.gaits[mix.weight < 0.5f ? mix.from : mix.to];
    if (heard.clip >= desc.clipEvents.size()) {
        return;
    }
    const f32 duration = std::max(desc.clips[heard.clip].duration, 1.0e-3f);
    for (const AnimEvent& event : desc.clipEvents[heard.clip]) {
        // How far along the way the event lies, from where the step began.
        const f32 at = glm::fract(event.time / duration - heard.phase);
        const f32 ahead = step > 0.0f ? glm::fract(at - before)
                                      : glm::fract(before - at);
        if (ahead > 0.0f && ahead <= std::abs(step)) {
            eventSink(event.name);
        }
    }
}

void GraphInstance::advanceTime(f32 dt, f32 entitySpeed) {
    gaitSpeed = std::abs(entitySpeed);
    const auto advance = [&](u32 stateIndex, f32& time, bool fireEvents) {
        const GraphState& state = desc.states[stateIndex];
        if (!state.gaits.empty()) {
            advanceGait(state, time, dt, entitySpeed, fireEvents);
            return;
        }
        const AnimClip& clip = desc.clips[state.clip];
        const f32 previous = time;
        time += dt * playbackRate(state, entitySpeed);
        const f32 unwrapped = time;
        bool wrapped = false;
        if (clip.duration > 0.0f && time >= clip.duration) {
            wrapped = state.loop;
            time = state.loop ? std::fmod(time, clip.duration)
                              : clip.duration;
        }
        if (fireEvents && eventSink &&
            state.clip < desc.clipEvents.size()) {
            for (const AnimEvent& event : desc.clipEvents[state.clip]) {
                // Crossed this frame — including the sliver AFTER a loop
                // wrap (an event early in the clip used to slip a whole
                // extra loop when the wrap frame jumped past it).
                if ((event.time > previous && event.time <= unwrapped) ||
                    (wrapped && event.time <= time)) {
                    eventSink(event.name);
                }
            }
        }
    };
    advance(current, currentTime, true);
    if (blendRemaining > 0.0f) {
        advance(next, nextTime, false);
        blendRemaining -= dt;
        if (blendRemaining <= 0.0f) {
            current = next;
            currentTime = nextTime;
            blendRemaining = 0.0f;
        }
    }
}

void GraphInstance::checkTransitions() {
    if (blendRemaining > 0.0f) {
        return; // one transition at a time
    }
    for (const GraphTransition& transition : desc.transitions) {
        if (transition.from >= 0 &&
            static_cast<u32>(transition.from) != current) {
            continue;
        }
        if (transition.to == current) {
            continue;
        }
        if (transition.waitForEnd) {
            const GraphState& state = desc.states[current];
            const AnimClip& clip = desc.clips[state.clip];
            if (state.loop || currentTime < clip.duration) {
                continue;
            }
        }
        if (!transition.param.empty()) {
            const f32 value = param(transition.param);
            const bool pass = transition.greater
                                  ? value > transition.threshold
                                  : value < transition.threshold;
            if (!pass) {
                continue;
            }
        }
        if (!transition.requiredTag.empty() &&
            (!tagCheck || !tagCheck(transition.requiredTag))) {
            continue;
        }
        if (!transition.blockedTag.empty() && tagCheck &&
            tagCheck(transition.blockedTag)) {
            continue;
        }
        if (!transition.conditionRef.empty() &&
            (!conditionCheck || !conditionCheck(transition.conditionRef))) {
            continue; // fails closed, like requiredTag without a tagCheck
        }
        startTransition(transition);
        return;
    }
}

void GraphInstance::startTransition(const GraphTransition& transition) {
    if (transition.blendTime <= 0.0f) {
        current = transition.to;
        currentTime = 0.0f;
        return;
    }
    next = transition.to;
    nextTime = 0.0f;
    blendRemaining = transition.blendTime;
    blendDuration = transition.blendTime;
}

void GraphInstance::update(f32 dt, f32 entitySpeed) {
    if (desc.states.empty()) {
        return;
    }
    advanceTime(dt, entitySpeed);
    checkTransitions();
}

GraphInstance::StateMix GraphInstance::stateMix() const {
    if (blendRemaining <= 0.0f || blendDuration <= 0.0f) {
        return { current, current, 0.0f };
    }
    return { current, next, 1.0f - blendRemaining / blendDuration };
}

f32 GraphInstance::stride() const {
    if (desc.states.empty()) {
        return 1.0f;
    }
    const auto of = [&](u32 index) {
        const GraphState& state = desc.states[index];
        if (state.gaits.empty()) {
            return 1.0f;
        }
        const GaitMix mix = gaitMixAt(state.gaits, gaitSpeed);
        return glm::mix(state.gaits[mix.from].stride,
                        state.gaits[mix.to].stride, mix.weight);
    };
    const StateMix mix = stateMix();
    return glm::mix(of(mix.from), of(mix.to), mix.weight);
}

f32 GraphInstance::planted() const {
    if (desc.states.empty()) {
        return 0.0f;
    }
    const StateMix mix = stateMix();
    return glm::mix(desc.states[mix.from].planted ? 1.0f : 0.0f,
                    desc.states[mix.to].planted ? 1.0f : 0.0f, mix.weight);
}

void GraphInstance::sampleState(const GraphState& state, f32 time,
                                Pose& inOut) const {
    if (state.gaits.empty()) {
        samplePose(desc.clips[state.clip], time, inOut);
        return;
    }
    // Both gaits at the same point of the stride, whatever their lengths.
    const auto sample = [&](u32 index, Pose& out) {
        const GraphGait& gait = state.gaits[index];
        const AnimClip& clip = desc.clips[gait.clip];
        samplePose(clip, glm::fract(time + gait.phase) * clip.duration, out);
    };
    const GaitMix mix = gaitMixAt(state.gaits, gaitSpeed);
    if (mix.weight >= 1.0f) {
        sample(mix.to, inOut);
        return;
    }
    Pose faster;
    if (mix.weight > 0.0f) {
        faster = inOut;
        sample(mix.to, faster);
    }
    sample(mix.from, inOut);
    if (mix.weight > 0.0f) {
        blendPose(inOut, faster, mix.weight, inOut);
    }
}

void GraphInstance::evaluate(Pose& inOut) const {
    if (desc.states.empty()) {
        return;
    }
    Pose target;
    const bool blending = blendRemaining > 0.0f && blendDuration > 0.0f;
    if (blending) {
        target = inOut;
    }
    sampleState(desc.states[current], currentTime, inOut);
    if (blending) {
        sampleState(desc.states[next], nextTime, target);
        const f32 alpha = 1.0f - blendRemaining / blendDuration;
        blendPose(inOut, target, alpha, inOut);
    }
}

} // namespace anim
