#pragma once

// Subsystem map: docs/ARCHITECTURE.md

#include <functional>
#include <unordered_map>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "engine/core/Defines.hpp"

// The animation seam (docs/ARCHITECTURE.md): a pure, headless runtime over
// PLAIN structs — no data:: dependency (rule: engine consumes params, the
// world/runtime layer maps Forms onto them via world/scene/AnimBridge).
// Deterministic by construction (same clip + times = same pose), so it
// doctests without a renderer, like the rest of the sim.
//
// NO root motion — the character controller owns
// movement; GraphState::referenceSpeed rescales playback against entity
// speed to hide foot sliding.
//
// Planned extension points:
//  - GPU skinning: skinMatrices() output -> bone-palette SSBO (the RHI
//    compute/storage extension already exists), skinned vertex shader;
//  - events -> gameplay: route GraphInstance's event callback into the
//    EventBus / GAS hit windows (AnimEventForm names are the contract).

namespace anim {

struct Joint {
    str name;
    i32 parent { -1 }; // index into Skeleton::joints, -1 = root
    Mat4 inverseBind { 1.0f };
    Vec3 bindPosition { 0.0f };
    Quat bindRotation { 1.0f, 0.0f, 0.0f, 0.0f };
    Vec3 bindScale { 1.0f };
};

struct Skeleton {
    vector<Joint> joints; // parents always before children
    i32 findJoint(std::string_view name) const;
};

struct JointPose {
    Vec3 position { 0.0f };
    Quat rotation { 1.0f, 0.0f, 0.0f, 0.0f };
    Vec3 scale { 1.0f };
};
using Pose = vector<JointPose>;

// Per-joint keyframe channels; empty channel = keep the pose's current
// value (clips may animate a subset of joints).
struct JointTrack {
    vector<f32> positionTimes;
    vector<Vec3> positions;
    vector<f32> rotationTimes;
    vector<Quat> rotations;
    vector<f32> scaleTimes;
    vector<Vec3> scales;
};

struct AnimClip {
    str name;
    f32 duration { 0.0f };
    vector<JointTrack> tracks; // indexed like Skeleton::joints
};

// The shortest rotation taking direction `from` onto `to` (any lengths;
// identity when either is null).
Quat shortestArc(Vec3 from, Vec3 to);

void bindPose(const Skeleton& skeleton, Pose& out);
// Samples animated channels over `inOut` (call bindPose first, or blend
// over another sampled pose). `time` is clamped or wrapped by the caller.
void samplePose(const AnimClip& clip, f32 time, Pose& inOut);
void blendPose(const Pose& from, const Pose& to, f32 alpha, Pose& out);
// A layer: `over` on top of `inOut`, each joint by its own weight (0 = left
// alone). Local turns: a joint keeps its parent's motion.
void layerPose(const Pose& over, const vector<f32>& weights, Pose& inOut);
// Where in its cycle a gait puts the left foot furthest ahead of the right,
// 0..1: what two gaits are lined up by before they are mixed. 0 when the
// skeleton lacks a foot.
f32 gaitPhase(const Skeleton& skeleton, const AnimClip& clip,
              std::string_view leftFoot = "foot_l",
              std::string_view rightFoot = "foot_r");
// When each foot comes down in a gait that loops, clip seconds in order: the
// moment it is back near the ground after having been lifted. Empty for a
// foot that never leaves it, and when the skeleton lacks the feet.
vector<f32> footfalls(const Skeleton& skeleton, const AnimClip& clip,
                      std::string_view leftFoot = "foot_l",
                      std::string_view rightFoot = "foot_r");
// Local poses -> model-space joint matrices.
void modelMatrices(const Skeleton& skeleton, const Pose& pose,
                   vector<Mat4>& out);
// Model matrices x inverse bind: the GPU bone palette.
void skinMatrices(const Skeleton& skeleton, const Pose& pose,
                  vector<Mat4>& out);

// The [start, end] slice of a clip, re-timed to start at 0 (both bounds
// clamped to the clip; end < 0 = the clip's end). Each channel keeps its
// keys inside the slice plus a key sampled at each bound, so the slice
// plays exactly as that stretch of the source. start == end yields a
// one-frame pose (duration 0).
AnimClip sliceClip(const AnimClip& clip, f32 start, f32 end);

// --- Graph runtime -------------------------------------------------------------

struct AnimEvent {
    f32 time { 0.0f };
    str name;
};

// One gait of a blended state: a cycle, the ground speed it was made for,
// and where its left foot leads (gaitPhase).
struct GraphGait {
    u32 clip { 0 };
    f32 speed { 1.0f }; // m/s at rate 1
    f32 phase { 0.0f };
    // The feet are thrown this much further than the clip has them (whoever
    // poses the legs does it: FootPlanter), so `speed` counts it in.
    f32 stride { 1.0f };
};

struct GraphState {
    u32 clip { 0 }; // index into GraphDesc::clips
    f32 speed { 1.0f };
    bool loop { true };
    f32 referenceSpeed { 0.0f }; // > 0: playback *= entitySpeed / this
    // Its feet stand on the ground: they follow it where it is not level
    // (FootPlanter). Not a jump, nor a man lying down.
    bool planted { false };
    // Not empty = a BLENDED state (walk, jog, sprint): the two gaits around
    // the entity's speed are mixed, in step with each other, at the cadence
    // that keeps the feet on the ground. Slowest first. `clip` and
    // `referenceSpeed` are then unused; its time is a share of the cycle.
    vector<GraphGait> gaits {};
};

// The two gaits a speed falls between, and how much of the second.
struct GaitMix {
    u32 from { 0 };
    u32 to { 0 };
    f32 weight { 0.0f };
};
GaitMix gaitMixAt(const vector<GraphGait>& gaits, f32 speed);

struct GraphTransition {
    i32 from { -1 }; // state index, -1 = any state
    u32 to { 0 };
    str param;       // "" = unconditional (still gated by tags/waitForEnd)
    bool greater { true };
    f32 threshold { 0.0f };
    str requiredTag;
    str blockedTag;
    f32 blendTime { 0.15f };
    bool waitForEnd { false };
    // Full condition-evaluator gate: an opaque id the
    // runtime hands back through the condition callback — the graph never
    // sees gameplay types, same seam as tags. "" = ungated (the common
    // case pays no callback). Fails closed when set without a callback.
    str conditionRef {};
};

struct GraphDesc {
    vector<AnimClip> clips;
    vector<vector<AnimEvent>> clipEvents; // parallel to clips
    vector<GraphState> states;
    vector<GraphTransition> transitions;
    u32 initialState { 0 };
};

// One animated entity. Owns current/next state + cross-fade; parameters
// are floats, tag gates go through a callback (the gameplay layer plugs
// its TagContainer in — the graph never sees gameplay types).
class GraphInstance {
public:
    using TagCheck = std::function<bool(std::string_view tag)>;
    using ConditionCheck = std::function<bool(std::string_view conditionRef)>;
    using EventSink = std::function<void(std::string_view name)>;

