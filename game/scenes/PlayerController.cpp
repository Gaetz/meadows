#include "game/scenes/PlayerController.hpp"

#include <cmath>
#include <utility>

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>

#include "data/forms/CoreForms.hpp" // data::WeaponForm
#include "data/forms/FormDatabase.hpp"
#include "data/forms/LocForms.hpp"
#include "engine/core/Log.hpp"
#include "engine/physics/Physics.hpp"
#include "engine/platform/Input.hpp"
#include "engine/render/FlyCamera.hpp"
#include "game/scenes/InteractionController.hpp"
#include "game/scenes/LineOfSight.hpp" // hasLineOfSight
#include "game/scenes/NpcDirector.hpp" // Npc
#include "game/scenes/ProjectileDirector.hpp" // the bow
#include "gameplay/ability/AbilitySystem.hpp"
#include "gameplay/ability/GameplayAbility.hpp" // tryActivate
#include "gameplay/ability/GameplayEffects.hpp"
#include "gameplay/ability/Tags.hpp" // CriticalWeakness
#include "gameplay/actors/ActorKit.hpp"         // lifeStateOf
#include "gameplay/combat/MeleeStrike.hpp"      // the ONE strike resolution
#include "gameplay/combat/MeleeSwing.hpp"       // the blade-touch swing
#include "gameplay/cue/GameplayCues.hpp"        // Cue.Hit/Block/Parry
#include "world/ai/Perception.hpp"              // sneak attack: unaware gate
#include "gameplay/event/EventBus.hpp"
#include "gameplay/actors/ActorState.hpp" // gameplay::Bounty
#include "gameplay/stats/CoreAttributes.hpp"
#include "gameplay/stats/Damage.hpp"
#include "gameplay/stats/EquipmentStats.hpp"
#include "gameplay/stats/StatusBuildup.hpp"
#include "world/scene/Components.hpp"

