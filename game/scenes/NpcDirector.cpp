#include "game/scenes/NpcDirector.hpp"

#include "engine/anim/Retarget.hpp"
#include "engine/physics/Physics.hpp"
#include "game/scenes/FootGround.hpp"
#include "game/scenes/NpcMovement.hpp"

#include <cmath>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "engine/render/landscape/TerrainNoise.hpp" // terrain::height (thrown NPCs)

#include "data/forms/CoreForms.hpp"       // data::WeaponForm
#include "data/forms/FormDatabase.hpp"
#include "engine/core/Log.hpp"            // the downed-edge trace
#include "game/SceneSubmit.hpp"           // RenderSnapshot extract
#include "game/WeaponMeshes.hpp"          // the visible sword guid
#include "gameplay/actors/ActorKit.hpp" // lifeStateOf
#include "gameplay/ability/AbilitySystem.hpp"
#include "gameplay/actors/ActorState.hpp" // FollowerState (follow dispatch)
#include "gameplay/ai/ScheduleSystem.hpp" // updateInterruption edges
#include "gameplay/combat/MeleeSwing.hpp"   // Charging holds the clip
#include "gameplay/actors/CharacterTick.hpp"
#include "gameplay/actors/FollowerParty.hpp"       // followerStance
#include "gameplay/actors/FollowerProgression.hpp" // foldAgeModifiers
#include "gameplay/cue/GameplayCues.hpp"        // Cue.* emissions
#include "gameplay/event/EventBus.hpp"
#include "gameplay/inventory/Inventory.hpp" // Equipment (the weapon link)
#include "gameplay/stats/EquipmentStats.hpp" // armor protects NPCs too
#include "gameplay/stats/Damage.hpp"    // CombatState (bleedout clock)
#include "gameplay/stats/GameClock.hpp"
#include "world/ai/Perception.hpp"      // hearing (onNoise)
#include "world/scene/Components.hpp"

