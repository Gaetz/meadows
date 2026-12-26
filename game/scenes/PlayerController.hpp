#pragma once

#include <functional>
#include <optional>

#include "engine/core/Defines.hpp"
#include "engine/ecs/World.hpp" // ecs::Entity
#include "game/InputActions.hpp" // game::ActionMap
#include "game/Settings.hpp"     // game::Settings
#include "gameplay/combat/WeaponCarry.hpp"
#include "gameplay/actors/Climbing.hpp"
#include "gameplay/actors/Swimming.hpp" // gameplay::MoveMode (D2b)
#include "gameplay/combat/PlayerAction.hpp" // gameplay::PlayerAction

namespace platform {
class Input;
}
namespace render {
class FlyCamera;
}
namespace data {
class FormDatabase;
class TextTable;
struct WeaponForm;
}
namespace phys {
class PhysicsWorld;
class CharacterBody;
}
namespace gameplay {
class GameplayTagRegistry;
class DerivedStatRegistry;
class EventBus;
class CueRegistry;
struct GameTuning;
struct EffectForm;
struct AbilityForm;
}

namespace core {
class Rng;
}

namespace game {

struct Npc;
class InteractionController;
class ProjectileDirector;

// The scene systems the first-person player touches, bundled so the whole
// Play-mode controller (movement / jump / sprint cost / melee + crime) is
// decoupled from LandscapeScene. The scene rebuilds it each
// call from its own members — references, a few scalars, one closure.
// Mirrors the other *Context contracts.
struct PlayerContext {
    data::FormDatabase& forms;
    render::FlyCamera& flyCamera; // mouselook writes yaw/pitch; eye follows
    platform::Input& input;
    phys::PhysicsWorld* physics; // crime witness line-of-sight
    ecs::Entity playerEntity;
    const gameplay::GameplayTagRegistry& gameTags;
    const gameplay::DerivedStatRegistry& derivedStats;
    const gameplay::GameTuning& gameTuning;
    const data::TextTable& texts; // Player-facing strings by key
    const gameplay::EffectForm* sprintCostEffect; // §2.9: energy only moves here
    const data::WeaponForm* fallbackWeapon;       // pre-equipment default
    const data::WeaponForm* fistsWeapon;          // bare hands (empty slot)
    // The melee attack ability (energy cost + cooldown effects, §6)
    // gates every swing; the swing itself is the MeleeSwing component.
    const gameplay::AbilityForm* attackAbility;
    // Dodge (the 2D arena ability in 3D): cost/cooldown/i-frames are its
    // effects; the controller only drives the burst.
    const gameplay::AbilityForm* dodgeAbility;
    vector<uptr<Npc>>& npcs;          // melee targets + crime witnesses
    InteractionController& interaction; // fading gate + the crime toast
    bool overencumbered; // no sprint, no jump (computed at the
                         //   equipMods site — it also feeds the tick)
    std::function<void()> syncWantedTag; // Crime.Wanted mirror stays with the
                                         //   scene's quest/crime wiring
    // The player has no walk clip — footsteps fire as
    // "AnimEvent"/Footstep on the bus every strideLength meters walked.
    gameplay::EventBus* eventBus { nullptr };
    // Feedback cues (hit/block/parry) — the FxDirector's registry.
    gameplay::CueRegistry* cues { nullptr };
    // Injury rolls on landed hits (§8 seeded — the scene's combat RNG).
    core::Rng& combatRng;
    // The water surface (if any) over a world position — sea
    // level + placed WaterVolumes; the scene owns the geometry, the
    // controller only asks (the TriggerSystem callback pattern).
    std::function<std::optional<f32>(const Vec3&)> waterSurfaceAt;
    // Energy drain while swimming (§2.9: only effects move energy).
    const gameplay::EffectForm* swimCostEffect { nullptr };
    // Sneak: the drain while MOVING sneaked (SneakCost, ~3 energy/s).
    const gameplay::EffectForm* sneakCostEffect { nullptr };
    // Where fired arrows go (a ranged weapon = projectileSpeed > 0).
    ProjectileDirector* projectiles { nullptr };
    // The drain while the bow is DRAWN (3 energy/s, data).
    const gameplay::EffectForm* bowDrawCostEffect { nullptr };
    // The action layer + machine preferences — the controller reads
    // INTENTIONS (attack/block/dodge...), never raw keys; the settings
    // drive look sensitivity / invert / stick feel. Both owned by the
    // scene, always set (null only in never-built test contexts).
    const ActionMap* actions { nullptr };
    const Settings* settings { nullptr };
    // XZ current at a spot (rivers push, lakes/sea are still) — the
    // swim drift. Absent = no current (interiors, tests).
    std::function<Vec2(const Vec3&)> waterFlowAt;
    // Q: the spirit ability aimed at the ground (chantier ESPRITS). The
    // scene owns the aim, the pre-checks and the ability; the controller
    // only forwards the press. Absent = no spirit (tests).
    std::function<void()> castSpirit;
    // The charged heavy's extra cost, paid on releasing a FULL charge
    // (refused = the swing lands light). Null = no heavy swing.
    const gameplay::AbilityForm* heavyAttackAbility { nullptr };
    // The blade in the player's animated hand, in world space (grip at
    // the origin, blade along +y): what the melee hit test follows when
    // the body is drawn (PlayerBody). Absent or empty = the simulated
    // socket of gameplay::swingSocketLocal.
    std::function<std::optional<Mat4>()> weaponSocket {};
};

// The first-person Play-mode controller extracted from LandscapeScene
//: owns the kinematic capsule and the movement state
// (smoothed velocity, swing weapon, sprint-cost accumulator), runs
// mouselook / camera-relative movement / jump / sprint cost (through the
// SprintCost GameplayEffect, §2.9) and the LMB melee swing —
// the ability-gated MeleeSwing whose blade must TOUCH (segment vs
// capsule) — with the crime-witnessing pass. MODE transitions stay in the scene (enter/exit/
// restoreMode are SceneMode plumbing); they and travel/tp drive the body
// through spawnBody/destroyBody.
class PlayerController {
public:
    // (Re)spawns the capsule with the standard adventurer dimensions at
    // `position` (boot spot, travel marker, tp target) and zeroes the
    // smoothed velocity. Replaces any previous body.
    void spawnBody(phys::PhysicsWorld& physics, const Vec3& position);
    void destroyBody(); // exitPlayMode / onExit

