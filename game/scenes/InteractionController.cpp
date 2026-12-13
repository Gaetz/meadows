#include "game/scenes/InteractionController.hpp"

#include <cmath>

#include <glm/glm.hpp>

#include "data/forms/CoreForms.hpp"   // data::ActorForm
#include "data/forms/FormDatabase.hpp"
#include "data/forms/LocForms.hpp"
#include "engine/core/Log.hpp"
#include "engine/physics/Physics.hpp"
#include "engine/platform/Input.hpp"
#include "game/SaveGame.hpp" // PendingSaveLayer
#include "game/scenes/NpcDirector.hpp" // Npc (dead-actor check)
#include "data/forms/FormQuery.hpp"        // displayNameOf
#include "gameplay/ability/AbilitySystem.hpp"
#include "gameplay/ability/Tags.hpp"       // Downed, Dead, Stabilized
#include "gameplay/actors/ActorState.hpp" // FollowerState (gear access)
#include "gameplay/event/EventBus.hpp"     // gameplay::Event
#include "gameplay/stats/CoreAttributes.hpp"
#include "gameplay/interaction/FurnitureForms.hpp"
#include "gameplay/inventory/Inventory.hpp"
#include "gameplay/stats/Damage.hpp" // gameplay::CombatState
#include "gameplay/stats/GameClock.hpp"
#include "gameplay/stats/Rest.hpp"
#include "gameplay/stats/StatsTuning.hpp"
#include "gameplay/stats/Survival.hpp"
#include "world/ai/Perception.hpp" // the pickpocket's unaware victim

