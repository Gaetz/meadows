#include "game/scenes/PlayerDefeat.hpp"

#include <cmath>

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

#include "data/forms/CoreForms.hpp" // ActorForm
#include "data/forms/FormQuery.hpp" // displayNameOf, findByEditorId
#include "data/forms/LocForms.hpp"  // TextTable
#include "engine/core/Log.hpp"
#include "engine/core/Rng.hpp"
#include "game/ScreenStack.hpp"
#include "game/scenes/InteractionController.hpp"
#include "engine/render/Camera3D.hpp"
#include "game/scenes/NpcDirector.hpp" // Npc
#include "gameplay/ability/AbilitySystem.hpp"
#include "gameplay/actors/ActorState.hpp" // FollowerState (the aid wait)
#include "gameplay/actors/CharacterTick.hpp" // waitOutUnconscious
#include "gameplay/actors/ActorKit.hpp"      // lifeStateOf
#include "gameplay/combat/Defeat.hpp"        // rollFinisher, robDefeated
#include "gameplay/combat/MeleeSwing.hpp"
#include "gameplay/stats/Damage.hpp"         // CombatState
#include "world/ai/Perception.hpp"
#include "world/scene/Components.hpp" // world::Transform

namespace game {

namespace {

constexpr std::string_view kDeathScreen = "death";

gameplay::LifeState lifeOf(const PlayerDefeatContext& ctx) {
    return gameplay::lifeStateOf(ctx.playerEntity);
}

str actorName(const PlayerDefeatContext& ctx, const Npc& npc) {
    if (const auto* actor =
            data::findByEditorId<data::ActorForm>(ctx.forms, npc.editorId);
        actor && !actor->displayName.empty()) {
        return actor->displayName;
    }
    return npc.editorId;
}

Npc* npcOf(const PlayerDefeatContext& ctx, u64 entityId) {
    for (const auto& npc : ctx.npcs) {
        if (npc->entity.is_alive() && npc->entity.id() == entityId) {
            return npc.get();
        }
    }
    return nullptr;
}

// A spared enemy forgets the hunt: back to calm, so the spare's end does
// not resume a chase he already gave up.
void calmDown(Npc& npc) {
    if (npc.entity.has<world::Perception>()) {
        auto& perception = npc.entity.get_mut<world::Perception>();
        perception.state = static_cast<i32>(world::AwareState::Calm);
        perception.stateSeconds = 0.0f;
    }
}

// The finisher keeps hunting him: alert, with the player's place in mind,
// whatever his vision cone says.
void hunt(Npc& npc, const Vec3& at) {
    if (npc.entity.has<world::Perception>()) {
        auto& perception = npc.entity.get_mut<world::Perception>();
        perception.state = static_cast<i32>(world::AwareState::Alert);
        perception.lastKnownPos = at;
        perception.sinceSeen = 0.0f;
    }
}

// The hostiles who stand over the fallen player.
vector<Npc*> gatherBand(const PlayerDefeatContext& ctx, const Vec3& at) {
    vector<Npc*> band;
    for (const auto& npc : ctx.npcs) {
        if (!npc->hostile || npc->dead || npc->downed ||
            !npc->entity.is_alive()) {
            continue;
        }
        const Vec3 position = npc->entity.get<world::Transform>().position;
        if (glm::length(position - at) <= ctx.statsTuning.defeatEngageRadius) {
            band.push_back(npc.get());
        }
    }
    return band;
}

// Where the player looks at his killer: about the head.
constexpr f32 kKillerLookHeight = 1.5f; // hand-tuned

} // namespace

void PlayerDefeatController::update(f32 dt, const PlayerDefeatContext& ctx) {
    if (!ctx.playerEntity.is_alive() ||
        !ctx.playerEntity.has<gameplay::AbilitySystem>()) {
        return;
    }
    const bool dead = lifeOf(ctx) == gameplay::LifeState::Dead;
    const bool downed = gameplay::isDown(lifeOf(ctx));
    switch (phase_) {
    case Phase::Standing:
        if (dead) {
            die(); // killed outright: a fall, the kill floor, a poison
        } else if (downed) {
            fall(ctx);
        }
        break;
    case Phase::Finishing:
        if (!dead && !downed) {
            stopFinish(ctx); // revived meanwhile
            enter(Phase::Standing);
        } else {
            finish(dt, ctx);
        }
        break;
    case Phase::AwaitingAid:
    case Phase::FadingToSkip:
        // A follower may come first; then the fade runs and waitOut
        // settles it at black. Revived meanwhile (a heal), he simply
        // stands back up.
        if (dead) {
            die();
        } else if (!downed) {
            enter(Phase::Standing);
        } else if (phase_ == Phase::AwaitingAid && aidSettled(dt, ctx)) {
            beginSkip(ctx);
        }
        break;
    case Phase::Dead:
        deathSeconds_ += dt;
        if (!dead) {
            enter(Phase::Standing);
        } else if (deathSeconds_ >= ctx.statsTuning.deathRedSeconds +
                                       ctx.statsTuning.deathBlackSeconds &&
                   !ctx.interaction.fading() && !ctx.screenStack.modalOpen() &&
                   ctx.screenStack.find(str { kDeathScreen })) {
            // Shown again whenever nothing else is up: the screen cannot
            // be closed away (Tab), only answered.
            ctx.screenStack.show(str { kDeathScreen });
        }
        break;
    }
}

void PlayerDefeatController::fall(const PlayerDefeatContext& ctx) {
    const Vec3 at = ctx.playerEntity.get<world::Transform>().position;
    const vector<Npc*> band = gatherBand(ctx, at);
    vector<f32> chances;
    chances.reserve(band.size());
    for (const Npc* npc : band) {
        // Bare hands cannot finish him.
        chances.push_back(
            wieldedWeapon(ctx.forms, npc->entity, ctx.npcFallbackWeapon)
                ? npc->finishChance
                : 0.0f);
    }
    if (const auto finisher = gameplay::rollFinisher(chances, ctx.combatRng)) {
        Npc& killer = *band[*finisher];
        LOG_INFO("defeat: {} comes to finish the player", killer.editorId);
        killer_ = killer.entity;
        killer.combatTarget = ecs::Entity {};
        killer.finishing = true;
        hunt(killer, at);
        // He comes at once but strikes only once the player's eyes found
        // him: the swing he had in flight is dropped, the next one waits.
        if (killer.entity.has<gameplay::MeleeSwing>()) {
            auto& swing = killer.entity.get_mut<gameplay::MeleeSwing>();
            if (swing.phase != gameplay::SwingPhase::Idle) {
                gameplay::setSwingPhase(swing, gameplay::SwingPhase::Idle);
            }
        }
        killer.attacking = false;
        killer.attackCooldown = glm::max(killer.attackCooldown,
                                         ctx.statsTuning.finishTurnSeconds);
        enter(Phase::Finishing);
        return;
    }
    spare(ctx, band);
}

void PlayerDefeatController::finish(f32 dt, const PlayerDefeatContext& ctx) {
    Npc* killer = npcOf(ctx, killer_.id());
    // The killer's blow kills him in the damage pipeline (a hit on an
    // unconscious actor); this only settles what that leaves.
    if (lifeOf(ctx) != gameplay::LifeState::Dead) {
        if (!killer || killer->dead || killer->downed) {
            // The killer fell before his blow: the others spare him.
            LOG_INFO("defeat: the finisher is down, the player is spared");
            stopFinish(ctx);
            spare(ctx, gatherBand(ctx, ctx.playerEntity
                                           .get<world::Transform>()
                                           .position));
            return;
        }
        finishSeconds_ += dt;
        hunt(*killer, ctx.playerEntity.get<world::Transform>().position);
        if (finishLanded_ ||
            finishSeconds_ >= ctx.statsTuning.finishTurnSeconds +
                                  ctx.statsTuning.finishTimeoutSeconds) {
            // A blow that did no harm, or one that never came: he dies
            // all the same.
            killActor(ctx.playerEntity.get_mut<gameplay::AbilitySystem>(),
                      ctx.gameTags,
                      ctx.playerEntity.get_mut<gameplay::CombatState>());
        } else {
            return;
        }
    }
    if (killer) {
        LOG_INFO("defeat: {} finishes the player", killer->editorId);
        ctx.interaction.say(
            ctx.texts.format("defeat.finished", actorName(ctx, *killer)), 5.0f);
    }
    stopFinish(ctx);
    die();
}

void PlayerDefeatController::stopFinish(const PlayerDefeatContext& ctx) {
    if (Npc* killer = npcOf(ctx, killer_.id())) {
        killer->finishing = false;
    }
    killer_ = ecs::Entity {};
    finishLanded_ = false;
    lookArmed_ = false;
}

void PlayerDefeatController::spare(const PlayerDefeatContext& ctx,
                                   const vector<Npc*>& band) {
    const Vec3 at = ctx.playerEntity.get<world::Transform>().position;
    taken_.clear();
    spared_.clear();
    str robber;
    if (!band.empty()) {
        // The nearest robs him (the first in list order on a tie).
        Npc* nearest = band.front();
        f32 best = glm::length(
            nearest->entity.get<world::Transform>().position - at);
        for (Npc* npc : band) {
            const f32 distance =
                glm::length(npc->entity.get<world::Transform>().position - at);
            if (distance < best) {
                best = distance;
                nearest = npc;
            }
        }
        if (!nearest->entity.has<gameplay::Inventory>()) {
            nearest->entity.set<gameplay::Inventory>({});
        }
        if (!ctx.playerEntity.has<gameplay::Inventory>()) {
            ctx.playerEntity.set<gameplay::Inventory>({});
        }
        if (!ctx.playerEntity.has<gameplay::Equipment>()) {
            ctx.playerEntity.set<gameplay::Equipment>({});
        }
        taken_ = gameplay::robDefeated(
            ctx.playerEntity.get_mut<gameplay::Inventory>(),
            ctx.playerEntity.get_mut<gameplay::Equipment>(),
            nearest->entity.get_mut<gameplay::Inventory>(), ctx.forms,
            ctx.combatRng);
        robber = actorName(ctx, *nearest);
        for (Npc* npc : band) {
            spared_.push_back(npc->entity.id());
            calmDown(*npc);
        }
        LOG_INFO("defeat: spared by {} enemies, {} robs {} stacks", band.size(),
                 nearest->editorId, taken_.size());
    }
    robber_ = std::move(robber);
    // The skip waits for a follower who may stabilize him (aidSettled).
    enter(Phase::AwaitingAid);
    if (aidSettled(0.0f, ctx)) {
        beginSkip(ctx);
    }
}

void PlayerDefeatController::beginSkip(const PlayerDefeatContext& ctx) {
    enter(Phase::FadingToSkip);
    if (ctx.fadeToSkip) {
        ctx.fadeToSkip();
    }
}

void PlayerDefeatController::enter(Phase phase) {
    phase_ = phase;
    switch (phase) {
    case Phase::Finishing:
        finishSeconds_ = 0.0f;
        finishLanded_ = false;
        lookArmed_ = false;
        break;
    case Phase::AwaitingAid:
        aidSeconds_ = 0.0f;
        tender_.clear();
        break;
    case Phase::Dead:
        spared_.clear();
        taken_.clear();
        deathSeconds_ = 0.0f;
        break;
    case Phase::Standing:
    case Phase::FadingToSkip:
        break;
    }
}

bool PlayerDefeatController::aidSettled(f32 dt,
                                        const PlayerDefeatContext& ctx) {
    aidSeconds_ += dt;
    if (lifeOf(ctx) == gameplay::LifeState::Stabilized) {
        return true;
    }
    if (aidSeconds_ >= ctx.statsTuning.aidWaitSeconds) {
        return true;
    }
    const Vec3 at = ctx.playerEntity.get<world::Transform>().position;
    bool helpAround = false;
    for (const auto& npc : ctx.npcs) {
        if (npc->dead || npc->downed || !npc->entity.is_alive() ||
            !npc->entity.has<gameplay::FollowerState>() ||
            !npc->entity.get<gameplay::FollowerState>().followerActive) {
            continue;
        }
        if (npc->tendTarget == ctx.playerEntity) {
            tender_ = actorName(ctx, *npc);
            helpAround = true;
        } else if (glm::length(npc->entity.get<world::Transform>().position -
                               at) <= ctx.statsTuning.aidSearchRadius) {
            helpAround = true;
        }
    }
    return !helpAround;
}

void PlayerDefeatController::waitOut(const PlayerDefeatContext& ctx) {
    if ((phase_ != Phase::AwaitingAid && phase_ != Phase::FadingToSkip) ||
        !ctx.playerEntity.is_alive()) {
        return;
    }
    const gameplay::CharacterTickContext tickCtx {
        ctx.derivedStats, ctx.gameTags, ctx.statsTuning, &ctx.combatRng
    };
    const gameplay::UnconsciousSkip skip = gameplay::waitOutUnconscious(
        ctx.playerEntity, ctx.gameClock, tickCtx,
        ctx.equipmentMods ? ctx.equipmentMods() : gameplay::StatModifiers {});
    LOG_INFO("defeat: {:.2f} h unconscious, {}", skip.hours,
             skip.died ? "died" : "woke");
    if (skip.died) {
        ctx.interaction.say(ctx.texts.get("defeat.bledOut"), 5.0f);
        die();
        // He died at black: the screen stays black, no red.
        deathSeconds_ = ctx.statsTuning.deathRedSeconds +
                        ctx.statsTuning.deathBlackSeconds;
        return;
    }
    const f64 spareUntil =
        ctx.gameClock.gameSeconds +
        static_cast<f64>(ctx.statsTuning.defeatSpareHours) * 3600.0;
    for (const u64 id : spared_) {
        if (Npc* npc = npcOf(ctx, id)) {
            npc->spareUntil = spareUntil;
            calmDown(*npc);
        }
    }
    spared_.clear();
    if (taken_.empty()) {
        ctx.interaction.say(
            tender_.empty() ? ctx.texts.get("defeat.woke")
                            : ctx.texts.format("defeat.tended", tender_),
            5.0f);
    } else {
        str list;
        for (const gameplay::ItemStack& stack : taken_) {
            if (!list.empty()) {
                list += ", ";
            }
            list += data::displayNameOf(ctx.forms, stack.item);
            if (stack.count > 1) {
                list += " x" + std::to_string(stack.count);
            }
        }
        ctx.interaction.say(
            ctx.texts.format("defeat.robbed", { robber_, list }), 6.0f);
    }
    taken_.clear();
    enter(Phase::Standing);
}

void PlayerDefeatController::die() {
    LOG_INFO("defeat: the player is dead");
    enter(Phase::Dead);
}

void PlayerDefeatController::steerLook(render::Camera3D& camera,
                                       const gameplay::StatsTuningForm& tuning) {
    if (phase_ != Phase::Finishing || !killer_.is_alive() ||
        !killer_.has<world::Transform>()) {
        return;
    }
    const Vec3 to = killer_.get<world::Transform>().position +
                    Vec3 { 0.0f, kKillerLookHeight, 0.0f } - camera.position;
    const f32 flat = glm::length(Vec2 { to.x, to.z });
    if (flat < 1.0e-3f && std::abs(to.y) < 1.0e-3f) {
        return;
    }
    // Camera3D: yaw 0 looks down -Z, positive yaw turns toward +X.
    const f32 yawTo = std::atan2(to.x, -to.z);
    const f32 pitchTo = std::atan2(to.y, flat);
    if (!lookArmed_) {
        lookFrom_ = { camera.yaw, camera.pitch };
        lookArmed_ = true;
    }
    const f32 t = glm::smoothstep(
        0.0f, 1.0f,
        finishSeconds_ / glm::max(tuning.finishTurnSeconds, 1.0e-3f));
    // The short way round, whatever turns the camera yaw piled up.
    const f32 turn = std::remainder(yawTo - lookFrom_.x, glm::two_pi<f32>());
    camera.yaw = lookFrom_.x + turn * t;
    camera.pitch = glm::mix(lookFrom_.y, pitchTo, t);
}

Vec4 PlayerDefeatController::veil(const gameplay::StatsTuningForm& tuning) const {
    if (phase_ == Phase::AwaitingAid) {
        // Unconscious, the world still runs: a dark veil, not the black.
        constexpr f32 kDazeAlpha = 0.65f;  // hand-tuned
        constexpr f32 kDazeSeconds = 1.0f; // hand-tuned
        return Vec4 { Vec3 { 0.0f },
                      kDazeAlpha * glm::min(aidSeconds_ / kDazeSeconds, 1.0f) };
    }
    if (phase_ != Phase::Dead) {
        return Vec4 { 0.0f };
    }
    constexpr Vec3 kBlood { 0.45f, 0.0f, 0.0f }; // hand-tuned
    constexpr f32 kBloodAlpha = 0.6f;             // hand-tuned
    const f32 red = glm::max(tuning.deathRedSeconds, 1.0e-3f);
    if (deathSeconds_ < red) {
        return Vec4 { kBlood, kBloodAlpha * deathSeconds_ / red };
    }
    const f32 dark = glm::clamp((deathSeconds_ - red) /
                                    glm::max(tuning.deathBlackSeconds, 1.0e-3f),
                                0.0f, 1.0f);
    return Vec4 { glm::mix(kBlood, Vec3 { 0.0f }, dark),
                  glm::mix(kBloodAlpha, 1.0f, dark) };
}

void PlayerDefeatController::onHitTaken(const PlayerDefeatContext& ctx,
                                        const gameplay::Event& event) {
    if (phase_ == Phase::Finishing && event.source == killer_ &&
        event.target == ctx.playerEntity) {
        finishLanded_ = true; // settled in update, outside the strike
        return;
    }
    if (event.source != ctx.playerEntity) {
        return;
    }
    if (Npc* npc = npcOf(ctx, event.target.id())) {
        npc->spareUntil = 0.0;
    }
}

void PlayerDefeatController::reset() {
    enter(Phase::Standing);
    killer_ = ecs::Entity {};
    finishSeconds_ = 0.0f;
    finishLanded_ = false;
    lookArmed_ = false;
    deathSeconds_ = 0.0f;
    aidSeconds_ = 0.0f;
    tender_.clear();
    spared_.clear();
    taken_.clear();
    robber_.clear();
}

} // namespace game