    // The capsule, or null outside Play — the scene's focus/context sites
    // read it exactly like the former `player` member.
    phys::CharacterBody* body() { return body_.get(); }
    const phys::CharacterBody* body() const { return body_.get(); }

    // Dev-panel readout (m/s, smoothed horizontal).
    const Vec3& smoothedVelocity() const { return velocity; }
    // Movement held by a script (console `fp move`), on top of the keys.
    void driveByScript(const Vec2& axis, bool sprint) {
        scriptAxis_ = axis;
        scriptSprint_ = sprint;
    }
    void jumpByScript() { scriptJump_ = true; }
    void sneakByScript() { scriptSneak_ = true; }
    // Holds the attack back to a full charge, then lets it go.
    void heavyByScript(const PlayerContext& ctx);
    // The weapon taken out or put away, as its key does (console `fp carry`).
    void carryByScript() { scriptCarry_ = true; }
    // The guard held up, until told otherwise.
    void guardByScript(bool up) { scriptGuard_ = up; }
    void turnByScript(f32 radiansPerSecond) { scriptTurn_ = radiansPerSecond; }

    // Per frame in Play (the scene gates on mode + body): melee on LMB,
    // mouselook, movement, jump, sprint cost, camera + entity-transform
    // sync. Frozen while the interaction fade runs.
    void update(f32 dt, const PlayerContext& ctx);

    // The weapon the in-flight swing was activated with (null when
    // Idle) — the scene's viewmodel takes its timings and model from it.
    const data::WeaponForm* swingWeapon() const { return swingWeapon_; }

    // R takes the weapon out or puts it away, in the time it takes
    // (gameplay::WeaponCarry); away = no viewmodel, no guard, and the first
    // LMB takes it out instead of swinging.
    bool weaponDrawn() const { return carry_.out(); }
    const gameplay::WeaponCarry& carry() const { return carry_; }
    // An attack as the attack key starts it (console `fp attack`: a swing
    // by script, to look at it).
    void attackNow(const PlayerContext& ctx) { pressAttack(ctx); }

    // Ctrl toggles sneak: softer, quieter steps and halved detection —
    // at the price of a slow energy drain while moving.
    bool sneaking() const { return sneaking_; }
    // For the body he sees: in a jump of his own (not a fall), bent low
    // (sneaking, or on his knees), and how high over his feet the eye of
    // that stance is — flat on the ground, the camera is far below it.
    bool jumping() const { return jumping_; }
    bool bentLow() const { return sneaking_ || kneelBlend_ > 0.5f; }
    f32 stanceEyeHeight() const { return stanceEyeHeight_; }
    // How far the tilt of his head has carried the eye: ahead, and up (m).
    Vec2 headShift() const { return headShift_; }

