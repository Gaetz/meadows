#include "gameplay/combat/MeleeSwing.hpp"

#include <algorithm>
#include <cmath>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include "data/forms/CoreForms.hpp" // WeaponForm
#include "gameplay/stats/Damage.hpp" // DamageEvent (applyBlock)

namespace gameplay {

SwingTiming swingTimingOf(const data::WeaponForm& weapon) {
    return { weapon.swingWindup, weapon.swingActive, weapon.swingRecovery,
             weapon.heavyChargeSeconds, weapon.swingChain };
}

void setSwingPhase(MeleeSwing& swing, SwingPhase phase) {
    if (phase == SwingPhase::Windup) {
        swing.struck.clear(); // a fresh swing hits everyone once again
        swing.kind = SwingKind::Light;
        swing.charge = 0.0f;
    }
    if (phase == SwingPhase::Windup || phase == SwingPhase::Active) {
        swing.bladeKnown = false;
    }
    swing.phase = phase;
    swing.t = 0.0f;
}

bool startSwing(MeleeSwing& swing) {
    if (swing.phase != SwingPhase::Idle) {
        return false;
    }
    swing.combo = 0;
    setSwingPhase(swing, SwingPhase::Windup);
    return true;
}

bool chainOpen(const MeleeSwing& swing, const SwingTiming& timing) {
    return swing.phase == SwingPhase::Recovery &&
           swing.t >= std::min(timing.chain, timing.recovery);
}

bool chainSwing(MeleeSwing& swing, const SwingTiming& timing) {
    if (!chainOpen(swing, timing)) {
        return false;
    }
    ++swing.combo;
    setSwingPhase(swing, SwingPhase::Windup);
    return true;
}

void stopOnHit(MeleeSwing& swing, f32 seconds) {
    swing.hitStop = std::max(swing.hitStop, seconds);
}

f32 passHitStop(MeleeSwing& swing, f32 dt) {
    const f32 held = std::clamp(swing.hitStop, 0.0f, std::max(dt, 0.0f));
    swing.hitStop -= held;
    return dt - held;
}

void updateSwing(MeleeSwing& swing, f32 dt, const SwingTiming& timing) {
    swing.t += passHitStop(swing, dt);
    switch (swing.phase) {
    case SwingPhase::Idle:
        swing.t = 0.0f;
        break;
    case SwingPhase::Windup:
        if (swing.t >= timing.windup) {
            setSwingPhase(swing, swing.holdCharge ? SwingPhase::Charging
                                                  : SwingPhase::Active);
        }
        break;
    case SwingPhase::Charging:
        break; // held until the caller releases it
    case SwingPhase::Active:
        if (swing.t >= timing.active) {
            setSwingPhase(swing, SwingPhase::Recovery);
        }
        break;
    case SwingPhase::Recovery:
        if (swing.t >= timing.recovery) {
            setSwingPhase(swing, SwingPhase::Idle);
        }
        break;
    }
}

f32 chargeFraction(const MeleeSwing& swing, const SwingTiming& timing) {
    if (swing.phase != SwingPhase::Charging) {
        return 0.0f;
    }
    return timing.charge > 0.0f ? glm::clamp(swing.t / timing.charge, 0.0f, 1.0f)
                                : 1.0f;
}

void releaseCharge(MeleeSwing& swing, const SwingTiming& timing, bool heavy) {
    if (swing.phase != SwingPhase::Charging) {
        return;
    }
    const f32 charge = chargeFraction(swing, timing);
    setSwingPhase(swing, SwingPhase::Active);
    swing.kind = heavy ? SwingKind::Heavy : SwingKind::Light;
    swing.charge = charge; // the sweep starts from the held-back pose
}

void onSwingAnimEvent(MeleeSwing& swing, std::string_view name) {
    if (name == "HitOpen" && swing.phase == SwingPhase::Windup) {
        setSwingPhase(swing, swing.holdCharge ? SwingPhase::Charging
                                              : SwingPhase::Active);
    } else if (name == "HitClose" && swing.phase == SwingPhase::Active) {
        setSwingPhase(swing, SwingPhase::Recovery);
    }
}

f32 swingSweepT(const MeleeSwing& swing, const SwingTiming& timing) {
    if (swing.phase != SwingPhase::Active || timing.active <= 0.0f) {
        return 0.0f;
    }
    return glm::clamp(swing.t / timing.active, 0.0f, 1.0f);
}

bool registerStrike(MeleeSwing& swing, u64 targetId) {
    if (std::find(swing.struck.begin(), swing.struck.end(), targetId) !=
        swing.struck.end()) {
        return false;
    }
    swing.struck.push_back(targetId);
    return true;
}

namespace {

// The three authored poses of the simulated swing, actor-local
// [cpp-tuning]. Guard matches the static viewmodel (hand 0.30 right,
// 0.34 below, 0.55 ahead, blade tilted 28 degrees forward).
struct SocketPose {
    Vec3 position;
    Quat rotation;
};

SocketPose guardPose() {
    return { Vec3 { 0.30f, -0.34f, -0.55f },
             glm::angleAxis(glm::radians(28.0f),
                            Vec3 { 1.0f, 0.0f, 0.0f }) };
}

// Armed: pulled high right, blade PITCHED FORWARD for the strike
// (~90 degrees about the actor's left-right axis — local -X pitch,
// since local -Z is forward) and rolled right.
SocketPose armedPose() {
    return { Vec3 { 0.45f, -0.18f, -0.50f },
             glm::angleAxis(glm::radians(-80.0f),
                            Vec3 { 1.0f, 0.0f, 0.0f }) *
                 glm::angleAxis(glm::radians(-65.0f),
                                Vec3 { 0.0f, 0.0f, 1.0f }) };
}

// Fully charged: pulled further back and higher than armed, the blade
// cocked over the shoulder.
SocketPose chargedPose() {
    return { Vec3 { 0.55f, -0.02f, -0.38f },
             glm::angleAxis(glm::radians(-95.0f),
                            Vec3 { 1.0f, 0.0f, 0.0f }) *
                 glm::angleAxis(glm::radians(-75.0f),
                                Vec3 { 0.0f, 0.0f, 1.0f }) };
}

// Follow-through: mirrored low left, blade still forward; Recovery's
// interpolation back to guard is what stands the sword upright again.
SocketPose throughPose() {
    return { Vec3 { -0.45f, -0.28f, -0.50f },
             glm::angleAxis(glm::radians(-80.0f),
                            Vec3 { 1.0f, 0.0f, 0.0f }) *
                 glm::angleAxis(glm::radians(65.0f),
                                Vec3 { 0.0f, 0.0f, 1.0f }) };
}

Mat4 compose(const SocketPose& a, const SocketPose& b, f32 t) {
    const Vec3 position = glm::mix(a.position, b.position, t);
    const Quat rotation = glm::slerp(a.rotation, b.rotation, t);
    return glm::translate(Mat4 { 1.0f }, position) * glm::mat4_cast(rotation);
}

// Ease-in-out keeps the simulated hand from teleporting between keys.
f32 smooth(f32 t) {
    t = glm::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

} // namespace

Mat4 swingSocketLocal(const MeleeSwing& swing, const SwingTiming& timing) {
    switch (swing.phase) {
    case SwingPhase::Idle:
        return compose(guardPose(), guardPose(), 0.0f); // = guard pose
    case SwingPhase::Windup: {
        const f32 t = timing.windup > 0.0f ? swing.t / timing.windup : 1.0f;
        return compose(guardPose(), armedPose(), smooth(t));
    }
    case SwingPhase::Charging:
        return compose(armedPose(), chargedPose(),
                       smooth(chargeFraction(swing, timing)));
    case SwingPhase::Active: {
        // Linear across the damage window: the sweep IS the hit test's
        // travel — easing here would bunch the samples at the edges. A
        // released charge starts from where the hand was held.
        const SocketPose from = swing.charge > 0.0f
            ? SocketPose { glm::mix(armedPose().position,
                                    chargedPose().position,
                                    smooth(swing.charge)),
                           glm::slerp(armedPose().rotation,
                                      chargedPose().rotation,
                                      smooth(swing.charge)) }
            : armedPose();
        return compose(from, throughPose(), swingSweepT(swing, timing));
    }
    case SwingPhase::Recovery: {
        const f32 t =
            timing.recovery > 0.0f ? swing.t / timing.recovery : 1.0f;
        return compose(throughPose(), guardPose(), smooth(t));
    }
    }
    return Mat4 { 1.0f };
}

bool segmentHitsCapsule(const Vec3& a0, const Vec3& a1, const Vec3& capA,
                        const Vec3& capB, f32 radius) {
    // Closest distance between segments (Ericson, Real-Time Collision
    // Detection 5.1.9), squared against the capsule radius.
    const Vec3 d1 = a1 - a0;
    const Vec3 d2 = capB - capA;
    const Vec3 r = a0 - capA;
    const f32 a = glm::dot(d1, d1);
    const f32 e = glm::dot(d2, d2);
    const f32 f = glm::dot(d2, r);
    f32 s = 0.0f;
    f32 t = 0.0f;
    constexpr f32 kEpsilon = 1e-8f;
    if (a <= kEpsilon && e <= kEpsilon) {
        // Both degenerate: point vs point.
    } else if (a <= kEpsilon) {
        t = glm::clamp(f / e, 0.0f, 1.0f);
    } else {
        const f32 c = glm::dot(d1, r);
        if (e <= kEpsilon) {
            s = glm::clamp(-c / a, 0.0f, 1.0f);
        } else {
            const f32 b = glm::dot(d1, d2);
            const f32 denom = a * e - b * b;
            s = denom > kEpsilon
                    ? glm::clamp((b * f - c * e) / denom, 0.0f, 1.0f)
                    : 0.0f;
            t = (b * s + f) / e;
            if (t < 0.0f) {
                t = 0.0f;
                s = glm::clamp(-c / a, 0.0f, 1.0f);
            } else if (t > 1.0f) {
                t = 1.0f;
                s = glm::clamp((b - c) / a, 0.0f, 1.0f);
            }
        }
    }
    const Vec3 closest1 = a0 + d1 * s;
    const Vec3 closest2 = capA + d2 * t;
    const Vec3 gap = closest1 - closest2;
    return glm::dot(gap, gap) < radius * radius;
}

CapsuleSegment humanoidCapsule(const Vec3& feet, bool crouched) {
    constexpr f32 kRadius = 0.4f;
    const f32 height = crouched ? 0.9f : 1.8f;
    return { feet + Vec3 { 0.0f, kRadius, 0.0f },
             feet + Vec3 { 0.0f, height - kRadius, 0.0f }, kRadius };
}

bool segmentHitsActor(const Vec3& a0, const Vec3& a1, const Vec3& feet,
                      bool crouched) {
    const CapsuleSegment capsule = humanoidCapsule(feet, crouched);
    return segmentHitsCapsule(a0, a1, capsule.a, capsule.b, capsule.radius);
}

BladeSweep advanceBlade(MeleeSwing& swing, const Vec3& grip,
                        const Vec3& tip) {
    const BladeSweep sweep { swing.bladeKnown ? swing.bladeGrip : grip,
                             swing.bladeKnown ? swing.bladeTip : tip, grip,
                             tip };
    swing.bladeKnown = true;
    swing.bladeGrip = grip;
    swing.bladeTip = tip;
    return sweep;
}

bool sweepHitsActor(const BladeSweep& sweep, const Vec3& feet,
                    bool crouched) {
    // Steps shorter than the capsule's radius cannot straddle it. The cap
    // bounds a teleport (a load, a door), which is no strike.
    constexpr f32 kStep = 0.2f;
    constexpr u32 kMaxSteps = 32;
    const Vec3 from = sweep.fromTip - sweep.fromGrip;
    const Vec3 to = sweep.tip - sweep.grip;
    const f32 fromLength = glm::length(from);
    const f32 toLength = glm::length(to);
    const f32 travel = std::max(glm::length(sweep.tip - sweep.fromTip),
                                glm::length(sweep.grip - sweep.fromGrip));
    const u32 steps = std::clamp(
        static_cast<u32>(std::ceil(std::min(travel / kStep, 1.0e3f))), 1u,
        kMaxSteps);
    for (u32 i = 1; i <= steps; ++i) {
        const f32 t = static_cast<f32>(i) / static_cast<f32>(steps);
        const Vec3 grip = glm::mix(sweep.fromGrip, sweep.grip, t);
        // The blade turns, it does not shrink: the chord between the two
        // directions is brought back to the blade's length.
        Vec3 blade = glm::mix(from, to, t);
        const f32 length = glm::length(blade);
        if (length > 1.0e-4f) {
            blade *= glm::mix(fromLength, toLength, t) / length;
        }
        if (segmentHitsActor(grip, grip + blade, feet, crouched)) {
            return true;
        }
    }
    return false;
}

bool segmentHitsHead(const Vec3& a0, const Vec3& a1, const Vec3& feet,
                     bool crouched) {
    constexpr f32 kHeadRadius = 0.15f;
    const CapsuleSegment body = humanoidCapsule(feet, crouched);
    const Vec3 center { feet.x, body.b.y + body.radius - kHeadRadius, feet.z };
    // A degenerate capsule (both ends at the center) = a sphere.
    return segmentHitsCapsule(a0, a1, center, center, kHeadRadius);
}

BlockResult applyBlock(DamageEvent& event, const BlockParams& params) {
    // Horizontal cone: guards care about compass direction, not height.
    Vec3 facing { params.defenderFacing.x, 0.0f, params.defenderFacing.z };
    Vec3 to { params.attackerPos.x - params.defenderPos.x, 0.0f,
              params.attackerPos.z - params.defenderPos.z };
    const f32 facingLen = glm::length(facing);
    const f32 toLen = glm::length(to);
    if (facingLen < 1e-4f) {
        return {}; // no facing, no guard
    }
    // Point-blank counts as in front: the attacker is ON the defender.
    if (toLen >= 1e-4f) {
        const f32 cosHalf =
            std::cos(glm::radians(glm::clamp(params.angleDegrees, 0.0f,
                                             360.0f) *
                                  0.5f));
        if (glm::dot(facing / facingLen, to / toLen) < cosHalf) {
            return {}; // outside the guard cone
        }
    }
    const bool exhausted = params.defenderEnergy <= 0.0f;
    // A freshly raised guard parries CLEAN: nothing through — not even
    // the weapon's own posture damage — and the caller punishes the
    // attacker's poise instead. An EMPTY guard never parries (STATS.md
    // §4: no energy, no finesse).
    if (!exhausted && params.guardSeconds >= 0.0f &&
        params.perfectWindow > 0.0f &&
        params.guardSeconds <= params.perfectWindow) {
        for (DamageChannel& channel : event.channels) {
            channel.amount = 0.0f;
        }
        event.postureAmount = 0.0f;
        return { true, true, false };
    }
    f32 blocked = 0.0f;
    const f32 factor = glm::clamp(params.factor, 0.0f, 1.0f);
    for (DamageChannel& channel : event.channels) {
        const f32 cut = channel.amount * factor;
        channel.amount -= cut;
        blocked += cut;
    }
    event.postureAmount += blocked * glm::max(params.postureFactor, 0.0f);
    if (exhausted) {
        // The empty-guard punish: crit-sensitivity% of max posture on
        // top of the normal routing — the broken guard staggers.
        event.postureAmount += glm::max(params.emptyGuardPosture, 0.0f);
    }
    return { true, false, exhausted };
}

void tickGuard(MeleeSwing& swing, bool blocking, f32 dt) {
    if (!blocking) {
        swing.guardSeconds = -1.0f;
    } else if (swing.guardSeconds < 0.0f) {
        swing.guardSeconds = 0.0f; // raised THIS frame: the window opens
    } else {
        swing.guardSeconds += dt;
    }
    if (swing.guardHit >= 0.0f) {
        swing.guardHit = swing.guardHit > 1.0f ? -1.0f : swing.guardHit + dt;
    }
}

void noteGuardHit(MeleeSwing& swing) { swing.guardHit = 0.0f; }

Mat4 guardSocketLocal() {
    // Oblique across the front: hand pulled center-low, blade rolled so
    // the tip points up-left over the shoulder line, slightly laid
    // forward. [cpp-tuning]
    return glm::translate(Mat4 { 1.0f }, Vec3 { 0.16f, -0.34f, -0.50f }) *
           glm::mat4_cast(
               glm::angleAxis(glm::radians(-18.0f),
                              Vec3 { 1.0f, 0.0f, 0.0f }) *
               glm::angleAxis(glm::radians(52.0f),
                              Vec3 { 0.0f, 0.0f, 1.0f }));
}

} // namespace gameplay
