#include "game/scenes/ProjectileDirector.hpp"

#include <algorithm>
#include <cmath>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include "engine/core/Log.hpp"
#include "engine/physics/Physics.hpp"
#include "game/SceneSubmit.hpp"
#include "game/WeaponMeshes.hpp" // arrowMeshGuid
#include "game/scenes/NpcDirector.hpp" // Npc
#include "gameplay/ability/AbilitySystem.hpp"
#include "gameplay/combat/Combat.hpp"      // downedOrDead
#include "gameplay/combat/MeleeStrike.hpp" // resolveStrikeDamage
#include "gameplay/combat/MeleeSwing.hpp"  // segmentHitsActor
#include "gameplay/cue/GameplayCues.hpp"
#include "gameplay/event/EventBus.hpp"
#include "gameplay/inventory/Inventory.hpp" // arrow pickup
#include "gameplay/stats/CoreAttributes.hpp"
#include "gameplay/stats/EquipmentStats.hpp" // applyHeadshot
#include "world/ai/Perception.hpp" // sneak shot: unaware gate
#include "world/scene/Components.hpp"

namespace game {

namespace {

// The one damage application for whatever the arrow found — the shared
// strike tail (damage -> events -> cue); arrows skip the guard stage.
void strike(const ProjectileContext& ctx, ecs::Entity target,
            const gameplay::Projectile& arrow, const Vec3& at,
            bool headshot) {
    gameplay::StatBlock defender {
        target.get_mut<gameplay::CoreAttributes>(),
        target.get_mut<gameplay::AttributeSet>(),
        target.get_mut<gameplay::AbilitySystem>(),
        target.get_mut<gameplay::CombatState>()
    };
    const gameplay::StrikeContext strikeCtx {
        ctx.gameTags, ctx.derivedStats, ctx.statsTuning, &ctx.eventBus,
        ctx.cues, ctx.combatRng
    };
    // Resolve the shooter back to a LIVE entity so the OnHitTaken
    // this dispatches carries a real source — the follower aggro table
    // listens on it. The payload stays captured at fire time; a
    // long-gone shooter degrades to the old empty source.
    ecs::Entity shooter {};
    if (arrow.shooter != 0) {
        if (ctx.playerEntity.is_alive() &&
            ctx.playerEntity.id() == arrow.shooter) {
            shooter = ctx.playerEntity;
        } else {
            for (const auto& npcPtr : ctx.npcs) {
                if (npcPtr->entity.id() == arrow.shooter &&
                    npcPtr->entity.is_alive()) {
                    shooter = npcPtr->entity;
                    break;
                }
            }
        }
    }
    // Sneak attack: same rule as the blade — a
    // State.Sneaking shooter hitting a target whose Perception never left
    // Calm multiplies the payload (arrows skip the guard stage, so the
    // multiplier applies here rather than in resolveMeleeStrike).
    gameplay::DamageEvent payload = arrow.payload;
    if (shooter.is_alive() && target.has<world::Perception>() &&
        world::awareState(target.get<world::Perception>()) ==
            world::AwareState::Calm &&
        shooter.has<gameplay::AbilitySystem>()) {
        if (const auto sneaking = ctx.gameTags.find("State.Sneaking");
            sneaking &&
            shooter.get<gameplay::AbilitySystem>().tags.has(*sneaking)) {
            for (gameplay::DamageChannel& channel : payload.channels) {
                channel.amount *= ctx.statsTuning.sneakAttackMultiplier;
            }
            payload.postureAmount *= ctx.statsTuning.sneakAttackMultiplier;
            LOG_INFO("SNEAK SHOT — x{:.1f}",
                     ctx.statsTuning.sneakAttackMultiplier);
        }
    }
    // A headshot multiplies the damage by the shooter's critical
    // multiplier — mitigated as usual, no execution (docs/STATS.md §4).
    if (headshot) {
        gameplay::applyHeadshot(payload);
    }
    const gameplay::DamageResult result = gameplay::resolveStrikeDamage(
        defender, shooter, target, payload, at, strikeCtx);
    LOG_INFO("arrow hits for {:.0f}{}", result.healthDamage,
             headshot ? " — HEADSHOT!" : "");
}

} // namespace

void ProjectileDirector::update(f32 dt, const ProjectileContext& ctx) {
    for (gameplay::Projectile& arrow : projectiles) {
        const Vec3 from = gameplay::stepProjectile(arrow, dt);
        if (arrow.planted) {
            // Walking over a planted arrow returns its ammo item to
            // the bag — anyone's arrow (an archer's misses are loot).
            if (arrow.ammoItem.isValid() && ctx.player &&
                ctx.playerEntity.is_alive() &&
                ctx.playerEntity.has<gameplay::Inventory>()) {
                const Vec3 gap = arrow.position - ctx.player->position();
                const f32 reach = ctx.statsTuning.arrowPickupRadius;
                if (glm::dot(gap, gap) < reach * reach) {
                    gameplay::addItem(
                        ctx.playerEntity.get_mut<gameplay::Inventory>(),
                        arrow.ammoItem, 1);
                    arrow.plantedTtl = 0.0f; // picked: gone this frame
                    LOG_INFO("arrow recovered");
                }
            }
            continue;
        }
        const Vec3 sweep = arrow.position - from;
        const f32 sweepLen = glm::length(sweep);
        if (sweepLen < 1e-5f) {
            continue;
        }
        const Vec3 dir = sweep / sweepLen;

        // TODO(P1): actor-first + first-in-iteration is a known
        // correctness compromise — an arrow should bury in a wall
        // between shooter and NPC (world hit in the same step loses to
        // the actor hit), and among several actors on the sweep the
        // first in list order wins over the closest.
        // Actors: analytic capsules (outside the broadphase).
        bool consumed = false;
        for (const auto& npcPtr : ctx.npcs) {
            const Npc& npc = *npcPtr;
            if (npc.dead || !npc.entity.is_alive() ||
                npc.entity.id() == arrow.shooter) {
                continue;
            }
            const Vec3 feet = npc.entity.get<world::Transform>().position;
            if (gameplay::segmentHitsActor(from, arrow.position, feet)) {
                strike(ctx, npc.entity, arrow, arrow.position,
                       gameplay::segmentHitsHead(from, arrow.position, feet));
                consumed = true;
                break;
            }
        }
        // The player is a target too (NPC archers) — god mode excluded;
        // a crouched player is half the target.
        // A defeated player lies out of the fight: his fate is the
        // enemies' roll (docs/STATS.md §4), not a stray arrow's.
        if (!consumed && ctx.player && ctx.playerEntity.is_alive() &&
            ctx.playerEntity.id() != arrow.shooter && !ctx.godMode &&
            !gameplay::downedOrDead(
                ctx.playerEntity.get<gameplay::AbilitySystem>(),
                ctx.gameTags)) {
            if (gameplay::segmentHitsActor(from, arrow.position,
                                           ctx.player->position(),
                                           ctx.player->isCrouched())) {
                strike(ctx, ctx.playerEntity, arrow, arrow.position,
                       gameplay::segmentHitsHead(from, arrow.position,
                                                 ctx.player->position(),
                                                 ctx.player->isCrouched()));
                consumed = true;
            }
        }
        if (consumed) {
            arrow.ttl = 0.0f; // the sweep below removes it
            continue;
        }
        if (ctx.physics) {
            const phys::RayHit hit =
                ctx.physics->rayCast(from, dir, sweepLen);
            if (hit.hit) {
                // Planted: the mesh stays where it struck, nose in.
                arrow.position = hit.position;
                arrow.planted = true;
            }
        }
    }
    projectiles.erase(
        std::remove_if(projectiles.begin(), projectiles.end(),
                       [](const gameplay::Projectile& arrow) {
                           return gameplay::projectileExpired(arrow);
                       }),
        projectiles.end());
}

void ProjectileDirector::extract(RenderSnapshot& out) const {
    for (const gameplay::Projectile& arrow : projectiles) {
        // Orient the +Y mesh along the flight (planted: the last one).
        const Vec3 dir = glm::dot(arrow.velocity, arrow.velocity) > 1e-6f
                             ? glm::normalize(arrow.velocity)
                             : Vec3 { 0.0f, 1.0f, 0.0f };
        const Vec3 up { 0.0f, 1.0f, 0.0f };
        Quat rotation { 1.0f, 0.0f, 0.0f, 0.0f };
        const f32 cosA = glm::clamp(glm::dot(up, dir), -1.0f, 1.0f);
        if (cosA < 0.9999f) {
            const Vec3 axis =
                cosA > -0.9999f
                    ? glm::normalize(glm::cross(up, dir))
                    : Vec3 { 1.0f, 0.0f, 0.0f }; // straight down
            rotation = glm::angleAxis(std::acos(cosA), axis);
        }
        // The nock trails: shift back so the TIP sits at `position`.
        const Vec3 base = arrow.position - dir * 0.55f;
        out.meshes.push_back({ arrowMeshGuid(), core::Guid {},
                               glm::translate(Mat4 { 1.0f }, base) *
                                   glm::mat4_cast(rotation) });
    }
}

} // namespace game