    // The bow draw — 0..1 while LMB is held on a ranged weapon,
    // -1 when not drawing (the HUD gauge and the viewmodel arrow read
    // this).
    f32 bowCharge() const { return bowCharge_; }
    // Seconds since the last arrow left while the next is being set, -1 =
    // the string is ready; and whether there is one to set.
    f32 sinceLoose() const { return sinceLoose_; }
    bool hasArrow() const { return hasArrow_; }

    // Out of energy (State.Exhausted): no attack, dodge nor sprint until some
    // of it is back; and an attack was just asked for all the same.
    bool exhausted() const { return exhausted_; }
    bool attackRefused() const { return refusedSeconds_ > 0.0f; }

    // The HUD gauge: the bow draw, else the heavy swing's charge (0..1
    // while the blade is held back), -1 when neither charges.
    f32 chargeGauge() const;

private:
    // What the stance half hands the locomotion half — the frame's
    // ONE action (gameplay::decidePlayerAction owns every exclusion)
    // plus the facts both halves read.
    struct StanceFrame {
        gameplay::PlayerAction action { gameplay::PlayerAction::Idle };
        gameplay::BodyControl control { gameplay::BodyControl::Free };
        bool rangedWeapon { false }; // equipped weapon fires projectiles
    };
    // The stance half of the frame — R draw/sheathe (the ONLY
    // carry_ writer but the body's own needs), Ctrl sneak, the action
    // decision, the guard
    // clock + State.Blocking sync, and the bow-vs-melee input dispatch.
    StanceFrame updateStance(f32 dt, const PlayerContext& ctx);
    // The locomotion half — mouselook, wish/speeds, the swim
    // early-out, dodge tap + burst, jump, strides, drains, and the
    // camera/entity-transform sync tail.
    void updateLocomotion(f32 dt, const PlayerContext& ctx,
                          const StanceFrame& frame);
    // Drops the guard and the bow draw, and what else `control` takes
    // from the hands (the weapon away, the crouch, the finishing target).
    void releaseHands(const PlayerContext& ctx, gameplay::BodyControl control);
    // An attack press on a melee weapon: starts a swing, chains one onto an
    // open recovery, or waits a moment for either (attackBufferSeconds).
    void pressAttack(const PlayerContext& ctx);
    // The attack that waits, each frame.
    void updateAttackBuffer(f32 dt, const PlayerContext& ctx);
    // False = the swing in flight allows none, or the ability refused.
    bool tryAttack(const PlayerContext& ctx);
    // The equipped weapon (inventory), or the context fallback.
    const data::WeaponForm* equippedWeapon(const PlayerContext& ctx) const;
    // The charged shot — LMB held draws (gauge + drain), release
    // fires at a force proportional to the draw; exhaustion or a
    // stagger lets go early. `inhibited` = guarding or reeling.
    void updateBowDraw(f32 dt, const PlayerContext& ctx,
                       const data::WeaponForm& weapon, bool inhibited);
    // D2b: decides the mode, swims when swimming (3D wish toward the
    // look, surface clamp, energy drain, drowning once exhausted).
    // True = the frame's movement was consumed (no jump/dodge/sprint).
    bool updateSwimming(f32 dt, const PlayerContext& ctx, f32 jog,
                        f32 accelRate);
    // The ladder branch: climbStep owns where the climber is and when the
    // climb ends, this places the body. True = the frame's movement was
    // consumed.
    bool updateClimbing(f32 dt, const PlayerContext& ctx);
    void endClimb();
    // Advances the MeleeSwing machine and, through the Active window,
    // sweeps the blade segment against the NPC capsules (one code path
    // with the NPCs: gameplay/combat/MeleeSwing).
    void updateSwing(f32 dt, const PlayerContext& ctx);
    // The weapon hit: weapon damage through resolveMeleeStrike.
    // Fires once per target per swing.
    void applyHit(const PlayerContext& ctx, Npc& target,
                  const data::WeaponForm& weapon);
public:
    // [F] on an unconscious body: the finishing blow. A heavy swing
    // charges while [F] stays held and strikes at full charge (released
    // early, it is called off); its Active window lands on the body
    // whatever the blade's path (a hit on an unconscious actor kills,
    // docs/STATS.md §4). Bare hands finish no one.
    void beginFinish(const PlayerContext& ctx, Npc& target);
    // The finishing blow's charge, 0..1 (the crosshair ring); -1 = none.
    f32 finishCharge() const;
    // [E] on a ladder: the body leaves the ground for it. Forward and back
    // climb; the top steps off onto the upper floor, the foot back onto
    // the lower one, Jump lets go. A blow that shakes the body lets go too.
    void beginClimb(const gameplay::LadderClimb& ladder);
    bool climbing() const { return climb_.has_value(); }

private:
    // The finishing hit itself: the equipped weapon's blow, the crime pass
    // included; a harmless blow kills all the same.
    void finishBody(const PlayerContext& ctx, Npc& target);
    // Crime v1: hitting a peaceful NPC in front of a witness raises
    // the bounty.
    void witnessCrime(const PlayerContext& ctx, const Npc& target,
                      const Vec3& playerEye);