namespace game {

const data::WeaponForm* wieldedWeapon(const data::FormDatabase& forms,
                                      ecs::Entity actor,
                                      const data::WeaponForm* fallback) {
    if (!actor.is_alive() || !actor.has<gameplay::Equipment>()) {
        return fallback;
    }
    const core::Guid equipped = actor.get<gameplay::Equipment>().weapon;
    const bool carried =
        equipped.isValid() &&
        (!actor.has<gameplay::Inventory>() ||
         gameplay::itemCount(actor.get<gameplay::Inventory>(), equipped) > 0);
    return carried ? forms.find<data::WeaponForm>(equipped) : nullptr;
}

// The stat-space -> world mapping comes from PlayerFeelTuningForm and the NPC
// gait from NpcTuningForm (§5 moddable): the same scale the player uses.

// [cpp-tuning] — the sword grip correction for the UAL hand_r
// joint. Hand-local: fingers run along +Y,
// the thumb sits on +Z, X pierces the palm. Identity put the blade in
// the FOREARM'S prolongation (along the fingers); +90 degrees about X —
// "the axis through the hand" — stands it up out of the fist on the
// thumb side, where a gripped handle actually exits. Applied to the
// DRAWN sword (extract) and the HIT segment (the combat controller's
// updateSwing) alike: the blade that hits stays the blade you see.
namespace {
const Mat4 kFistAxes = glm::rotate(
    Mat4 { 1.0f }, glm::radians(90.0f), Vec3 { 1.0f, 0.0f, 0.0f });
// A weapon mesh has its origin under the cross guard: the fist closes this
// far below it, on the handle.
const Mat4 kDownTheHandle =
    glm::translate(Mat4 { 1.0f }, Vec3 { 0.0f, 0.055f, 0.0f });
} // namespace
const Mat4 kSwordGrip = kFistAxes * kDownTheHandle;

// [cpp-tuning] — the raised-guard grip (the hand turns
// a little INWARD so the blade lies oblique across the front). An extra
// roll about the fist axis on top of kSwordGrip; drawn while
// npc.blocking (the hit test never runs during a guard).
const Mat4 kSwordGuardGrip =
    kFistAxes *
    glm::rotate(Mat4 { 1.0f }, glm::radians(-40.0f),
                Vec3 { 0.0f, 0.0f, 1.0f }) *
    kDownTheHandle;

void NpcDirector::refreshNpcs(
    rhi::Device& device, const NpcContext& ctx,
    const std::function<void(ecs::Entity, const core::Guid&)>&
        finalizeActorSpawn) {
    spawner_.refreshNpcs(device, ctx, finalizeActorSpawn, npcs_,
                         npcByEntity_, patrolPoints, characterSpot_);
}

Npc* NpcDirector::findNpc(u64 entityId) const {
    const auto it = npcByEntity_.find(entityId);
    return it != npcByEntity_.end() ? it->second : nullptr;
}

void NpcDirector::update(f32 dt, const NpcContext& ctx) {
    const f32 hourOfDay =
        static_cast<f32>(std::fmod(ctx.gameClock.gameHours(), 24.0));
    const f64 gameDt =
        static_cast<f64>(dt) * static_cast<f64>(ctx.gameClock.timescale);
    const gameplay::CharacterTickContext tickCtx { ctx.derivedStats,
                                                   ctx.gameTags,
                                                   ctx.gameTuning,
                                                   &ctx.combatRng };
    // Sneak: a crouched player is HALF the target — sight range, the
    // LOS aim point and the blade capsule all read this one bool.
    bool playerSneaking = false;
    if (ctx.playerEntity.is_alive()) {
        if (const auto sneakTag = ctx.gameTags.find("State.Sneaking")) {
            playerSneaking =
                ctx.playerEntity.get<gameplay::AbilitySystem>().tags.has(
                    *sneakTag);
        }
    }
    for (auto& npcPtr : npcs_) {
        Npc& npc = *npcPtr;
        auto& transform = npc.entity.get_mut<world::Transform>();
        f32 idleDecay = 10.0f;
        // Thrown by an earth bump: the offset over the ground snap falls
        // back under gravity (the movement re-adds it after grounding).
        if (npc.airHeight > 0.0f || npc.airVelocity > 0.0f) {
            npc.airVelocity -= 9.81f * dt;
            npc.airHeight = glm::max(0.0f, npc.airHeight + npc.airVelocity * dt);
            if (npc.airHeight <= 0.0f) {
                npc.airVelocity = 0.0f;
            }
            if (!ctx.interiorMode) {
                transform.position.y =
                    render::terrain::height(ctx.terrainParams,
                                            transform.position.x,
                                            transform.position.z) +
                    npc.airHeight;
            }
        }

        // NPCs run the full character pipeline too (effects, stagger, life
        // state) — that's where State.Dead comes from.
        // Age applies its two < 1 multipliers through the
        // SAME StatModifiers channel the player's equipment uses (§2.9:
        // mods rebuilt from data each tick, nothing persisted, no
        // synthetic effects). Ageless actors keep the empty default.
        // Equipped ARMOR folds in too (the player's
        // LandscapeScene equipMods fold, mirrored) — armor now protects
        // NPCs. Iso note: today's loadouts hand out weapons only, so no
        // existing NPC's numbers move until armor is actually given
        // (applyEquipmentModifiers resolves the four armor slots; the
        // weapon contributes through the damage path, not here).
        gameplay::StatModifiers npcMods;
        if (npc.entity.has<gameplay::Equipment>()) {
            gameplay::applyEquipmentModifiers(
                npc.entity.get<gameplay::Equipment>(), ctx.forms, npcMods);
        }
        if (npc.age > 0.0f) {
            gameplay::foldAgeModifiers(npc.age, ctx.gameTuning, npcMods);
        }
        gameplay::tickCharacter(npc.entity, dt, gameDt, tickCtx, npcMods);
        const gameplay::LifeState life = gameplay::lifeStateOf(npc.entity);
        const bool wasDead = npc.dead;
        npc.dead = life == gameplay::LifeState::Dead;
        // A blow just taken: body and swing hang together for a moment.
        const f32 bodyDt = gameplay::passHitStop(
            npc.entity.get_mut<gameplay::MeleeSwing>(), dt);
        // The live->dead EDGE is the gameplay event — quests
        // (kill tasks) and crime listen on the bus. Reload paths never fire
        // it: refreshNpcs seeds npc.dead from the life state.
        if (npc.dead && !wasDead) {
            ctx.eventBus.dispatch(
                { gameplay::eventKind(gameplay::events::OnDeath),
                  ecs::Entity {}, npc.entity, npc.factionTag });
            if (ctx.cues) { // the fall's LOOK (dust puff by default)
                ctx.cues->emit({ "Cue.Death",
                                 transform.position +
                                     Vec3 { 0.0f, 0.6f, 0.0f },
                                 0.0f });
            }
        }
        // (The corpse is lootable — its Inventory was rolled from the
        // LoadoutEntryForm children at build.)
        if (npc.dead) {
            // The death transition (anim graph, State.Dead gate) plays; the
            // body stays. Despawn: a later slice.
            npc.downed = false; // finished on the ground: a corpse, not a body to tend
            schedule_.releaseFurniture(ctx, npc); // a corpse frees its seat
            npc.attacking = false;   // a death mid-swing cancels it
            npc.weaponDrawn = false; // the club drops with him (visually)
            npc.path.clear();
            npc.speed = 0.0f;
            npc.anim->setParam("speed", 0.0f);
            npc.anim->update(bodyDt, 0.0f);
            poseNpc(npc);
            npc.pendingAnimEvents.clear(); // dead men fire no events
            continue;
        }

        // A DOWNED actor (0 HP — unconscious, docs/STATS.md §4) is out
        // of the fight but not dead; his death / wake clocks run in the
        // character tick (gameplay::tickUnconscious). The downed EDGE
        // (the dead-edge idiom above) announces it on the bus. The anim
        // graph lays him down on State.Downed and plays the get-up once
        // it drops; the waking stagger holds him while it plays.
        const bool wasDowned = npc.downed;
        npc.downed = gameplay::isDown(life);
        if (npc.downed && !wasDowned) {
            npc.combatTarget = ecs::Entity {};
            ctx.eventBus.dispatch(
                { gameplay::eventKind(gameplay::events::OnDowned),
                  ecs::Entity {}, npc.entity, npc.factionTag });
            LOG_INFO("{} is DOWN (unconscious)", npc.editorId);
        }
        if (npc.downed) {
            if (npc.tendTarget.id() != 0) {
                schedule_.stopTending(ctx, npc);
            }
            schedule_.releaseFurniture(ctx, npc);
            npc.attacking = false;
            npc.weaponDrawn = false;
            npc.blocking = false;
            npc.combatMove.reset();
            npc.sitting = false;
            npc.path.clear();
            npc.speed = 0.0f;
            npc.anim->setParam("speed", 0.0f);
            npc.anim->update(bodyDt, 0.0f);
            poseNpc(npc);
            npc.pendingAnimEvents.clear();
            continue;
        }

        // The NPC fights with the weapon it EQUIPPED (the loadout equips
        // the first weapon it rolled — the inventory link): stats, reach,
        // timings AND the drawn model all come from this one form.
        const data::WeaponForm* wielded =
            wieldedWeapon(ctx.forms, npc.entity, ctx.banditWeapon);
        npc.bareHanded = wielded == nullptr;
        const data::WeaponForm* npcWeapon =
            wielded ? wielded : ctx.fistsWeapon;
        const WeaponVisual visual =
            npcWeapon ? weaponVisual(*npcWeapon) : WeaponVisual {};
        npc.weaponModel = visual.model;
        npc.weaponMaterial = visual.material;

        // Perception -> decision -> move lives in the combat
        // controller; true = combat overrode the schedule this frame.
        const bool inCombat = combat_.update(dt, ctx, npc, npcWeapon,
                                             playerSneaking, schedule_,
                                             npcByEntity_);

        if (!inCombat) {
            npc.blocking = false; // The fight is over, lower the guard
            npc.combatMove.reset(); // the intent trace re-logs next fight
        }
        // Drawn while fighting, back on the belt when it calms down —
        // extract reads this (the sim decides, the renderer shows).
        npc.weaponDrawn = inCombat;
        // An ACTIVE follower overrides his schedule with the
        // follow package (combat still wins the frame). Non-followers keep
        // the exact prior dispatch (iso-behavior). The Stay
        // stance HOLDS him instead — active, standing at his spot; his
        // schedule takes over only on a DISMISS (v1 sandbox statement:
        // the home schedules are the town life of dismissed followers).
        bool following = false;
        bool staying = false;
        if (npc.entity.has<gameplay::FollowerState>()) {
            const auto& followerState =
                npc.entity.get<gameplay::FollowerState>();
            if (followerState.followerActive) {
                staying = gameplay::followerStance(followerState) ==
                          gameplay::FollowerStance::Stay;
                following = !staying;
            }
        }
        // Interruption/reprise: combat
        // and an OPEN dialogue override the schedule; the pure edge
        // detector stands the walker's state up on entry (drop the stale
        // path — combat already frees the seat where it must) and forces
        // an immediate re-evaluation on exit, so a fight spanning a
        // 10-min slot boundary resumes on the CURRENT entry.
        const bool inDialogue = ctx.dialoguePartner.is_alive() &&
                                ctx.dialoguePartner == npc.entity;
        // The fire (E3): a peaceful actor near burning ground runs from
        // it before anything on his schedule; a seat is left behind.
        const bool fleeingFire =
            !inCombat && !inDialogue && steerFromFire(ctx, npc, dt);
        if (fleeingFire && (npc.sitting || npc.furnitureClaimed)) {
            schedule_.releaseFurniture(ctx, npc);
        }
        switch (gameplay::updateInterruption(
            npc.scheduleInterrupted, inCombat || inDialogue || fleeingFire)) {
        case gameplay::ScheduleSignal::Interrupted:
            npc.path.clear();
            npc.pathIndex = 0;
            break;
        case gameplay::ScheduleSignal::Resumed:
            schedule_.resume(npc);
            break;
        case gameplay::ScheduleSignal::None:
            break;
        }
        // Anything but the follow breaks off a tending follower.
        if (npc.tendTarget.id() != 0 &&
            (inCombat || inDialogue || fleeingFire || !following)) {
            schedule_.stopTending(ctx, npc);
        }
        if (inCombat) {
            // combat overrode the schedule this frame
        } else if (inDialogue) {
            // held still while the player talks to him (seated stays
            // seated — only the walking stops)
        } else if (fleeingFire) {
            // running from the flames (steered above)
        } else if (staying) {
            // stand where ordered (no follow, no schedule)
        } else if (following && schedule_.tendAlly(dt, ctx, npc, npcs_)) {
            // on his way to an unconscious ally, or kneeling by him
        } else if (following) {
            schedule_.followPlayer(dt, ctx, npc);
        } else if (npc.schedule.isValid()) {
            // --- Schedule-driven day ---
            schedule_.update(dt, ctx, npc, hourOfDay, idleDecay);
        } else if (patrolPoints.size() >= 2) {
            // --- Legacy patrol fallback ---
            schedule_.patrol(dt, ctx, npc, patrolPoints);
        }
        pushNpcByWind(ctx, npc, dt); // the gusts (E4) shove him too
        applyNpcShove(ctx, npc, dt); // and the water jet's lumps
        // Standing = no path AND no direct steering this frame (strafe
        // and flee move pathless — their run must reach the anim).
        npc.speed -= npc.speed * (1.0f - std::exp(-idleDecay * dt)) *
                     (npc.pathIndex >= npc.path.size() && !npc.steered
                          ? 1.0f
                          : 0.0f);
        npc.steered = false; // consumed — re-armed by the next steer

        // Anim: real speed feeds the param (transitions) AND the
        // referenceSpeed sync (anti-foot-sliding).
        npc.anim->setParam("speed", npc.speed);
        // A charging heavy holds the attack clip where the windup left
        // it (blade raised) until the release.
        const bool charging =
            npc.entity.get<gameplay::MeleeSwing>().phase ==
            gameplay::SwingPhase::Charging;
        npc.anim->update(charging ? 0.0f : bodyDt, npc.speed);
        // Feet on the ground are seen from near only.
        constexpr f32 kFeetSeen = 18.0f;  // m
        constexpr f32 kFeetWhole = 13.0f; // m
        const f32 away =
            ctx.player && npc.airHeight <= 0.0f
                ? glm::length(ctx.player->position() - transform.position)
                : kFeetSeen;
        poseNpc(npc, bodyDt, away < kFeetSeen ? ctx.physics : nullptr,
                1.0f - glm::smoothstep(kFeetWhole, kFeetSeen, away));

        // The swing machine + the blade-touch hit + the guard
        // roll/mirror — after the pose evaluation (the hit segment
        // follows the hand joint through this frame's pose). : the
        // map resolves an NPC defender (combat target) back to its record.
        combat_.updateSwing(bodyDt, ctx, npc, npcWeapon, playerSneaking,
                            npcByEntity_);

        // Drain the anim events the sink buffered onto
        // the bus — ONE kind ("AnimEvent"), the clip's name in `name`;
        // hit windows (routed above) and footsteps filter on it.
        for (str& name : npc.pendingAnimEvents) {
            gameplay::Event event;
            event.kind = gameplay::eventKind(gameplay::events::AnimEvent);
            event.source = npc.entity;
            event.name = std::move(name);
            ctx.eventBus.dispatch(event);
        }
        npc.pendingAnimEvents.clear();
    }
}

void poseNpc(Npc& npc, f32 dt, const phys::PhysicsWorld* physics, f32 share) {
    anim::bindPose(npc.rig->skeleton, npc.pose);
    npc.anim->evaluate(npc.pose);
    if (npc.clipSkeleton) {
        anim::rescaleHips(npc.pose, npc.hipsJoint, *npc.clipSkeleton,
                          npc.rig->skeleton);
    }
    if (!physics) {
        npc.feet.reset();
    } else {
        const anim::Skeleton& skeleton = npc.rig->skeleton;
        if (!npc.feetBound) {
            npc.feetBound = true;
            npc.feet.bind(skeleton);
        }
        if (npc.feet.ready()) {
            anim::FootPlanter::Stance stance;
            stance.hips = npc.hipsJoint >= 0 ? npc.hipsJoint
                                             : skeleton.findJoint("pelvis");
            stance.stride = npc.anim->stride();
            stance.weight = npc.anim->planted() * share;
            const auto& transform = npc.entity.get<world::Transform>();
            const Mat4 world =
                glm::translate(Mat4 { 1.0f }, transform.position) *
                glm::mat4_cast(transform.rotation);
            npc.feet.apply(
                skeleton, npc.pose, stance,
                groundUnderFeet(*physics, world, transform.position.y,
                                npc.feet.feet(skeleton, npc.pose, stance)),
                dt);
        }
    }
    anim::skinMatrices(npc.rig->skeleton, npc.pose, npc.palette);
}

std::optional<Mat4> npcWeaponSocket(const Npc& npc, vector<Mat4>& scratch) {
    if (npc.handJoint < 0 || !npc.rig) {
        return std::nullopt;
    }
    const auto& transform = npc.entity.get<world::Transform>();
    anim::modelMatrices(npc.rig->skeleton, npc.pose, scratch);
    return glm::translate(Mat4 { 1.0f }, transform.position) *
           glm::mat4_cast(transform.rotation) *
           scratch[static_cast<size_t>(npc.handJoint)] * npc.handFrame *
           (npc.blocking ? kSwordGuardGrip : kSwordGrip);
}

void NpcDirector::extract(RenderSnapshot& out) const {
    for (const auto& npcPtr : npcs_) {
        const Npc& npc = *npcPtr;
        if (npc.vertices.id == 0 || !npc.entity.is_alive()) {
            continue;
        }
        const auto& transform = npc.entity.get<world::Transform>();
        const Mat4 world =
            glm::translate(Mat4 { 1.0f }, transform.position) *
            glm::mat4_cast(transform.rotation);
        out.skinned.push_back({ npc.entity.id(), world, npc.tint,
                                npc.vertices, npc.indices, npc.indexCount,
                                npc.palette, npc.parts });
        // A fighting NPC carries its EQUIPPED weapon in
        // hand_r — the very blade the hit test follows (blade-touch
        // combat). Drawn only while the sim says so (weaponDrawn);
        // kSwordGrip stands it up out of the fist; a raised guard turns
        // it oblique across the front. Bare hands draw nothing.
        if (npc.weaponDrawn && !npc.dead && !npc.bareHanded) {
            if (const auto socket = npcWeaponSocket(npc, jointScratch)) {
                out.meshes.push_back(
                    { npc.weaponModel.isValid() ? npc.weaponModel
                                                : swordMeshGuid(),
                      npc.weaponMaterial, *socket });
            }
        }
    }
}

void NpcDirector::onNoise(const Vec3& position, f32 loudness) {
    // Hearing: every living perceiver within ITS hearing radius turns
    // toward the noise (Calm -> Suspicious; searches re-aim; Alert
    // ignores it). Dispatchers: player footsteps and combat cues (C4b).
    // Deliberately NOT a SpatialIndex query: the radius is per-
    // PERCEIVER (hearingRadius x loudness), so one shared-radius query
    // can't answer it — the plain sweep stays until NPC counts bite.
    for (auto& npcPtr : npcs_) {
        Npc& npc = *npcPtr;
        if (npc.dead || !npc.entity.is_alive() ||
            !npc.entity.has<world::Perception>()) {
            continue;
        }
        world::hearNoise(npc.entity.get_mut<world::Perception>(),
                         npc.entity.get<world::Transform>().position,
                         position, loudness);
    }
}

void NpcDirector::teardown(rhi::Device& device) {
    for (auto& npc : npcs_) {
        spawner_.destroyNpc(device, *npc);
    }
    npcs_.clear();
    npcByEntity_.clear();
    patrolPoints.clear();
    spawner_.clearRigs();
}

} // namespace game
