#pragma once

#include <string_view>

#include <glm/glm.hpp>

#include "engine/core/Defines.hpp"

// The melee swing (docs/ARCHITECTURE.md §4.2): the attack is an arc the
// VISIBLE blade travels, and damage
// lands only when that blade touches the target. One state machine and one
// hit test shared by the player (camera-driven socket) and the NPCs
// (Sword_Attack clip drives the hand; the sword rides the hand joint).
//
// Activation gates (energy cost, cooldown) are NOT here — they are the
// attack AbilityForm's job (tryActivate), per §6. This file owns what
// happens AFTER the ability fires.

namespace data {
struct WeaponForm;
}

namespace gameplay {

struct DamageEvent; // stats/Damage.hpp — mutated by applyBlock

// Idle -> Windup -> Active (the damaging sweep) -> Recovery -> Idle.
// Windup and Active are committed: nothing starts another attack. Recovery
// plays out by itself back to Idle, but once open (SwingTiming::chain) a
// new attack cuts it short and goes on as the next of the chain
// (chainSwing).
// A swing still held at the end of its windup detours through Charging
// (blade held back) until the caller releases it (releaseCharge).
enum class SwingPhase : u8 { Idle, Windup, Charging, Active, Recovery };

// Light = the plain swing; Heavy = released from a FULL charge (the
// motion values apply, and only a heavy executes a critical).
enum class SwingKind : u8 { Light, Heavy };

// Per-phase durations, straight from WeaponForm (§5 moddable:
// swingWindup / swingActive / swingRecovery / heavyChargeSeconds /
// swingChain), read by swingTimingOf.
struct SwingTiming {
    f32 windup { 0.25f };
    f32 active { 0.20f };
    f32 recovery { 0.35f };
    f32 charge { 0.8f }; // Charging time to a full (heavy) charge
    // Into the Recovery, from when a new attack may cut in: the blow's
    // follow-through is never lost.
    f32 chain { 0.1f };
};
SwingTiming swingTimingOf(const data::WeaponForm& weapon);

// Runtime-only component (registered in registerGameplayComponents, like
// AbilitySystem): transient per-swing state — a save mid-swing just drops
// the swing, nothing to persist.
struct MeleeSwing {
    SwingPhase phase { SwingPhase::Idle };
    f32 t { 0.0f };     // seconds into the current phase
    u32 combo { 0 };    // place in the chain: 0 = started from rest
    vector<u64> struck; // entities already hit THIS swing (once per swing)
    // Perfect parry: how long the guard has been up (-1 = down).
    // A block landing while this is inside the perfect window parries.
    f32 guardSeconds { -1.0f };
    // Seconds since the last blow this guard caught, -1 = none lately: what
    // the arm behind it shows (noteGuardHit, tickGuard).
    f32 guardHit { -1.0f };
    // The attack is still held (the caller writes it every frame): read
    // when the windup ends — held = Charging instead of Active.
    bool holdCharge { false };
    SwingKind kind { SwingKind::Light };
    f32 charge { 0.0f }; // charge fraction at release (0..1), kept to Idle
    // The blow met something: seconds the swing (and whoever took it) hangs
    // before going on.
    f32 hitStop { 0.0f };
    // Where the blade was at the last hit test of this Active window (see
    // advanceBlade); none yet when `bladeKnown` is false.
    bool bladeKnown { false };
    Vec3 bladeGrip { 0.0f };
    Vec3 bladeTip { 0.0f };
};

// Per-frame guard clock (call from the same place that decides
// `blocking`): counts up while the guard is raised, -1 when down.
void tickGuard(MeleeSwing& swing, bool blocking, f32 dt);
// A blow landed on the raised guard, parried or merely blocked.
void noteGuardHit(MeleeSwing& swing);

// Hangs a swing on its target; the longest of several hits counts.
void stopOnHit(MeleeSwing& swing, f32 seconds);
// What is left of `dt` once the hang has taken its share. updateSwing calls
// it; whatever else moves with the swing (an NPC's animation) must be given
// the same remainder.
f32 passHitStop(MeleeSwing& swing, f32 dt);

// THE phase transition (enum + flat switches: every change goes
// through one function). Resets the phase clock; entering Windup clears
// the struck set.
void setSwingPhase(MeleeSwing& swing, SwingPhase phase);

// Starts a swing if Idle (call after the ability activated). False = a
// swing is already in flight.
bool startSwing(MeleeSwing& swing);

// A new attack may cut in now: the Recovery is open.
bool chainOpen(const MeleeSwing& swing, const SwingTiming& timing);
// Cuts the Recovery short with the next swing of the chain. False = nothing
// open to cut into.
bool chainSwing(MeleeSwing& swing, const SwingTiming& timing);

// Data-timed phase advance. The anim-event override below can shortcut
// the windows when a clip carries authored events. Charging never ends
// by itself: the caller releases it.
void updateSwing(MeleeSwing& swing, f32 dt, const SwingTiming& timing);

// 0 -> 1 across the Charging phase (1 = full: a release lands a heavy);
// 0 outside Charging.
f32 chargeFraction(const MeleeSwing& swing, const SwingTiming& timing);

// Charging -> Active. `heavy` = the caller's verdict (a full charge whose
// heavy-attack cost was paid); false lands the swing as a light one.
// No-op outside Charging.
void releaseCharge(MeleeSwing& swing, const SwingTiming& timing, bool heavy);

// AnimEvents authored on an attack clip drive the damage window instead
// of the data timings: "HitOpen" ends the windup (Active, or Charging
// while held), "HitClose" closes Active. Anything else is ignored.
void onSwingAnimEvent(MeleeSwing& swing, std::string_view name);

// 0 -> 1 across the Active window: the sweep parameter.
f32 swingSweepT(const MeleeSwing& swing, const SwingTiming& timing);

// True exactly once per target per swing: records the strike.
bool registerStrike(MeleeSwing& swing, u64 targetId);

// The SIMULATED weapon socket (no attack clip — the player's first-person
// viewmodel): hand transform in actor-local space (X right, Y up,
// -Z forward, origin at the eye/chest anchor). The blade is the socket's
// +Y — the sword mesh grows along +Y from its grip (WeaponMeshes). Idle =
// guard pose bottom-right; windup arms to the right; active sweeps
// right -> left; recovery eases back to guard. Callers place it with
// `actorBasis * swingSocketLocal(...)`. Pose constants are [cpp-tuning:
// dev visual pass].
Mat4 swingSocketLocal(const MeleeSwing& swing, const SwingTiming& timing);

// Analytic blade-vs-actor test. CharacterVirtual bodies live OUTSIDE the
// Jolt broadphase — physics casts can never hit actors — so the blade
// segment (grip -> grip + bladeDir * bladeLength * hitTolerance) is
// tested directly against the actor capsule's axis segment: closest
// segment-segment distance < capsule radius.
bool segmentHitsCapsule(const Vec3& a0, const Vec3& a1, const Vec3& capA,
                        const Vec3& capB, f32 radius);

// THE humanoid hit capsule (feet-anchored), shared by every strike test —
// player melee, NPC melee, both arrow paths. A crouched target is half
// height (the sneak rule). [cpp-tuning] radius 0.4, height 1.8 / 0.9.
struct CapsuleSegment {
    Vec3 a {};
    Vec3 b {};
    f32 radius { 0.0f };
};
CapsuleSegment humanoidCapsule(const Vec3& feet, bool crouched = false);

// The two above composed: does the blade/arrow segment touch the actor?
bool segmentHitsActor(const Vec3& a0, const Vec3& a1, const Vec3& feet,
                      bool crouched = false);

// What the blade crossed since the last hit test. A frame may cover a third
// of a strike: testing only where the blade stands lets it jump over a
// target.
struct BladeSweep {
    Vec3 fromGrip {};
    Vec3 fromTip {};
    Vec3 grip {};
    Vec3 tip {};
};
// Records where the blade stands (world space) and returns the stretch
// since the previous call of the same Active window — no stretch on the
// first. Call it once per frame of the window, whoever is in reach.
BladeSweep advanceBlade(MeleeSwing& swing, const Vec3& grip, const Vec3& tip);
// segmentHitsActor over the whole stretch, the blade turning about its
// grip between the two ends.
bool sweepHitsActor(const BladeSweep& sweep, const Vec3& feet,
                    bool crouched = false);

// The head: a sphere at the top of the humanoid capsule (an arrow
// headshot, docs/STATS.md §4). [cpp-tuning] radius 0.15.
bool segmentHitsHead(const Vec3& a0, const Vec3& a1, const Vec3& feet,
                     bool crouched = false);

// Directional blocking. If the attacker stands inside the
// defender's front cone (horizontal, blockAngleDegrees full width), the
// event's damage channels shrink by blockFactor and the blocked amount
// is rerouted to POSTURE (× blockPostureFactor) — running the guard down
// until the stagger breaks it (docs/STATS.md posture). Call it before
// applyDamage on a defender carrying State.Blocking; both camps go
// through this one helper.
//
// PERFECT PARRY: a guard raised within
// `perfectWindow` seconds of the hit (guardSeconds fresh) catches it
// CLEAN — every channel zeroed, nothing on the defender's posture — and
// the caller punishes the ATTACKER's poise (perfectParryPosture through
// applyDamage). Pass guardSeconds < 0 or window <= 0 to disable.
//
// EMPTY-GUARD PUNISH (STATS.md §4): a hit caught while the defender has
// NO energy can never perfect-parry, and `emptyGuardPosture` (the
// caller precomputes maxPosture x criticalSensitivity%) lands on the
// defender's posture ON TOP of the normal blocked routing — the stagger
// that usually follows is the broken guard.
struct BlockResult {
    bool caught { false };    // the guard cone caught the hit
    bool perfect { false };   // ...within the perfect-parry window
    bool exhausted { false }; // ...held with no energy: guard punished
};
// The geometry and the guard's numbers for one blocked hit; the defaults
// disable the perfect parry and the empty-guard punish.
struct BlockParams {
    Vec3 defenderFacing {};
    Vec3 defenderPos {};
    Vec3 attackerPos {};
    f32 angleDegrees { 0.0f };       // full width of the guard cone
    f32 factor { 0.0f };             // share of each channel the guard stops
    f32 postureFactor { 0.0f };      // blocked amount -> posture
    f32 guardSeconds { -1.0f };      // age of the raised guard; < 0 = none
    f32 perfectWindow { 0.0f };      // <= 0 disables the perfect parry
    f32 defenderEnergy { 1.0e6f };   // <= 0: an empty guard
    f32 emptyGuardPosture { 0.0f };  // the punish an empty guard takes
};
BlockResult applyBlock(DamageEvent& event, const BlockParams& params);

// The raised-guard pose for the simulated socket (the sword
// held OBLIQUE across the front — bottom-right toward top-left). The
// viewmodel shows it whenever State.Blocking is up. [cpp-tuning]
Mat4 guardSocketLocal();

} // namespace gameplay