    uptr<phys::CharacterBody> body_;
    Vec2 scriptAxis_ { 0.0f };
    bool scriptSprint_ { false };
    bool scriptJump_ { false };  // consumed
    bool scriptSneak_ { false }; // consumed
    f32 scriptTurn_ { 0.0f };
    bool scriptHold_ { false };
    bool scriptCarry_ { false }; // consumed
    bool scriptGuard_ { false };
    Vec3 velocity { 0.0f };  // smoothed horizontal velocity (m/s)
    f32 jumpSpeed { 5.0f };  // fallback only — the jumpPower stat drives it
    const data::WeaponForm* swingWeapon_ { nullptr };
    f32 attackBuffer_ { 0.0f }; // seconds a kept press has left
    // The attack button is still down from the press that started this swing:
    // what charges it. A later press does not.
    bool chargeHeld_ { false };
    i32 strikeTail_ { 0 }; // hit tests left after the window closed
    f32 meleeCharge_ { -1.0f }; // the heavy charge gauge (-1 = not charging)
    f32 sprintCostAccumulator { 0.0f };
    f32 strideAccumulator { 0.0f }; // grounded meters since last step
    // Dodge: tap-vs-hold on the sprint key, then the burst window.
    f32 shiftHeldSeconds { 0.0f };
    f32 dodgeTimer { 0.0f };
    Vec3 dodgeDir { 0.0f };
    gameplay::WeaponCarry carry_; // starts in hand (adventurer)
    core::Guid carried_;          // the weapon it is about
    // An attack asked for while the hands were at something else (a weapon on
    // its way out, an arrow on its way to the string): it starts when they
    // are done.
    bool attackWaits_ { false };
    // On a ladder: which one, and how far up it.
    std::optional<gameplay::LadderClimb> climb_;
    f32 climbAt_ { 0.0f };
    // Swimming (decideMoveMode owns the transitions).
    gameplay::MoveMode moveMode_ { gameplay::MoveMode::Ground };
    f32 swimCostAccumulator { 0.0f };
    f32 drownAccumulator { 0.0f };
    // Fall damage: highest airborne Y since leaving the ground; the
    // air->ground edge pays fallDamage(peak - landing) through applyDamage
    // (water landings never hurt — the swim path resets the tracker).
    bool wasGrounded_ { true };
    f32 fallPeakY_ { 0.0f };
    // Sneak toggle (Ctrl) + its moving-only drain accumulator.
    bool sneaking_ { false };
    f32 crouchBlend_ { 0.0f }; // 0 standing -> 1 crouched: the eye's way down
    bool jumping_ { false };
    f32 stanceEyeHeight_ { 1.7f };
    Vec2 headShift_ { 0.0f };
    // The eye's dip on landing: a spring, m and m/s.
    f32 landingDip_ { 0.0f };
    f32 landingDipSpeed_ { 0.0f };
    f32 sneakCostAccumulator { 0.0f };
    // 0 standing -> 1 lying: the eye drops on a posture break and rises
    // over getUpSeconds.
    f32 prostrateBlend_ { 0.0f };
    // 0 standing -> 1 on the knees (stabilizing a body).
    f32 kneelBlend_ { 0.0f };
    // The unconscious body the swing in flight is meant to finish, and
    // that swing's progress to the blow (windup + charge, 0..1).
    ecs::Entity finishTarget_ {};
    f32 finishCharge_ { -1.0f };
    // The bow draw (charge -1 = idle) + its drain accumulator.
    f32 bowCharge_ { -1.0f };
    f32 bowDrawAccumulator { 0.0f };
    f32 sinceLoose_ { -1.0f };
    bool exhausted_ { false };
    f32 refusedSeconds_ { 0.0f }; // left to show it
    bool hasArrow_ { true };
};

} // namespace game