namespace game {

namespace {

// The prompted actor's authored follower identity — any
// actor you COULD recruit exposes his gear ([F]), not just an active
// party member (followerCategory != "" — the identity check, the
// FollowerController::followerActorForm resolution mirrored). Null for
// non-followers and non-actors.
const data::ActorForm* followerActor(const InteractionContext& ctx,
                                     ecs::Entity entity) {
    if (!entity.is_alive() || !entity.has<world::RefId>() ||
        !entity.has<gameplay::FollowerState>()) {
        return nullptr;
    }
    const auto& refId = entity.get<world::RefId>();
    const data::Form* base = ctx.forms.get(refId.base);
    const reflect::TypeInfo* type = ctx.forms.typeOf(refId.base);
    if (!base || !type || !type->isA(data::ActorForm::staticTypeInfo().id)) {
        return nullptr;
    }
    const auto* actor = static_cast<const data::ActorForm*>(base);
    return actor->followerCategory.empty() ? nullptr : actor;
}

// The body holds this tag (an AbilitySystem tag by name).
bool bodyHolds(const InteractionContext& ctx, ecs::Entity body,
               std::string_view name) {
    if (!ctx.gameTags || !body.is_alive() ||
        !body.has<gameplay::AbilitySystem>()) {
        return false;
    }
    const auto tag = ctx.gameTags->find(name);
    return tag && body.get<gameplay::AbilitySystem>().tags.has(*tag);
}

// An active follower: the player's blade spares him on the ground, and so
// does the finishing blow.
bool activeFollower(ecs::Entity entity) {
    return entity.is_alive() && entity.has<gameplay::FollowerState>() &&
           entity.get<gameplay::FollowerState>().followerActive;
}

// Crouched, the player may pick this actor's pocket: a living, conscious,
// peaceful actor who is not his follower and suspects nothing yet.
bool pocketable(const InteractionContext& ctx, ecs::Entity entity) {
    if (!ctx.gameTags || !ctx.pickpocket ||
        !bodyHolds(ctx, ctx.playerEntity, gameplay::tags::Sneaking) ||
        activeFollower(entity) || !entity.has<gameplay::Inventory>()) {
        return false;
    }
    for (const auto& npc : ctx.npcs) {
        if (npc->entity != entity) {
            continue;
        }
        if (npc->dead || npc->downed || npc->hostile || npc->weaponDrawn) {
            return false;
        }
        if (entity.has<world::Perception>()) {
            const auto state = static_cast<world::AwareState>(
                entity.get<world::Perception>().state);
            return state == world::AwareState::Calm ||
                   state == world::AwareState::Suspicious;
        }
        return true;
    }
    return false;
}

// The base form as furniture; null when the handle is not a FurnitureForm.
const gameplay::FurnitureForm* furnitureOf(const InteractionContext& ctx,
                                           const data::FormHandle& base) {
    const reflect::TypeInfo* type = ctx.forms.typeOf(base);
    if (!type ||
        !type->isA(gameplay::FurnitureForm::staticTypeInfo().id)) {
        return nullptr;
    }
    return static_cast<const gameplay::FurnitureForm*>(ctx.forms.get(base));
}

// The interaction the base form offers (gameplay::furnitureInteraction);
// Use for anything that is not a FurnitureForm.
gameplay::FurnitureInteraction furnitureInteractionOf(
    const InteractionContext& ctx, const data::FormHandle& base) {
    const gameplay::FurnitureForm* furniture = furnitureOf(ctx, base);
    return furniture ? gameplay::furnitureInteraction(*furniture)
                     : gameplay::FurnitureInteraction::Use;
}

} // namespace

// --- Doors & worldspace travel ---------------------------------------------------

void InteractionController::update(f32 dt, const InteractionContext& ctx) {
    promptEntity = ecs::Entity {};
    promptKind = PromptKind::None;
    actionProgress_ = -1.0f;
    if (talkTimer > 0.0f) {
        talkTimer -= dt;
    }
    // On his knees, the player has his hands full: no prompt meanwhile.
    const bool kneelingNow = updateKneel(dt, ctx);
    if (fadeDirection == 0 && ctx.playMode && ctx.player && !kneelingNow) {
        // Aim test: nearest interactable within reach, roughly in front
        // of the eye. One scorer for every kind. The base reach and
        // the eye height are §5-tunable; the per-kind reach RATIOS stay
        // [cpp-tuning] (they encode relative ergonomics, not feel).
        const f32 reach = ctx.statsTuning.interactionRange;
        const Vec3 eye = ctx.player->position() +
                         Vec3 { 0.0f, ctx.statsTuning.eyeHeight, 0.0f };
        const Vec3 forward = ctx.cameraForward;
        f32 bestScore = 0.55f; // minimum facing alignment
        const auto consider = [&](flecs::entity e, const Vec3& position,
                                  PromptKind kind, f32 reach) {
            const Vec3 to = position + Vec3 { 0.0f, 1.1f, 0.0f } - eye;
            const f32 distance = glm::length(to);
            if (distance > reach || distance < 1e-3f) {
                return;
            }
            const f32 facing = glm::dot(to / distance, forward);
            if (facing > bestScore) {
                bestScore = facing;
                promptEntity = ecs::Entity { e };
                promptKind = kind;
            }
        };
        ctx.doorQuery.each([&](flecs::entity e,
                               const world::Transform& transform,
                               const world::DoorTarget&) {
            consider(e, transform.position, PromptKind::Door, reach);
        });
        ctx.interactQuery.each([&](flecs::entity e,
                                   const world::Transform& transform,
                                   const world::RefId& refId) {
                const ecs::Entity entity { e };
                if (entity.has<world::ItemMarker>()) {
                    consider(e, transform.position, PromptKind::Item,
                             reach * (2.4f / 3.0f));
                } else if (entity.has<world::ActorMarker>() &&
                           entity != ctx.playerEntity) {
                    // A dead actor is searched, not talked to; an
                    // unconscious one offers the body actions.
                    bool isDead = false;
                    bool isDowned = false;
                    for (const auto& npc : ctx.npcs) {
                        if (npc->entity == entity) {
                            isDead = npc->dead;
                            isDowned = npc->downed;
                            break;
                        }
                    }
                    consider(e, transform.position,
                             isDowned ? PromptKind::Unconscious
                             : isDead ? PromptKind::Corpse
                                      : PromptKind::Actor,
                             reach * (2.8f / 3.0f));
                } else if (entity.has<world::FurnitureMarker>()) {
                    // The furniture's interaction picks the prompt: a
                    // grave prompts homage, a mount the ride, a container
                    // the loot, a lever the pull — only Use takes the
                    // rest/screen path.
                    PromptKind kind = PromptKind::Furniture;
                    switch (furnitureInteractionOf(ctx, refId.base)) {
                    case gameplay::FurnitureInteraction::Grave:
                        kind = PromptKind::Grave;
                        break;
                    case gameplay::FurnitureInteraction::Mount:
                        kind = PromptKind::Mount;
                        break;
                    case gameplay::FurnitureInteraction::Container:
                        kind = PromptKind::Container;
                        break;
                    case gameplay::FurnitureInteraction::Lever:
                        kind = PromptKind::Lever;
                        break;
                    case gameplay::FurnitureInteraction::Use:
                    case gameplay::FurnitureInteraction::Count:
                        break;
                    }
                    consider(e, transform.position, kind,
                             reach * (2.4f / 3.0f));
                }
            });

        // The prompt label from the base form's displayName (reflection).
        promptLabel_.clear();
        if (promptEntity.is_alive()) {
            str name;
            const auto& ref = promptEntity.get<world::RefId>();
            if (const data::Form* base = ctx.forms.get(ref.base)) {
                if (const reflect::TypeInfo* type =
                        ctx.forms.typeOf(ref.base)) {
                    if (const reflect::FieldInfo* field =
                            type->findField("displayName");
                        field && field->kind == reflect::FieldKind::Str) {
                        name = std::get<str>(field->get(base));
                    }
                }
            }
            // Per-kind template ("[E] Prendre {}") + generic-name
            // fallback, both LocStringForm data — languages and mods
            // retune every label without a recompile.
            const auto label = [&](const char* tpl, const char* generic) {
                return ctx.texts.format(
                    tpl, name.empty() ? ctx.texts.get(generic) : name);
            };
            switch (promptKind) {
            case PromptKind::Door:
                promptLabel_ = label("prompt.door", "prompt.door.name");
                break;
            case PromptKind::Item:
                promptLabel_ = label("prompt.take", "prompt.take.name");
                break;
            case PromptKind::Actor:
                if (pocketable(ctx, promptEntity)) {
                    promptLabel_ =
                        label("prompt.pickpocket", "prompt.talk.name");
                    break;
                }
                promptLabel_ = label("prompt.talk", "prompt.talk.name");
                // A LIVING follower actor also offers his gear on the
                // alternate action — the hint rides the same label (least
                // invasive: one suffix key, loc'd like the rest).
                if (followerActor(ctx, promptEntity)) {
                    promptLabel_ += ctx.texts.get("prompt.gear");
                }
                break;
            case PromptKind::Corpse:
                promptLabel_ = label("prompt.search", "prompt.search.name");
                // A dead FOLLOWER's corpse offers the burial on the
                // alternate action (the gear-suffix idiom).
                if (followerActor(ctx, promptEntity)) {
                    promptLabel_ += ctx.texts.get("prompt.bury");
                }
                break;
            case PromptKind::Furniture:
                promptLabel_ = label("prompt.use", "prompt.use.name");
                break;
            case PromptKind::Unconscious:
                // "[E] Stabiliser {} — [F maintenu] Achever"; once
                // stabilized, only his name. Shift shows its own layer.
                if (ctx.actions->down(ctx.input, InputAction::SprintDodge)) {
                    promptLabel_ =
                        label("prompt.searchBody", "prompt.body.name");
                } else {
                    promptLabel_ =
                        bodyHolds(ctx, promptEntity, gameplay::tags::Stabilized)
                            ? label("prompt.stabilized", "prompt.body.name")
                            : label("prompt.stabilize", "prompt.body.name");
                    if (ctx.playerArmed && !activeFollower(promptEntity)) {
                        promptLabel_ += ctx.texts.get("prompt.finishHold");
                    }
                }
                break;
            case PromptKind::Grave: // "[E] Pay respects — [F] Deposit"
                promptLabel_ = label("prompt.homage", "prompt.homage.name");
                promptLabel_ += ctx.texts.get("prompt.grave");
                break;
            case PromptKind::Mount: // "[E] Monter {}"
                promptLabel_ = label("prompt.mount", "prompt.mount.name");
                break;
            case PromptKind::Container: // "[E] Fouiller {}"
                promptLabel_ = label("prompt.search", "prompt.search.name");
                break;
            case PromptKind::Lever: // "[E] Utiliser {}"
                promptLabel_ = label("prompt.use", "prompt.use.name");
                break;
            default:
                break;
            }
        }

        if (promptEntity.is_alive() &&
            ctx.actions->pressed(ctx.input, InputAction::Interact)) {
            switch (promptKind) {
            case PromptKind::Door:
                pendingTravel =
                    promptEntity.get<world::DoorTarget>().targetReference;
                fadeDirection = 1;
                break;
            case PromptKind::Item: {
                // Into the inventory; the entity leaves the world and the
                // PENDING layer remembers: the reference
                // stays disabled when its cell reloads, and the disk save
                // flushes enabled = false.
                const auto& ref = promptEntity.get<world::RefId>();
                if (const data::Form* base = ctx.forms.get(ref.base)) {
                    if (!ctx.playerEntity.has<gameplay::Inventory>()) {
                        ctx.playerEntity.set<gameplay::Inventory>({});
                    }
                    gameplay::addItem(
                        ctx.playerEntity.get_mut<gameplay::Inventory>(),
                        base->id, 1);
                    LOG_INFO("Taken: {}", base->editorId);
                }
                if (ref.referenceId.isValid()) {
                    ctx.pendingSave.disableReference(ref.referenceId,
                                                     ctx.forms,
                                                     promptEntity);
                }
                promptEntity.destruct();
                promptEntity = ecs::Entity {};
                break;
            }
            case PromptKind::Actor: {
                if (pocketable(ctx, promptEntity)) {
                    ctx.pickpocket(promptEntity); // crouched: his pockets
                    break;
                }
                // Actors with a DialogueForm talk for real; the rest
                // keep the placeholder line.
                const auto& ref = promptEntity.get<world::RefId>();
                const data::Form* base = ctx.forms.get(ref.base);
                const reflect::TypeInfo* type = ctx.forms.typeOf(ref.base);
                const auto* actor =
                    base && type &&
                            type->isA(data::ActorForm::staticTypeInfo().id)
                        ? static_cast<const data::ActorForm*>(base)
                        : nullptr;
                if (actor && actor->dialogue.isValid()) {
                    // The partner becomes the vendor for barter.
                    ctx.openDialogue(promptEntity, actor->dialogue);
                } else {
                    say(ctx.texts.get("talk.greeting"), 4.0f);
                }
                break;
            }
            case PromptKind::Corpse:
                ctx.openContainer(promptEntity);
                break;
            case PromptKind::Unconscious:
                if (ctx.actions->down(ctx.input, InputAction::SprintDodge)) {
                    if (ctx.openContainer) {
                        ctx.openContainer(promptEntity); // Shift+[E] search
                    }
                } else if (!bodyHolds(ctx, promptEntity,
                                      gameplay::tags::Stabilized)) {
                    kneelTarget_ = promptEntity; // down on his knees
                    kneelSeconds_ = 0.0f;
                }
                break;
            case PromptKind::Grave: // [E] = the homage, NOT the loot
                if (ctx.homage) {
                    ctx.homage(promptEntity);
                }
                break;
            case PromptKind::Mount: // The scene hands over the frame
                if (ctx.mountRide) {
                    ctx.mountRide(promptEntity);
                    promptEntity = ecs::Entity {};
                    promptKind = PromptKind::None;
                }
                break;
            case PromptKind::Container:
                if (ctx.openChest) {
                    ctx.openChest(promptEntity);
                }
                break;
            case PromptKind::Lever:
                if (ctx.pullLever) {
                    ctx.pullLever(promptEntity);
                }
                break;
            case PromptKind::Furniture: {
                // The furniture's rest hours (beds sleep, seats nap —
                // gameplay::furnitureRestHours) run through
                // gameplay::sleep() at the black of the fade.
                // A WORKSTATION opens its UI screen instead
                // (FurnitureForm.screen — crafting tables are furniture +
                // a screen).
                // (The follower [F] gear access lives after this switch —
                // the alternate action, same prompt scan.)
                const auto& ref = promptEntity.get<world::RefId>();
                f32 hours = 1.0f;
                str screen;
                if (const gameplay::FurnitureForm* furniture =
                        furnitureOf(ctx, ref.base)) {
                    hours = gameplay::furnitureRestHours(*furniture);
                    screen = furniture->screen;
                }
                if (screen.empty() || !ctx.tryShowScreen(screen)) {
                    pendingSleepHours = hours;
                    fadeDirection = 1;
                }
                break;
            }
            default:
                break;
            }
        }

        // [F] on an unconscious body: the finishing blow, charged while
        // [F] stays held (the player controller owns the swing).
        if (promptEntity.is_alive() &&
            promptKind == PromptKind::Unconscious && ctx.playerArmed &&
            !activeFollower(promptEntity) &&
            ctx.actions->pressed(ctx.input, InputAction::InteractAlt) &&
            ctx.finishActor) {
            ctx.finishActor(promptEntity);
        }

        // [F] on a LIVING follower actor opens his
        // gear — THE existing two-panel container screen (transfer +
        // the base-kit/carry guards live in UiRouter). Gated by his
        // opinion: negative affinity = a refusal toast (docs/FOLLOWERS.md
        // §5 — "negative opinion" = followerAffinity < 0, the scale's
        // neutral point).
        if (promptEntity.is_alive() &&
            ctx.actions->pressed(ctx.input, InputAction::InteractAlt)) {
            if (promptKind == PromptKind::Actor) {
                if (const data::ActorForm* actor =
                        followerActor(ctx, promptEntity)) {
                    const auto& state =
                        promptEntity.get<gameplay::FollowerState>();
                    if (state.followerAffinity < 0.0f) {
                        say(ctx.texts.format("follower.gearRefused",
                                             actor->displayName),
                            4.0f);
                    } else if (ctx.openContainer) {
                        ctx.openContainer(promptEntity);
                    }
                }
            } else if (promptKind == PromptKind::Grave) {
                // The special interaction = the dead follower's
                // inventory — THE two-panel container screen, deposits
                // (flowers) and retrievals both ways.
                if (ctx.openContainer) {
                    ctx.openContainer(promptEntity);
                }
            } else if (promptKind == PromptKind::Corpse) {
                // "Bury here" — dead FOLLOWERS only (a bandit
                // stays plain lootable). The closure destructs the
                // corpse: drop the prompt reference right away.
                if (ctx.buryCorpse && followerActor(ctx, promptEntity)) {
                    ctx.buryCorpse(promptEntity);
                    promptEntity = ecs::Entity {};
                    promptKind = PromptKind::None;
                }
            }
        }
    }
    // Fade state machine: out -> travel at black -> in (duration
    // §5-tunable, 0.3 s by default).
    const f32 kFadeSpeed =
        1.0f / glm::max(ctx.statsTuning.travelFadeSeconds, 0.01f);
    if (fadeDirection > 0) {
        fadeAlpha_ += dt * kFadeSpeed;
        if (fadeAlpha_ >= 1.0f) {
            fadeAlpha_ = 1.0f;
            if (pendingAtBlack_) {
                const std::function<void()> atBlack =
                    std::move(pendingAtBlack_);
                pendingAtBlack_ = nullptr;
                atBlack();
            } else if (pendingSleepHours > 0.0f) {
                rest(pendingSleepHours, ctx);
                pendingSleepHours = 0.0f;
            } else {
                ctx.travel(pendingTravel);
                pendingTravel = core::Guid {};
            }
            fadeDirection = -1;
        }
    } else if (fadeDirection < 0) {
        // Hold at black until the world is SOLID under the player: after
        // a travel the arrival cell's meshes may still be decoding and
        // the collider cook is budgeted — fading in before the floor
        // exists dropped the player through it.
        // Timeout keeps an authoring hole from freezing the game black.
        if (fadeAlpha_ >= 1.0f && ctx.playMode && ctx.player &&
            ctx.physics) {
            fadeHoldSeconds += dt;
            const phys::RayHit floor = ctx.physics->rayCast(
                ctx.player->position() + Vec3 { 0.0f, 0.5f, 0.0f },
                { 0.0f, -1.0f, 0.0f }, 6.0f);
            if (!floor.hit && fadeHoldSeconds < 5.0f) {
                return; // still cooking — stay black, player stays frozen
            }
        }
        fadeHoldSeconds = 0.0f;
        fadeAlpha_ -= dt * kFadeSpeed;
        if (fadeAlpha_ <= 0.0f) {
            fadeAlpha_ = 0.0f;
            fadeDirection = 0;
        }
    }
}

void InteractionController::rest(f32 hours, const InteractionContext& ctx) {
    if (!ctx.playerEntity.is_alive() || !ctx.applySleep) {
        return;
    }
    ctx.applySleep(hours);
    say(ctx.texts.get(hours >= 8.0f ? "rest.sleep" : "rest.nap"), 3.0f);
    LOG_INFO("rested {} h -> game time {:.2f} h", hours,
             std::fmod(ctx.gameClock.gameHours(), 24.0));
}

void InteractionController::wait(f32 hours, const InteractionContext& ctx) {
    // Waiting is the full time skip MINUS the bed's sleep-need restore:
    // needs decay, drugs expire, afflictions progress, regen and injury
    // recovery run (gameplay::waitGameTime behind the closure).
    if (!ctx.applyWait) {
        return;
    }
    ctx.applyWait(hours);
    LOG_INFO("waited {} h -> game time {:.2f} h", hours,
             std::fmod(ctx.gameClock.gameHours(), 24.0));
}

void InteractionController::beginTravel(const core::Guid& targetReference) {
    pendingTravel = targetReference;
    fadeDirection = 1;
}

void InteractionController::fadeThrough(std::function<void()> atBlack) {
    pendingAtBlack_ = std::move(atBlack);
    fadeDirection = 1;
}

void InteractionController::say(str line, f32 seconds) {
    talkLine_ = std::move(line);
    talkTimer = seconds;
}

bool InteractionController::updateKneel(f32 dt,
                                        const InteractionContext& ctx) {
    if (!kneelTarget_.is_alive()) {
        kneelTarget_ = ecs::Entity {};
        return false;
    }
    const auto stop = [this] {
        kneelTarget_ = ecs::Entity {};
        kneelSeconds_ = 0.0f;
        return false;
    };
    if (fadeDirection != 0 || !ctx.playMode || !ctx.player ||
        !ctx.gameTags) {
        return stop();
    }
    // The player breaks it off: a step, a swing, a jump.
    if (glm::dot(platform::moveAxis(ctx.input), platform::moveAxis(ctx.input)) >
            0.0f ||
        ctx.actions->pressed(ctx.input, InputAction::Attack) ||
        ctx.actions->pressed(ctx.input, InputAction::Jump)) {
        return stop();
    }
    // The body no longer needs him: up, dead, or stabilized by another.
    if (!bodyHolds(ctx, kneelTarget_, gameplay::tags::Downed) ||
        bodyHolds(ctx, kneelTarget_, gameplay::tags::Dead) ||
        bodyHolds(ctx, kneelTarget_, gameplay::tags::Stabilized) ||
        !kneelTarget_.has<world::Transform>()) {
        return stop();
    }
    const f32 distance =
        glm::length(kneelTarget_.get<world::Transform>().position -
                    ctx.player->position());
    if (distance > ctx.statsTuning.interactionRange * 1.5f) { // hand-tuned
        return stop();
    }
    kneelSeconds_ += dt;
    const f32 duration =
        glm::max(ctx.statsTuning.stabilizeActionSeconds, 1.0e-3f);
    actionProgress_ = glm::min(kneelSeconds_ / duration, 1.0f);
    if (kneelSeconds_ < duration) {
        return true;
    }
    gameplay::StatBlock body {
        kneelTarget_.get_mut<gameplay::CoreAttributes>(),
        kneelTarget_.get_mut<gameplay::AttributeSet>(),
        kneelTarget_.get_mut<gameplay::AbilitySystem>(),
        kneelTarget_.get_mut<gameplay::CombatState>()
    };
    if (gameplay::stabilize(body, *ctx.gameTags, ctx.statsTuning)) {
        str name = "?";
        if (kneelTarget_.has<world::RefId>()) {
            if (const data::Form* base =
                    ctx.forms.get(kneelTarget_.get<world::RefId>().base)) {
                name = data::displayNameOf(ctx.forms, base->id);
            }
        }
        say(ctx.texts.format("stabilize.done", name), 4.0f);
        LOG_INFO("stabilized {}", name);
    }
    return stop();
}

void InteractionController::onHitTaken(const gameplay::Event& event,
                                       ecs::Entity playerEntity) {
    if (kneelTarget_.is_alive() && event.target == playerEntity) {
        kneelTarget_ = ecs::Entity {}; // a blow breaks it off
        kneelSeconds_ = 0.0f;
    }
}

void InteractionController::reset() {
    promptEntity = ecs::Entity {};
    promptKind = PromptKind::None;
    promptLabel_.clear();
    talkLine_.clear();
    talkTimer = 0.0f;
    pendingTravel = core::Guid {};
    pendingSleepHours = 0.0f;
    pendingAtBlack_ = nullptr;
    fadeAlpha_ = 0.0f;
    fadeDirection = 0;
    fadeHoldSeconds = 0.0f;
    kneelTarget_ = ecs::Entity {};
    kneelSeconds_ = 0.0f;
    actionProgress_ = -1.0f;
}

} // namespace game