namespace game {

namespace {

// The stat-space -> world mapping and the movement feel now live in
// PlayerFeelTuningForm (§5 moddable) — docs/STATS.md §3. Default
// sheet (~102): jog ~5.1 m/s, sprint x1.6 ~8.2 m/s, settles in ~0.1 s.
// (The unencumbered adventurer is deliberately brisk; encumbrance
// will pull it back down when the utility pass lands.)

// How long the HUD shows that an attack was refused, seconds. [cpp-tuning]
constexpr f32 kRefusalShown = 0.45f;

// Skills-by-use: the player's activations opt into the usage-event channel
// (OnAbilityUsed -> skill XP + open quest vocabulary).
gameplay::AbilityContext playerAbilityContext(const PlayerContext& ctx) {
    gameplay::AbilityContext ability { ctx.forms, ctx.gameTags };
    ability.events = ctx.eventBus;
    ability.caster = ctx.playerEntity;
    return ability;
}

} // namespace

void PlayerController::spawnBody(phys::PhysicsWorld& physics,
                                 const Vec3& position) {
    // [cpp-tuning] capsule radius/height (collision shape, not feel).
    body_ = std::make_unique<phys::CharacterBody>(physics, 0.3f, 1.8f,
                                                  position);
    velocity = Vec3 { 0.0f };
    dodgeTimer = 0.0f;
    shiftHeldSeconds = 0.0f;
    moveMode_ = gameplay::MoveMode::Ground; // a fresh body spawns dry
}

void PlayerController::destroyBody() {
    body_.reset();
}

// LMB starts an ability-gated
// MeleeSwing — energy cost and cooldown are the AbilityForm's effects
// (§6), the swing phases are the weapon's data timings, and damage lands
// in updateSwing only where the VISIBLE blade passes (the
// blade must touch).
const data::WeaponForm* PlayerController::equippedWeapon(
    const PlayerContext& ctx) const {
    // The EQUIPPED weapon still in the bag (the inventory screen swaps
    // it); the context fallback covers a bagless bootstrap; null = bare
    // hands.
    return wieldedWeapon(ctx.forms, ctx.playerEntity, ctx.fallbackWeapon);
}

void PlayerController::pressAttack(const PlayerContext& ctx) {
    attackBuffer_ = tryAttack(ctx) ? 0.0f
                                   : ctx.gameTuning.combat.attackBufferSeconds;
    if (attackBuffer_ > 0.0f && exhausted_) {
        refusedSeconds_ = kRefusalShown;
    }
}

void PlayerController::updateAttackBuffer(f32 dt, const PlayerContext& ctx) {
    if (attackBuffer_ <= 0.0f) {
        return;
    }
    attackBuffer_ = tryAttack(ctx) ? 0.0f : attackBuffer_ - dt;
}

bool PlayerController::tryAttack(const PlayerContext& ctx) {
    if (!ctx.playerEntity.is_alive() || !body_) {
        return false;
    }
    // The first press on a holstered weapon DRAWS instead — that
    // path lives in updateStance; the dispatch never sends here a press on a
    // weapon that is not in hand.
    // Bare hands strike with the Fists.
    const data::WeaponForm* weapon = equippedWeapon(ctx);
    if (!weapon) {
        weapon = ctx.fistsWeapon;
    }
    if (!weapon) {
        return false;
    }
    auto& swing = ctx.playerEntity.get_mut<gameplay::MeleeSwing>();
    // Committed until the recovery opens, and until the blow's last stretch
    // has been tested. A blow that finishes a body off chains into nothing.
    const gameplay::SwingTiming timing = gameplay::swingTimingOf(*weapon);
    const bool chains = weapon == swingWeapon_ && strikeTail_ == 0 &&
                        gameplay::chainOpen(swing, timing);
    if (swing.phase != gameplay::SwingPhase::Idle && !chains) {
        return false;
    }
    if (ctx.attackAbility) {
        auto& set = ctx.playerEntity.get_mut<gameplay::AttributeSet>();
        auto& system = ctx.playerEntity.get_mut<gameplay::AbilitySystem>();
        if (!gameplay::tryActivate(
                *ctx.attackAbility, set, system, set, system,
                ctx.playerEntity.try_get_mut<gameplay::StatusBuildup>(),
                playerAbilityContext(ctx))) {
            return false; // on cooldown or exhausted
        }
    }
    swingWeapon_ = weapon;
    strikeTail_ = 0;
    chargeHeld_ = true;
    return chains ? gameplay::chainSwing(swing, timing)
                  : gameplay::startSwing(swing);
}

void PlayerController::heavyByScript(const PlayerContext& ctx) {
    const data::WeaponForm* weapon = equippedWeapon(ctx);
    scriptHold_ = true;
    if (weapon && weapon->projectileSpeed > 0.0f) {
        attackWaits_ = true;
    } else {
        attackNow(ctx);
    }
}

void PlayerController::updateBowDraw(f32 dt, const PlayerContext& ctx,
                                     const data::WeaponForm& weapon,
                                     bool inhibited) {
    const gameplay::GameTuning& tuning = ctx.gameTuning;
    const auto release = [&](bool fire) {
        const f32 charge = bowCharge_;
        bowCharge_ = -1.0f;
        bowDrawAccumulator = 0.0f;
        scriptHold_ = false;
        if (!fire || charge < 0.0f || !ctx.playerEntity.is_alive() ||
            !ctx.projectiles) {
            return;
        }
        // Ability gates at RELEASE (cost + cooldown, §6).
        if (ctx.attackAbility) {
            auto& set = ctx.playerEntity.get_mut<gameplay::AttributeSet>();
            auto& system =
                ctx.playerEntity.get_mut<gameplay::AbilitySystem>();
            if (!gameplay::tryActivate(
                    *ctx.attackAbility, set, system, set, system,
                    ctx.playerEntity.try_get_mut<gameplay::StatusBuildup>(),
                    playerAbilityContext(ctx))) {
                return;
            }
        }
        // The force is the DRAW: a tap looses a weak lob, a full draw
        // flies at the weapon's speed.
        const f32 factor =
            glm::mix(tuning.combat.bowMinChargeFactor, 1.0f,
                     glm::clamp(charge, 0.0f, 1.0f));
        const render::Camera3D& cam = ctx.flyCamera.camera;
        gameplay::Projectile arrow;
        arrow.position = cam.position + cam.forward() * 0.6f;
        arrow.velocity = cam.forward() * weapon.projectileSpeed * factor;
        arrow.shooter = ctx.playerEntity.id();
        arrow.payload = gameplay::weaponDamageEvent(
            weapon, ctx.playerEntity.get<gameplay::AbilitySystem>());
        arrow.ammoItem = weapon.ammo; // recoverable once planted
        ctx.projectiles->spawn(arrow);
        sinceLoose_ = 0.0f;
        if (weapon.ammo.isValid() &&
            ctx.playerEntity.has<gameplay::Inventory>()) {
            gameplay::removeItem(
                ctx.playerEntity.get_mut<gameplay::Inventory>(),
                weapon.ammo, 1);
        }
    };

    if (bowCharge_ < 0.0f) {
        // Not drawing: LMB starts the draw (never inhibited, sheathed,
        // mid-swing, or with a dry quiver — refused before any cost). Held
        // since the last shot, or since the bow came out, it starts as soon
        // as an arrow is on the string.
        if (ctx.actions->pressed(ctx.input, InputAction::Attack)) {
            attackWaits_ = true;
        } else if (!scriptHold_ &&
                   !ctx.actions->down(ctx.input, InputAction::Attack)) {
            attackWaits_ = false;
        }
        if (inhibited || !attackWaits_ || !carry_.ready() ||
            sinceLoose_ >= 0.0f || !ctx.playerEntity.is_alive() ||
            ctx.playerEntity.get<gameplay::MeleeSwing>().phase !=
                gameplay::SwingPhase::Idle) {
            return;
        }
        if (weapon.ammo.isValid() &&
            ctx.playerEntity.has<gameplay::Inventory>() &&
            gameplay::itemCount(
                ctx.playerEntity.get<gameplay::Inventory>(),
                weapon.ammo) <= 0) {
            LOG_INFO("out of arrows");
            attackWaits_ = false;
            return;
        }
        attackWaits_ = false;
        bowCharge_ = 0.0f;
        return;
    }
    // Drawing. A stagger breaks the draw — the arrow stays nocked.
    if (inhibited) {
        release(false);
        return;
    }
    bowCharge_ = glm::min(
        1.0f, bowCharge_ + dt / glm::max(tuning.combat.bowDrawSeconds, 0.05f));
    // Holding the draw is effortful: the BowDrawCost effect ticks the
    // usual half-second accumulator (§2.9 — only effects move energy).
    if (ctx.bowDrawCostEffect && ctx.playerEntity.is_alive()) {
        gameplay::tickPeriodicEffect(
            bowDrawAccumulator, dt, 0.5f,
            ctx.playerEntity.get_mut<gameplay::AttributeSet>(),
            ctx.playerEntity.get_mut<gameplay::AbilitySystem>(),
            *ctx.bowDrawCostEffect, ctx.gameTags);
    }
    // Exhausted arms give in — the arrow flies at the current draw.
    bool exhausted = false;
    if (ctx.playerEntity.is_alive()) {
        if (const auto tag = ctx.gameTags.find(gameplay::tags::Exhausted)) {
            exhausted = ctx.playerEntity.get<gameplay::AbilitySystem>()
                            .tags.has(*tag);
        }
    }
    const bool held = scriptHold_
                          ? bowCharge_ < 1.0f
                          : ctx.actions->down(ctx.input, InputAction::Attack);
    if (!held || exhausted) {
        release(true);
    }
}

// The swing machine + the blade-touch hit test. The blade segment
// (grip -> +Y x bladeLength x hitTolerance — the sword mesh grows along
// +Y) rides the simulated camera socket through the Active sweep and is
// tested ANALYTICALLY against the NPC capsules: CharacterVirtual bodies
// are outside the Jolt broadphase, no physics cast can do this.
f32 PlayerController::chargeGauge() const {
    return bowCharge_ >= 0.0f ? bowCharge_ : meleeCharge_;
}

f32 PlayerController::finishCharge() const {
    return finishTarget_.id() != 0 ? finishCharge_ : -1.0f;
}

void PlayerController::beginFinish(const PlayerContext& ctx, Npc& target) {
    if (!ctx.playerEntity.is_alive() || !body_ || !target.entity.is_alive() ||
        target.dead) {
        return;
    }
    const data::WeaponForm* weapon = equippedWeapon(ctx);
    if (!weapon) {
        return; // bare hands finish no one
    }
    auto& swing = ctx.playerEntity.get_mut<gameplay::MeleeSwing>();
    if (swing.phase != gameplay::SwingPhase::Idle || bowCharge_ >= 0.0f) {
        return; // hands already busy
    }
    // A deliberate blow on a helpless body: no attack cost, the weapon
    // comes out by itself.
    carry_ = {};
    swingWeapon_ = weapon;
    finishTarget_ = target.entity;
    finishCharge_ = 0.0f;
    strikeTail_ = 0;
    gameplay::startSwing(swing);
}

void PlayerController::updateSwing(f32 dt, const PlayerContext& ctx) {
    meleeCharge_ = -1.0f;
    if (!ctx.playerEntity.is_alive()) {
        return;
    }
    auto& swing = ctx.playerEntity.get_mut<gameplay::MeleeSwing>();
    if (swing.phase == gameplay::SwingPhase::Idle || !swingWeapon_) {
        swingWeapon_ = nullptr;
        finishTarget_ = ecs::Entity {};
        return;
    }
    const gameplay::SwingTiming timing = gameplay::swingTimingOf(*swingWeapon_);
    // The finishing blow: [F] holds the charge, a full one strikes as a
    // heavy, an early release calls it off — as does the body getting up
    // or dying meanwhile.
    if (finishTarget_.id() != 0) {
        const bool held = ctx.actions &&
                          ctx.actions->down(ctx.input, InputAction::InteractAlt);
        const bool bodyDown =
            gameplay::isDown(gameplay::lifeStateOf(finishTarget_));
        const bool beforeBlow =
            swing.phase == gameplay::SwingPhase::Windup ||
            swing.phase == gameplay::SwingPhase::Charging;
        if (beforeBlow && (!held || !bodyDown)) {
            gameplay::setSwingPhase(swing, gameplay::SwingPhase::Idle);
            swingWeapon_ = nullptr;
            finishTarget_ = ecs::Entity {};
            return;
        }
        swing.holdCharge = true;
        if (swing.phase == gameplay::SwingPhase::Charging &&
            gameplay::chargeFraction(swing, timing) >= 1.0f) {
            gameplay::releaseCharge(swing, timing, true);
        }
    }
    // The charged heavy (docs/STATS.md §4): the attack still held when the
    // windup ends holds the blade back; releasing a FULL charge pays the
    // heavy's extra cost — refused, or released early, it lands light.
    if (swing.phase == gameplay::SwingPhase::Active ||
        gameplay::chargeFraction(swing, timing) >= 1.0f) {
        scriptHold_ = false;
    }
    const bool attackHeld =
        chargeHeld_ && ctx.actions &&
        (scriptHold_ || ctx.actions->down(ctx.input, InputAction::Attack));
    chargeHeld_ = attackHeld;
    if (finishTarget_.id() == 0) {
        swing.holdCharge = attackHeld && ctx.heavyAttackAbility;
    }
    if (finishTarget_.id() == 0 &&
        swing.phase == gameplay::SwingPhase::Charging && !attackHeld) {
        bool heavy = gameplay::chargeFraction(swing, timing) >= 1.0f;
        if (heavy) {
            auto& set = ctx.playerEntity.get_mut<gameplay::AttributeSet>();
            auto& system = ctx.playerEntity.get_mut<gameplay::AbilitySystem>();
            heavy = gameplay::tryActivate(
                *ctx.heavyAttackAbility, set, system, set, system,
                ctx.playerEntity.try_get_mut<gameplay::StatusBuildup>(),
                playerAbilityContext(ctx));
        }
        gameplay::releaseCharge(swing, timing, heavy);
    }
    gameplay::updateSwing(swing, dt, timing);
    const bool tailPending = strikeTail_ > 0;
    if (swing.phase == gameplay::SwingPhase::Charging) {
        meleeCharge_ = gameplay::chargeFraction(swing, timing);
    }
    if (finishTarget_.id() != 0) {
        const f32 total = glm::max(timing.windup + timing.charge, 1.0e-3f);
        switch (swing.phase) {
        case gameplay::SwingPhase::Windup:
            finishCharge_ = glm::min(swing.t / total, 1.0f);
            break;
        case gameplay::SwingPhase::Charging:
            finishCharge_ =
                (timing.windup + gameplay::chargeFraction(swing, timing) *
                                     timing.charge) /
                total;
            break;
        default:
            finishCharge_ = 1.0f;
            break;
        }
    }
    // The finishing blow lands on its body the moment the blade comes
    // down (the sweep below then skips him: struck once per swing).
    if (swing.phase == gameplay::SwingPhase::Active &&
        finishTarget_.id() != 0) {
        const ecs::Entity body = finishTarget_;
        finishTarget_ = ecs::Entity {};
        for (auto& npcPtr : ctx.npcs) {
            if (npcPtr->entity == body &&
                gameplay::registerStrike(swing, body.id())) {
                finishBody(ctx, *npcPtr);
                break;
            }
        }
    }
    // The body is posed after the player: the blade read here is the
    // previous frame's. The window's last stretch, up to the pose it closes
    // on, is therefore seen two frames after its last active one.
    if (swing.phase == gameplay::SwingPhase::Active) {
        strikeTail_ = 2;
    } else if (strikeTail_ > 0) {
        --strikeTail_;
    }
    if (swing.phase == gameplay::SwingPhase::Active ||
        (swing.phase == gameplay::SwingPhase::Recovery && tailPending)) {
        const render::Camera3D& cam = ctx.flyCamera.camera;
        const Vec3 fwd = cam.forward();
        const Vec3 right = cam.right();
        const Vec3 up = glm::normalize(glm::cross(right, fwd));
        const Mat4 basis { Vec4 { right, 0.0f }, Vec4 { up, 0.0f },
                           Vec4 { -fwd, 0.0f },
                           Vec4 { cam.position, 1.0f } };
        // The animated blade where the body is drawn: the blade that hits
        // is the blade you see.
        const std::optional<Mat4> animated =
            ctx.weaponSocket ? ctx.weaponSocket() : std::nullopt;
        const Mat4 socket =
            animated ? *animated
                     : basis * gameplay::swingSocketLocal(swing, timing);
        const Vec3 grip { socket[3] };
        const Vec3 bladeDir = glm::normalize(Vec3 { socket[1] });
        const Vec3 tip = grip + bladeDir * (swingWeapon_->bladeLength *
                                            swingWeapon_->hitTolerance);
        const gameplay::BladeSweep blade =
            gameplay::advanceBlade(swing, grip, tip);
        for (auto& npcPtr : ctx.npcs) {
            Npc& npc = *npcPtr;
            // An unconscious actor IS a target — the hit finishes him
            // (docs/STATS.md §4) — except an active follower: the blade
            // passes (stabilize him with [E] instead).
            if (npc.dead || !npc.entity.is_alive()) {
                continue;
            }
            if (npc.downed && npc.entity.has<gameplay::FollowerState>() &&
                npc.entity.get<gameplay::FollowerState>().followerActive) {
                continue;
            }
            // Fists finish no one: the blow passes over the body.
            if (npc.downed && swingWeapon_ == ctx.fistsWeapon) {
                continue;
            }
            const Vec3 feet = npc.entity.get<world::Transform>().position;
            if (!gameplay::sweepHitsActor(blade, feet)) {
                continue;
            }
            if (gameplay::registerStrike(swing, npc.entity.id())) {
                applyHit(ctx, npc, *swingWeapon_);
                const f32 hang =
                    swingWeapon_->hitStop *
                    (swing.kind == gameplay::SwingKind::Heavy ? 1.5f : 1.0f);
                gameplay::stopOnHit(swing, hang);
                gameplay::stopOnHit(
                    npc.entity.get_mut<gameplay::MeleeSwing>(), hang);
            }
        }
    }
    if (swing.phase == gameplay::SwingPhase::Idle) {
        swingWeapon_ = nullptr; // swing completed this frame
    }
}

// The weapon hit: typed damage through the GAS
// pipeline (§2.9) + the crime pass — now fired by blade CONTACT. The
// exchange rules (crit window, guard cone, perfect parry, events, cues)
// live in ONE place, resolveMeleeStrike, shared with the NPC side.
void PlayerController::applyHit(const PlayerContext& ctx, Npc& target,
                                const data::WeaponForm& weapon) {
    const Vec3 eye =
        body_->position() + Vec3 { 0.0f, ctx.gameTuning.feel.eyeHeight, 0.0f };
    gameplay::StatBlock defender = gameplay::statBlockOf(target.entity);
    gameplay::StatBlock attacker = gameplay::statBlockOf(ctx.playerEntity);
    const auto& targetT = target.entity.get<world::Transform>();
    gameplay::StrikeGeometry geo {
        body_->position(), targetT.position,
        targetT.rotation * Vec3 { 0.0f, 0.0f, 1.0f },
        target.entity.get<gameplay::MeleeSwing>().guardSeconds,
        targetT.position + Vec3 { 0.0f, 1.2f, 0.0f }
    };
    // Sneak attack: the flat seam — the defender's world-layer Perception
    // is read HERE (Calm = he never noticed you); the strike rules only
    // ever see the bool + the attacker's State.Sneaking tag.
    if (target.entity.has<world::Perception>()) {
        geo.targetUnaware =
            world::awareState(target.entity.get<world::Perception>()) ==
            world::AwareState::Calm;
    }
    const gameplay::StrikeContext strike { ctx.gameTags, ctx.derivedStats,
                                           ctx.gameTuning, ctx.eventBus,
                                           ctx.cues, &ctx.combatRng };
    gameplay::DamageEvent event =
        gameplay::weaponDamageEvent(weapon, attacker.system);
    if (ctx.playerEntity.get<gameplay::MeleeSwing>().kind ==
        gameplay::SwingKind::Heavy) {
        gameplay::applyHeavyMotion(event, weapon);
    }
    const gameplay::StrikeOutcome outcome = gameplay::resolveMeleeStrike(
        attacker, defender, ctx.playerEntity, target.entity, event, geo,
        strike);
    if (outcome.sneakAttack) {
        LOG_INFO("SNEAK ATTACK — x{:.1f}",
                 ctx.gameTuning.combat.sneakAttackMultiplier);
    }
    if (outcome.guard.perfect) {
        LOG_INFO("PERFECT PARRY — your poise takes {}",
                 ctx.gameTuning.combat.perfectParryPosture);
    } else {
        if (outcome.guard.caught) {
            LOG_INFO("Blocked!");
        }
        LOG_INFO("You hit for {:.0f} damage{}{}{} (target health {:.0f})",
                 outcome.damage.healthDamage,
                 event.heavy ? " (heavy)" : "",
                 outcome.critical ? " — CRITICAL!" : "",
                 outcome.damage.staggered ? " — staggered!" : "",
                 gameplay::currentValueOf(
                     target.entity.get<gameplay::AbilitySystem>(),
                     gameplay::attr("health")));
    }

    // The strike resolved; the crime pass is its own concern.
    if (!target.hostile) {
        witnessCrime(ctx, target, eye);
    }
}

void PlayerController::finishBody(const PlayerContext& ctx, Npc& target) {
    if (!ctx.playerEntity.is_alive() || !body_ || !target.entity.is_alive() ||
        target.dead) {
        return;
    }
    const data::WeaponForm* weapon = equippedWeapon(ctx);
    if (!weapon) {
        weapon = ctx.fallbackWeapon;
    }
    if (weapon) {
        applyHit(ctx, target, *weapon);
    }
    if (gameplay::lifeStateOf(target.entity) == gameplay::LifeState::Dead) {
        return; // the blow did it
    }
    gameplay::finish(target.entity, ctx.gameTags);
    if (!weapon && !target.hostile) {
        witnessCrime(ctx, target,
                     body_->position() +
                         Vec3 { 0.0f, ctx.gameTuning.feel.eyeHeight, 0.0f });
    }
    LOG_INFO("finished {}", target.editorId);
}

// Crime: assaulting a peaceful NPC in front of a witness.
// Witnesses = the victim (if still alive) or any living NPC within
// earshot with a clear line to the player (the LOS raycast idiom).
void PlayerController::witnessCrime(const PlayerContext& ctx,
                                    const Npc& target,
                                    const Vec3& playerEye) {
    const f32 witnessRange = ctx.gameTuning.npc.crimeWitnessRange;
    bool witnessed = !target.dead && target.entity.is_alive();
    // Per-faction crime: the bounty goes to the WITNESS's
    // faction — the victim's if it saw its own assault, else the
    // bystander's. A factionless witness raises the unattributed total
    // (every guard reacts — the pre-migration behavior).
    gameplay::GameplayTag witnessFaction =
        witnessed ? target.factionTag : gameplay::GameplayTag {};
    for (const auto& witnessPtr : ctx.npcs) {
        if (witnessed) {
            break;
        }
        const Npc& witness = *witnessPtr;
        if (&witness == &target || witness.dead ||
            !witness.entity.is_alive()) {
            continue;
        }
        const Vec3 witnessEye =
            witness.entity.get<world::Transform>().position +
            Vec3 { 0.0f, 1.5f, 0.0f };
        const f32 range = glm::length(playerEye - witnessEye);
        if (range > witnessRange || range < 1e-3f) {
            continue;
        }
        witnessed = hasLineOfSight(*ctx.physics, witnessEye, playerEye);
        if (witnessed) {
            witnessFaction = witness.factionTag;
        }
    }
    if (witnessed && ctx.playerEntity.is_alive()) {
        auto& bounty = ctx.playerEntity.get_mut<gameplay::Bounty>();
        gameplay::addBounty(bounty, witnessFaction,
                            ctx.gameTuning.npc.crimeBountyAssault);
        ctx.syncWantedTag();
        ctx.interaction.say(
            ctx.texts.format(
                "crime.observed",
                std::to_string(static_cast<i32>(bounty.bounty))),
            4.0f);
        LOG_INFO("Crime witnessed — bounty {:.0f}", bounty.bounty);
    }
}

void PlayerController::beginClimb(const gameplay::LadderClimb& ladder) {
    if (!body_ || ladder.height <= 0.0f) {
        return;
    }
    climb_ = ladder;
    climbAt_ = gameplay::climbStart(ladder, body_->position().y);
    velocity = Vec3 { 0.0f };
}

void PlayerController::endClimb() {
    climb_.reset();
    // The fall tracker restarts here: no landing is owed for the height
    // climbed.
    wasGrounded_ = true;
    fallPeakY_ = body_ ? body_->position().y : 0.0f;
}

bool PlayerController::updateClimbing(f32 dt, const PlayerContext& ctx) {
    if (!climb_) {
        return false;
    }
    constexpr f32 kClimbSpeed = 1.7f; // [cpp-tuning] m/s up a ladder
    const Vec2 axis = platform::moveAxis(ctx.input);
    const bool letGo = ctx.actions->pressed(ctx.input, InputAction::Jump);
    const gameplay::LadderClimb ladder = *climb_;
    const gameplay::ClimbExit exit = gameplay::climbStep(
        ladder, climbAt_, axis.y, letGo, kClimbSpeed, dt);
    velocity = Vec3 { 0.0f };
    switch (exit) {
    case gameplay::ClimbExit::None:
        body_->setPosition(gameplay::climbPosition(ladder, climbAt_));
        break;
    case gameplay::ClimbExit::Top:
        body_->setPosition(gameplay::climbTopOut(ladder));
        endClimb();
        break;
    case gameplay::ClimbExit::Bottom:
    case gameplay::ClimbExit::LetGo:
        endClimb();
        break;
    }
    return true;
}

// The swim branch: decideMoveMode owns WHEN (sim-pure,
// doctested), this owns HOW. Full-3D wish toward the look, clamped so
// the head never breaches the surface from below; the SwimCost effect
// drains energy on the sprint-cost accumulator pattern (§2.9); an
// exhausted swimmer SINKS and drowns on a periodic unmitigated tick.
bool PlayerController::updateSwimming(f32 dt, const PlayerContext& ctx,
                                      f32 jog, f32 accelRate) {
    const gameplay::GameTuning& tuning = ctx.gameTuning;
    const std::optional<f32> surface =
        ctx.waterSurfaceAt ? ctx.waterSurfaceAt(body_->position())
                           : std::nullopt;
    const gameplay::MoveMode next = gameplay::decideMoveMode(
        moveMode_, surface, body_->position().y, tuning.feel.eyeHeight,
        body_->onGround(), tuning.feel.swimSubmergeDepth,
        tuning.feel.swimWadeOutRatio);
    if (next != moveMode_) {
        // THE transition: the facade follows the mode.
        moveMode_ = next;
        body_->setSwimming(moveMode_ == gameplay::MoveMode::Swim);
        swimCostAccumulator = 0.0f;
        drownAccumulator = 0.0f;
    }
    if (moveMode_ != gameplay::MoveMode::Swim) {
        return false;
    }
    // Water absorbs the landing: no fall damage out of a swim.
    wasGrounded_ = true;

    bool exhausted = false;
    if (ctx.playerEntity.is_alive()) {
        if (const auto tag = ctx.gameTags.find(gameplay::tags::Exhausted)) {
            exhausted = ctx.playerEntity.get<gameplay::AbilitySystem>()
                            .tags.has(*tag);
        }
    }
    // Swim toward the LOOK (pitch included); Space paddles up.
    const render::Camera3D& cam = ctx.flyCamera.camera;
    const Vec3 fwd3 = cam.forward();
    const Vec3 right = cam.right();
    const Vec2 axis = platform::moveAxis(ctx.input);
    Vec3 wish3 = fwd3 * axis.y + right * axis.x;
    if (ctx.actions->down(ctx.input, InputAction::Jump)) {
        wish3.y += 1.0f; // Space/A paddles up
    }
    const f32 swimSpeed = jog * tuning.feel.swimSpeedFactor;
    Vec3 target = glm::dot(wish3, wish3) > 1e-6f
                      ? glm::normalize(wish3) * swimSpeed
                      : Vec3 { 0.0f };
    if (exhausted) {
        // No strength left: the water wins (STATS.md survival loop).
        target.y = glm::min(target.y, 0.0f) - tuning.feel.swimExhaustedSink;
    }
    // The current pushes the target; accel and the surface clamp below
    // still govern (an exhausted swimmer drifts downstream — intended).
    if (ctx.waterFlowAt) {
        target = gameplay::applyDrift(target,
                                      ctx.waterFlowAt(body_->position()),
                                      tuning.feel.swimDriftFactor);
    }
    // Surface clamp: swimming never breaches — decideMoveMode handles
    // the actual exit (shallows, or the head clearing the surface).
    if (surface &&
        body_->position().y + tuning.feel.eyeHeight > *surface - 0.05f &&
        target.y > 0.0f) {
        target.y = 0.0f;
    }
    velocity += (target - velocity) * (1.0f - std::exp(-accelRate * dt));
    body_->move(velocity, dt);

    // Energy drain: one instant effect per half second (§2.9 — the only
    // way energy moves), the sprint-cost pattern.
    if (ctx.swimCostEffect && ctx.playerEntity.is_alive() && !exhausted) {
        gameplay::tickPeriodicEffect(
            swimCostAccumulator, dt, 0.5f,
            ctx.playerEntity.get_mut<gameplay::AttributeSet>(),
            ctx.playerEntity.get_mut<gameplay::AbilitySystem>(),
            *ctx.swimCostEffect, ctx.gameTags);
    }
    // Drowning: exhausted underwater = an unmitigated tick per second —
    // death flows through the normal pipeline.
    if (exhausted && ctx.playerEntity.is_alive()) {
        drownAccumulator += dt;
        while (drownAccumulator >= 1.0f) {
            drownAccumulator -= 1.0f;
            gameplay::StatBlock block = gameplay::statBlockOf(ctx.playerEntity);
            gameplay::DamageEvent drown;
            drown.channels = { { gameplay::DamageType::Chemical,
                                 tuning.combat.drownDamagePerSecond } };
            drown.mitigation = gameplay::Mitigation::None;
            gameplay::applyDamage(block, drown, ctx.gameTags,
                                  ctx.derivedStats, nullptr, tuning);
            LOG_INFO("drowning — {:.0f} damage",
                     tuning.combat.drownDamagePerSecond);
        }
    } else {
        drownAccumulator = 0.0f;
    }
    return true;
}

void PlayerController::update(f32 dt, const PlayerContext& ctx) {
    if (!body_ || ctx.interaction.fading()) {
        return; // frozen during door transitions
    }
    // Two halves, in a fixed per-frame order —
    // stance (toggles, THE action decision, combat input dispatch) then
    // locomotion (look, move, dodge, drains, camera sync).
    const StanceFrame frame = updateStance(dt, ctx);
    updateLocomotion(dt, ctx, frame);
}

PlayerController::StanceFrame
PlayerController::updateStance(f32 dt, const PlayerContext& ctx) {
    platform::Input& input = ctx.input;
    StanceFrame frame;
    // What holds the body this frame (gameplay::decideBodyControl): every
    // "can he…" below reads its row of traits.
    {
        gameplay::BodyControlInputs in;
        in.outOfFight =
            gameplay::outOfFight(gameplay::lifeStateOf(ctx.playerEntity));
        in.kneeling = ctx.interaction.kneeling();
        in.carrying = ctx.interaction.carrying();
        in.grabbing = ctx.interaction.grabbing();
        in.climbing = climb_.has_value();
        if (ctx.playerEntity.is_alive()) {
            const auto& system = ctx.playerEntity.get<gameplay::AbilitySystem>();
            in.staggered =
                gameplay::hasTag(system, ctx.gameTags, gameplay::tags::Staggered);
            in.prostrate = gameplay::hasTag(system, ctx.gameTags,
                                            gameplay::tags::CriticalWeakness);
        }
        frame.control = gameplay::decideBodyControl(in);
        // Anything that takes the body takes it off the ladder.
        if (climb_ && frame.control != gameplay::BodyControl::Climbing) {
            endClimb();
        }
    }
    const gameplay::BodyControlTraits& body = gameplay::traitsOf(frame.control);
    // Knocked down or worse: the swing in flight is lost (a mere stagger
    // lets it finish its arc).
    if (body.losesSwing && ctx.playerEntity.is_alive()) {
        auto& swing = ctx.playerEntity.get_mut<gameplay::MeleeSwing>();
        if (swing.phase != gameplay::SwingPhase::Idle) {
            gameplay::setSwingPhase(swing, gameplay::SwingPhase::Idle);
        }
    }
    if (body.handsBusy) {
        releaseHands(ctx, frame.control);
        return frame;
    }
    // RMB held = raised guard — the State.Blocking tag is the §6
    // vocabulary the damage paths read (both camps). Guarding excludes
    // swinging (and vice versa: the guard waits for the swing to land).
    const data::WeaponForm* held = equippedWeapon(ctx);
    frame.rangedWeapon = held && held->projectileSpeed > 0.0f;
    // Another weapon in hand is taken out in its turn.
    const core::Guid holds = held ? held->id : core::Guid {};
    if (holds != carried_) {
        if (carried_.isValid()) {
            gameplay::changeWeapon(carry_);
        }
        carried_ = holds;
        sinceLoose_ = -1.0f;
        attackWaits_ = false;
    }
    // R: draw/sheathe — never mid-swing.
    if ((ctx.actions->pressed(input, InputAction::DrawSheathe) ||
         std::exchange(scriptCarry_, false)) &&
        (!ctx.playerEntity.is_alive() ||
         ctx.playerEntity.get<gameplay::MeleeSwing>().phase ==
             gameplay::SwingPhase::Idle)) {
        if (carry_.phase == gameplay::CarryPhase::Ready ||
            carry_.phase == gameplay::CarryPhase::Drawing) {
            gameplay::putAway(carry_);
            bowCharge_ = -1.0f; // let down
            sinceLoose_ = -1.0f;
            attackWaits_ = false;
        } else {
            gameplay::takeOut(carry_);
        }
    }
    // Bare hands have nothing to take out.
    gameplay::tickCarry(carry_, dt, held ? held->drawSeconds : 0.0f,
                        held ? held->sheatheSeconds : 0.0f);
    if (sinceLoose_ >= 0.0f) {
        sinceLoose_ += dt;
        if (!held || sinceLoose_ >= held->nockSeconds) {
            sinceLoose_ = -1.0f;
        }
    }
    hasArrow_ = !held || !held->ammo.isValid() ||
                !ctx.playerEntity.is_alive() ||
                !ctx.playerEntity.has<gameplay::Inventory>() ||
                gameplay::itemCount(ctx.playerEntity.get<gameplay::Inventory>(),
                                    held->ammo) > 0;
    // Ctrl: sneak toggle — the body CROUCHES to
    // half height (standing back up can be refused by a low ceiling),
    // steps soften, detection halves (State.Sneaking drives it all).
    if (ctx.actions->pressed(input, InputAction::Sneak) ||
        std::exchange(scriptSneak_, false)) {
        const bool want = !sneaking_;
        if (body_->setCrouched(want)) {
            sneaking_ = want;
            sneakCostAccumulator = 0.0f;
            LOG_INFO("Sneak {}", sneaking_ ? "ON" : "off");
        } else {
            LOG_INFO("Sneak: no room to stand up here");
        }
    }
    if (ctx.castSpirit &&
        ctx.actions->pressed(input, InputAction::SpiritCast)) {
        ctx.castSpirit();
    }
    if (ctx.playerEntity.is_alive()) {
        gameplay::syncStateTag(
            ctx.playerEntity.get_mut<gameplay::AbilitySystem>(),
            ctx.gameTags, gameplay::tags::Sneaking, sneaking_);
    }
    const bool staggered = body.reeling;
    exhausted_ = false;
    if (ctx.playerEntity.is_alive()) {
        const auto tag = ctx.gameTags.find(gameplay::tags::Exhausted);
        exhausted_ = tag && ctx.playerEntity.get<gameplay::AbilitySystem>()
                                .tags.has(*tag);
    }
    refusedSeconds_ = glm::max(refusedSeconds_ - dt, 0.0f);
    if (frame.rangedWeapon && exhausted_ &&
        ctx.actions->pressed(input, InputAction::Attack)) {
        refusedSeconds_ = kRefusalShown;
    }
    // THE action decision — every exclusion (guard vs swing,
    // stagger, bow draw, dodge) lives in gameplay::decidePlayerAction;
    // nothing below re-derives one. A dead player stays Idle (the old
    // `blocking = false` path).
    if (ctx.playerEntity.is_alive()) {
        auto& system = ctx.playerEntity.get_mut<gameplay::AbilitySystem>();
        auto& swing = ctx.playerEntity.get_mut<gameplay::MeleeSwing>();
        gameplay::PlayerActionInputs in;
        in.weaponDrawn = carry_.ready();
        in.rangedWeapon = frame.rangedWeapon;
        in.staggered = staggered;
        in.blockHeld = scriptGuard_ ||
                       ctx.actions->down(input, InputAction::Block);
        in.swingInFlight = swing.phase != gameplay::SwingPhase::Idle;
        in.drawingBow = bowCharge_ >= 0.0f;
        frame.action = gameplay::decidePlayerAction(in);
        const bool blocking =
            frame.action == gameplay::PlayerAction::Blocking;
        // The guard clock: a hit landing inside the fresh window is a
        // PERFECT parry (applyBlock reads guardSeconds).
        gameplay::tickGuard(swing, blocking, dt);
        gameplay::syncStateTag(system, ctx.gameTags, gameplay::tags::Blocking,
                               blocking);
    }
    // The first press on a holstered weapon takes it OUT and does nothing
    // else (no swing, no charge); one more while it comes is kept for when it
    // is there. The melee path needs a live actor; the bow path never had
    // that gate.
    bool tookOut = false;
    if (!staggered && ctx.actions->pressed(input, InputAction::Attack)) {
        const bool away = carry_.phase == gameplay::CarryPhase::Away ||
                          carry_.phase == gameplay::CarryPhase::Sheathing;
        if (away && (frame.rangedWeapon ? bowCharge_ < 0.0f
                                        : ctx.playerEntity.is_alive())) {
            gameplay::takeOut(carry_);
            tookOut = true;
        } else if (!carry_.ready()) {
            attackWaits_ = true;
        }
    }
    // Melee swing on LMB (the mouse is captured in Play — ImGui
    // never owns it here). Cadence is the ability's cooldown effect plus
    // the swing itself: no hardcoded timer.
    if (frame.rangedWeapon) {
        // Ranged = the CHARGED shot (hold to draw, release to
        // loose); melee inputs stay out of the way. 7b: a bow raises no
        // guard, so only the stagger inhibits/cuts the draw.
        if (!tookOut) {
            updateBowDraw(dt, ctx, *held, staggered);
        }
    } else {
        if (bowCharge_ >= 0.0f) {
            bowCharge_ = -1.0f; // weapon swapped mid-draw: let it down
        }
        // A swing in flight answers a press itself: committed, open to a
        // chain, or nearly (pressAttack). A guard or a stagger drops it.
        const bool mayAttack =
            (frame.action == gameplay::PlayerAction::Idle ||
             frame.action == gameplay::PlayerAction::Swinging) &&
            !staggered && carry_.ready();
        if (!mayAttack) {
            attackBuffer_ = 0.0f;
        } else if (std::exchange(attackWaits_, false) ||
                   ctx.actions->pressed(input, InputAction::Attack)) {
            pressAttack(ctx);
        } else {
            updateAttackBuffer(dt, ctx);
        }
    }
    updateSwing(dt, ctx);
    return frame;
}

// No weapon action while the hands are busy or the body is down: the
// guard and the bow draw drop (the swing is already lost); what else goes
// depends on what holds them.
void PlayerController::releaseHands(const PlayerContext& ctx,
                                    gameplay::BodyControl control) {
    bowCharge_ = -1.0f;
    attackWaits_ = false;
    switch (control) {
    case gameplay::BodyControl::Fallen:
        finishTarget_ = ecs::Entity {};
        break;
    case gameplay::BodyControl::Carrying:
        // A body on the shoulder stands him up.
        if (sneaking_ && body_->setCrouched(false)) {
            sneaking_ = false;
        }
        [[fallthrough]];
    case gameplay::BodyControl::Grabbing:
        carry_ = { gameplay::CarryPhase::Away, 1.0f };
        break;
    case gameplay::BodyControl::Kneeling:
    case gameplay::BodyControl::Free:
    case gameplay::BodyControl::Staggered:
    case gameplay::BodyControl::Prostrate:
        break;
    }
    if (ctx.playerEntity.is_alive()) {
        auto& system = ctx.playerEntity.get_mut<gameplay::AbilitySystem>();
        gameplay::syncStateTag(system, ctx.gameTags, gameplay::tags::Blocking, false);
        gameplay::syncStateTag(system, ctx.gameTags, gameplay::tags::Sneaking, sneaking_);
    }
}

void PlayerController::updateLocomotion(f32 dt, const PlayerContext& ctx,
                                        const StanceFrame& frame) {
    platform::Input& input = ctx.input;
    const gameplay::BodyControlTraits& body = gameplay::traitsOf(frame.control);
    const bool staggered = body.reeling;
    const bool blocking =
        frame.action == gameplay::PlayerAction::Blocking;
    // Look, always captured in Play (no LMB gymnastics in a game) —
    // the shared mouselook (applyLookInput, also the mount's).
    render::FlyCamera& flyCamera = ctx.flyCamera;
    applyLookInput(flyCamera, input, ctx.settings, dt);

    // Camera-relative intent, flattened to the horizontal plane (§ the
    // controller OWNS motion — anims stay in place).
    const f32 yaw = flyCamera.camera.yaw;
    const Vec3 forward { std::sin(yaw), 0.0f, -std::cos(yaw) };
    const Vec3 right { std::cos(yaw), 0.0f, std::sin(yaw) };
    flyCamera.camera.yaw += scriptTurn_ * dt;
    const Vec2 axis = body.canMove ? platform::moveAxis(input) + scriptAxis_
                                   : Vec2 { 0.0f };
    const Vec3 wish = forward * axis.y + right * axis.x;
    const bool moving = glm::dot(wish, wish) > 0.0f;

    // Speeds come from the CURRENT derived stats (docs/STATS.md §3
    // — stat-space ~100 = nominal; injuries/buffs move them live). The
    // controller only READS attributes (§2.9); sprint pays energy through
    // the SprintCost effect below. Fallback keeps the scene alive without
    // a Player actor.
    const gameplay::GameTuning& tuning = ctx.gameTuning;
    f32 jog = 100.0f * tuning.feel.movementSpeedScale3D;
    f32 sneakSpeed = tuning.stats.sneakSpeedBase * tuning.feel.movementSpeedScale3D;
    f32 accelRate = 100.0f * tuning.feel.accelerationRate3D;
    f32 energy = 100.0f;
    if (ctx.playerEntity.is_alive()) {
        const auto& sys = ctx.playerEntity.get<gameplay::AbilitySystem>();
        jog = gameplay::currentValueOf(sys, gameplay::attr("movementSpeed")) *
              tuning.feel.movementSpeedScale3D;
        sneakSpeed =
            gameplay::currentValueOf(sys, gameplay::attr("sneakSpeed")) *
            tuning.feel.movementSpeedScale3D;
        accelRate =
            gameplay::currentValueOf(sys, gameplay::attr("acceleration")) *
            tuning.feel.accelerationRate3D;
        energy = gameplay::currentValueOf(sys, gameplay::attr("energy"));
    }
    // Climbing and swimming each consume the whole ground-movement
    // section (no jump/dodge/sprint/strides on a ladder or in the water);
    // the camera/transform sync at the tail still runs.
    if (updateClimbing(dt, ctx) || updateSwimming(dt, ctx, jog, accelRate)) {
        flyCamera.camera.position =
            body_->position() +
            Vec3 { 0.0f, ctx.gameTuning.feel.eyeHeight, 0.0f };
        if (ctx.playerEntity.is_alive()) {
            auto& transform =
                ctx.playerEntity.get_mut<world::Transform>();
            transform.position = body_->position();
            transform.rotation = glm::angleAxis(
                glm::pi<f32>() - yaw, Vec3 { 0.0f, 1.0f, 0.0f });
        }
        return;
    }
    // Dodge (the 2D arena move in 3D): a TAP on
    // the sprint key — released within dodgeTapSeconds — bursts in the
    // held move direction, backward when none. Cost, cooldown and the
    // State.Dodging i-frames are the Dodge ability's effects (§6).
    if (ctx.actions->down(input, InputAction::SprintDodge)) {
        shiftHeldSeconds += dt;
        // Shift is also the modifier of the body actions (Shift+[E]): a
        // press under it spends the tap, no dodge on release.
        if (ctx.actions->pressed(input, InputAction::Interact)) {
            shiftHeldSeconds = tuning.combat.dodgeTapSeconds + 1.0f;
        }
    } else {
        if (shiftHeldSeconds > 0.0f &&
            shiftHeldSeconds <= tuning.combat.dodgeTapSeconds &&
            dodgeTimer <= 0.0f && ctx.playerEntity.is_alive() &&
            body.canDodge) {
            // The tap is only a REQUEST — the same arbiter that owns
            // every exclusion (stagger, swing in flight, guard, draw)
            // answers it; no guard is re-checked here. Swing state is
            // re-read: a swing may have STARTED in this frame's stance.
            gameplay::PlayerActionInputs in;
            in.weaponDrawn = carry_.ready();
            in.rangedWeapon = frame.rangedWeapon;
            in.staggered = staggered;
            in.blockHeld = ctx.actions->down(input, InputAction::Block);
            in.swingInFlight =
                ctx.playerEntity.get<gameplay::MeleeSwing>().phase !=
                gameplay::SwingPhase::Idle;
            in.drawingBow = bowCharge_ >= 0.0f;
            in.dodgeRequested = true;
            if (gameplay::decidePlayerAction(in) ==
                gameplay::PlayerAction::Dodging) {
                bool activated = true;
                if (ctx.dodgeAbility) {
                    auto& set =
                        ctx.playerEntity.get_mut<gameplay::AttributeSet>();
                    auto& system =
                        ctx.playerEntity.get_mut<gameplay::AbilitySystem>();
                    activated = gameplay::tryActivate(
                        *ctx.dodgeAbility, set, system, set, system,
                        ctx.playerEntity
                            .try_get_mut<gameplay::StatusBuildup>(),
                        playerAbilityContext(ctx));
                }
                if (activated) {
                    dodgeDir = moving ? glm::normalize(wish) : -forward;
                    dodgeTimer = tuning.combat.dodgeDurationSeconds;
                }
            }
        }
        shiftHeldSeconds = 0.0f;
    }

    // Overencumbered = no sprint, no jump (STATS.md §3 Utility).
    // No sprint behind a raised guard either, nor out of energy: on what
    // trickles back it would run for ever, and every attack be refused.
    const bool sprinting = moving &&
                           (scriptSprint_ ||
                            ctx.actions->down(input,
                                              InputAction::SprintDodge)) &&
                           energy > 1.0f && !exhausted_ &&
                           !ctx.overencumbered &&
                           !blocking && body.canSprint;
    // Crouched, the base pace is the sneakSpeed stat instead of the jog.
    const f32 pace = sneaking_ ? sneakSpeed : jog;
    f32 targetSpeed = sprinting ? pace * tuning.feel.sprintMultiplier : pace;
    if (blocking) {
        targetSpeed *= tuning.combat.blockSpeedFactor; // guarding is careful
    }
    switch (frame.control) {
    case gameplay::BodyControl::Staggered:
        targetSpeed *= tuning.combat.staggerSpeedFactor; // §4: reeling is slow
        break;
    case gameplay::BodyControl::Carrying:
        targetSpeed *= tuning.feel.carrySpeedFactor; // a body on the shoulder
        break;
    case gameplay::BodyControl::Prostrate:
    case gameplay::BodyControl::Fallen:
        targetSpeed = 0.0f; // on the ground
        break;
    case gameplay::BodyControl::Free:
    case gameplay::BodyControl::Kneeling:
    case gameplay::BodyControl::Grabbing:
    case gameplay::BodyControl::Climbing:
        break;
    }
    const Vec3 target =
        moving ? glm::normalize(wish) * targetSpeed : Vec3 { 0.0f };
    // Exponential smoothing toward the target: snappy, never binary.
    velocity += (target - velocity) * (1.0f - std::exp(-accelRate * dt));
    // The dodge burst OVERRIDES the smoothed intent: crisp in, smooth
    // out (the smoothing above resumes from the burst velocity).
    if (dodgeTimer > 0.0f) {
        dodgeTimer -= dt;
        velocity = dodgeDir * (jog * tuning.combat.dodgeSpeedMultiplier);
    }
    bool jumped = false;
    if ((ctx.actions->pressed(input, InputAction::Jump) ||
         std::exchange(scriptJump_, false)) &&
        !ctx.overencumbered && body.canJump) {
        // Jump velocity from the jumpPower stat (default sheet 104
        // → the previous hand-tuned 5.0 m/s via jumpPowerScale3D).
        f32 jump = jumpSpeed; // fallback without a Player actor
        if (ctx.playerEntity.is_alive()) {
            jump = gameplay::currentValueOf(
                       ctx.playerEntity.get<gameplay::AbilitySystem>(),
                       gameplay::attr("jumpPower")) *
                   tuning.feel.jumpPowerScale3D;
        }
        body_->jump(jump);
        jumped = body_->onGround();
    }
    body_->move(velocity, dt);

    // Fall damage: track the airborne
    // peak, pay on the landing edge. Blunt and unmitigated (the drowning
    // idiom); a lethal height goes through killOutright (the kill-z
    // idiom) so death flows through the normal pipeline.
    const bool grounded = body_->onGround();
    jumping_ = jumped || (jumping_ && !grounded);
    const f32 feetY = body_->position().y;
    if (!grounded) {
        fallPeakY_ = wasGrounded_ ? feetY : glm::max(fallPeakY_, feetY);
    } else if (!wasGrounded_ && ctx.playerEntity.is_alive()) {
        const f32 fallHeight = fallPeakY_ - feetY;
        if (fallHeight > 0.25f) {
            landingDipSpeed_ += tuning.feel.landingDip *
                                std::min(std::sqrt(19.6f * fallHeight) * 0.45f,
                                         4.5f); // hand-tuned
        }
        if (fallHeight >= tuning.combat.fallMinHeight) {
            gameplay::StatBlock block = gameplay::statBlockOf(ctx.playerEntity);
            if (fallHeight >= tuning.combat.fallLethalHeight) {
                gameplay::killOutright(block, ctx.gameTags,
                                       ctx.derivedStats, tuning);
                LOG_INFO("Fall: lethal landing after {:.1f} m", fallHeight);
            } else {
                gameplay::DamageEvent fall;
                fall.channels = { { gameplay::DamageType::Blunt,
                                    gameplay::fallDamage(fallHeight,
                                                         tuning) } };
                fall.mitigation = gameplay::Mitigation::None;
                gameplay::applyDamage(block, fall, ctx.gameTags,
                                      ctx.derivedStats, nullptr, tuning);
                LOG_INFO("Fall: {:.1f} m — {:.0f} damage", fallHeight,
                         gameplay::fallDamage(fallHeight, tuning));
            }
        }
    }
    wasGrounded_ = grounded;

    // The player's own clips fire no events: the
    // footstep AnimEvent is synthesized every strideLength meters of
    // grounded travel (NPCs get theirs from their clips' events).
    if (ctx.eventBus && body_->onGround()) {
        strideAccumulator +=
            glm::length(Vec2 { velocity.x, velocity.z }) * dt;
        const f32 stride = glm::max(tuning.feel.strideLength, 0.5f);
        while (strideAccumulator >= stride) {
            strideAccumulator -= stride;
            gameplay::Event step;
            step.kind = gameplay::eventKind(gameplay::events::AnimEvent);
            step.source = ctx.playerEntity;
            step.name = "Footstep";
            ctx.eventBus->dispatch(step);
        }
    } else if (!body_->onGround()) {
        strideAccumulator = 0.0f; // airborne: restart the stride
    }

    // Sprint cost: one instant GameplayEffect per half second (§2.9 — the
    // ONLY way energy moves; the spend also pauses regen for a beat).
    if (sprinting && ctx.sprintCostEffect && ctx.playerEntity.is_alive()) {
        gameplay::tickPeriodicEffect(
            sprintCostAccumulator, dt, 0.5f,
            ctx.playerEntity.get_mut<gameplay::AttributeSet>(),
            ctx.playerEntity.get_mut<gameplay::AbilitySystem>(),
            *ctx.sprintCostEffect, ctx.gameTags);
    } else {
        sprintCostAccumulator = 0.0f;
    }
    // Sneak drain: MOVING sneaked pays (SneakCost, ~3/s, data); holding
    // still and watching is free.
    if (sneaking_ && moving && ctx.sneakCostEffect &&
        ctx.playerEntity.is_alive()) {
        gameplay::tickPeriodicEffect(
            sneakCostAccumulator, dt, 0.5f,
            ctx.playerEntity.get_mut<gameplay::AttributeSet>(),
            ctx.playerEntity.get_mut<gameplay::AbilitySystem>(),
            *ctx.sneakCostEffect, ctx.gameTags);
    } else if (!moving) {
        sneakCostAccumulator = 0.0f;
    }

    // Eyes above the feet (eyeHeight, §5-tunable; a crouch halves it —
    // give the sneaker a hair over the capsule's half height); the
    // ENTITY transform tracks the capsule (the sim's view). Knocked down,
    // the eye drops to the ground fast and rises with the get-up.
    constexpr f32 kFallSeconds = 0.3f; // hand-tuned
    if (body.lying) {
        prostrateBlend_ = glm::min(1.0f, prostrateBlend_ + dt / kFallSeconds);
    } else {
        prostrateBlend_ = glm::max(
            0.0f, prostrateBlend_ -
                      dt / glm::max(ctx.gameTuning.combat.getUpSeconds, 0.05f));
    }
    kneelBlend_ = frame.control == gameplay::BodyControl::Kneeling
                      ? glm::min(1.0f, kneelBlend_ + dt / kFallSeconds)
                      : glm::max(0.0f, kneelBlend_ - dt / kFallSeconds);
    // On the knees the eye sits at the crouch height.
    constexpr f32 kCrouchSeconds = 0.22f; // hand-tuned
    crouchBlend_ = std::clamp(
        crouchBlend_ + (sneaking_ ? dt : -dt) / kCrouchSeconds, 0.0f, 1.0f);
    const f32 standing =
        glm::mix(glm::mix(1.0f, 0.5f, glm::smoothstep(0.0f, 1.0f,
                                                      crouchBlend_)),
                 0.5f, kneelBlend_);
    // The landing: thrown down, pulled back up without a bounce.
    constexpr f32 kDipRate = 12.0f; // 1/s
    const f32 dipPull =
        (landingDipSpeed_ + kDipRate * landingDip_) * std::exp(-kDipRate * dt);
    const f32 dipped =
        landingDip_ * std::exp(-kDipRate * dt) + dipPull * dt;
    landingDipSpeed_ = dipPull - kDipRate * dipped;
    landingDip_ = dipped;
    stanceEyeHeight_ =
        ctx.gameTuning.feel.eyeHeight * standing - landingDip_;
    const f32 eyeFactor = glm::mix(
        standing, ctx.gameTuning.feel.prostrateEyeFactor, prostrateBlend_);
    // The eye goes round the nape as the head tilts. Flat on the ground
    // there is no room for it.
    const f32 arc =
        ctx.gameTuning.feel.headArc * (1.0f - prostrateBlend_);
    const f32 pitch = flyCamera.camera.pitch;
    headShift_ = { -std::sin(pitch) * arc, (std::cos(pitch) - 1.0f) * arc };
    const f32 facing = flyCamera.camera.yaw;
    flyCamera.camera.position =
        body_->position() +
        Vec3 { std::sin(facing) * headShift_.x,
               ctx.gameTuning.feel.eyeHeight * eyeFactor - landingDip_ +
                   headShift_.y,
               -std::cos(facing) * headShift_.x };
    if (ctx.playerEntity.is_alive()) {
        auto& transform = ctx.playerEntity.get_mut<world::Transform>();
        transform.position = body_->position();
        // The entity FACES where the camera looks (rotation * +Z =
        // horizontal camera forward, the NPC yaw convention) — the guard
        // cone and any future sim consumer read this, never the camera.
        transform.rotation = glm::angleAxis(glm::pi<f32>() - yaw,
                                            Vec3 { 0.0f, 1.0f, 0.0f });
    }
}

} // namespace game