    explicit GraphInstance(const GraphDesc& desc);

    void setParam(std::string_view name, f32 value);
    f32 param(std::string_view name) const;
    void setTagCheck(TagCheck check) { tagCheck = std::move(check); }
    void setConditionCheck(ConditionCheck check) {
        conditionCheck = std::move(check);
    }
    void setEventSink(EventSink sink) { eventSink = std::move(sink); }

    // Advances time (firing crossed events), evaluates transitions, and
    // progresses the cross-fade. `entitySpeed` feeds referenceSpeed sync and
    // picks the gaits of a blended state; negative = walking backwards, the
    // cycle runs the other way.
    void update(f32 dt, f32 entitySpeed = 0.0f);

    // Writes the current (possibly blended) pose over `inOut`.
    void evaluate(Pose& inOut) const;

    u32 currentState() const { return current; }
    // What plays now: `weight` of `to` over `from`, the same state where
    // nothing fades.
    struct StateMix {
        u32 from { 0 };
        u32 to { 0 };
        f32 weight { 0.0f };
    };
    StateMix stateMix() const;
    // GraphGait::stride and GraphState::planted (0..1) of what plays now,
    // mixed as the poses are.
    f32 stride() const;
    f32 planted() const;
    // The state being faded to, else the current one.
    u32 leadingState() const { return blendRemaining > 0.0f ? next : current; }
    bool blending() const { return blendRemaining > 0.0f; }

private:
    f32 playbackRate(const GraphState& state, f32 entitySpeed) const;
    void advanceTime(f32 dt, f32 entitySpeed);
    void advanceGait(const GraphState& state, f32& phase, f32 dt,
                     f32 entitySpeed, bool fireEvents);
    void sampleState(const GraphState& state, f32 time, Pose& inOut) const;
    void checkTransitions();
    void startTransition(const GraphTransition& transition);

    const GraphDesc& desc;
    u32 current { 0 };
    f32 currentTime { 0.0f };
    u32 next { 0 };            // valid while blending
    f32 nextTime { 0.0f };
    f32 blendRemaining { 0.0f };
    f32 blendDuration { 0.0f };
    f32 gaitSpeed { 0.0f }; // |entitySpeed| of the last update
    std::unordered_map<str, f32> params;
    TagCheck tagCheck;
    ConditionCheck conditionCheck;
    EventSink eventSink;
};

} // namespace anim
