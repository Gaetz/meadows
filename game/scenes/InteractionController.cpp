#include "game/scenes/InteractionController.hpp"

#include <cmath>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp> // the carried body's facing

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
    // On his knees or under a body, the player has his hands full: no
    // prompt meanwhile (but the one that lays the body down).
    const bool kneelingNow = updateKneel(dt, ctx);
    const bool carryingNow = updateCarry(dt, ctx);
    if (fadeDirection == 0 && ctx.playMode && ctx.player && !kneelingNow &&
        !carryingNow) {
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
            // A standing target is aimed at the chest, a body on the
            // ground at the ground: close by, the chest of a lying body
            // sat outside the facing cone.
            const bool lying =
                kind == PromptKind::Unconscious || kind == PromptKind::Corpse;
            constexpr f32 kChestHeight = 1.1f; // hand-tuned
            constexpr f32 kLyingHeight = 0.3f; // hand-tuned
            const Vec3 to =
                position +
                Vec3 { 0.0f, lying ? kLyingHeight : kChestHeight, 0.0f } - eye;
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
                if (ctx.actions->down(ctx.input, InputAction::SprintDodge)) {
                    promptLabel_ =
                        label("prompt.searchBody", "prompt.body.name") +
                        ctx.texts.get("prompt.carryHold");
                    break;
                }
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
            case PromptKind::Unconscious: {
                // Each layer names its BodyAction (a companion: stabilize
                // then search, anyone else: search then stabilize; once
                // stabilized, only his name). Shift shows its own layer,
                // with the carry; the finishing blow spares companions.
                const bool companion = activeFollower(promptEntity);
                const bool stabilized =
                    bodyHolds(ctx, promptEntity, gameplay::tags::Stabilized);
                const bool shift =
                    ctx.actions->down(ctx.input, InputAction::SprintDodge);
                if (companion == shift) {
                    promptLabel_ = label(shift ? "prompt.searchBody"
                                               : "prompt.search",
                                         "prompt.body.name");
                } else if (stabilized) {
                    promptLabel_ =
                        label("prompt.stabilized", "prompt.body.name");
                } else {
                    promptLabel_ = label(shift ? "prompt.stabilizeShift"
                                               : "prompt.stabilize",
                                         "prompt.body.name");
                }
                if (shift) {
                    promptLabel_ += ctx.texts.get("prompt.carryHold");
                } else if (ctx.playerArmed && !companion) {
                    promptLabel_ += ctx.texts.get("prompt.finishHold");
                }
                break;
            }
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
            case PromptKind::Unconscious: {
                const bool tendFirst = promptKind == PromptKind::Unconscious &&
                                       activeFollower(promptEntity);
                const bool searchOnly = promptKind == PromptKind::Corpse;
                if (ctx.actions->down(ctx.input, InputAction::SprintDodge)) {
                    // Shift+[E]: a tap runs the Shift layer's action, a
                    // hold carries (updateHold settles which).
                    holdTarget_ = promptEntity;
                    holdSeconds_ = 0.0f;
                    holdTap_ = searchOnly || tendFirst ? BodyAction::Search
                                                       : BodyAction::Stabilize;
                } else {
                    startBodyAction(tendFirst ? BodyAction::Stabilize
                                              : BodyAction::Search,
                                    promptEntity, ctx);
                }
                break;
            }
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

        updateHold(dt, ctx);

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
    const Vec2 axis = platform::moveAxis(ctx.input);
    const bool stepping = glm::dot(axis, axis) > 0.0f;
    if (!stepping) {
        kneelMoveReleased_ = true;
    }
    if ((stepping && kneelMoveReleased_) ||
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

void InteractionController::startBodyAction(BodyAction action,
                                            ecs::Entity body,
                                            const InteractionContext& ctx) {
    switch (action) {
    case BodyAction::Search:
        if (ctx.openContainer) {
            ctx.openContainer(body);
        }
        break;
    case BodyAction::Stabilize:
        if (bodyHolds(ctx, body, gameplay::tags::Downed) &&
            !bodyHolds(ctx, body, gameplay::tags::Stabilized)) {
            kneelTarget_ = body; // down on his knees
            kneelSeconds_ = 0.0f;
            kneelMoveReleased_ = false;
        }
        break;
    }
}

void InteractionController::updateHold(f32 dt,
                                       const InteractionContext& ctx) {
    if (holdTarget_.id() == 0) {
        return;
    }
    const auto disarm = [this] {
        holdTarget_ = ecs::Entity {};
        holdSeconds_ = 0.0f;
    };
    // Walking on while the key is down keeps the gesture: only a body
    // gone or out of reach drops it (the kneel's leash).
    if (!holdTarget_.is_alive() || !holdTarget_.has<world::Transform>() ||
        glm::length(holdTarget_.get<world::Transform>().position -
                    ctx.player->position()) >
            ctx.statsTuning.interactionRange * 1.5f) { // hand-tuned
        disarm();
        return;
    }
    const f32 threshold = glm::max(ctx.statsTuning.interactHoldSeconds, 0.05f);
    if (!ctx.actions->down(ctx.input, InputAction::Interact)) {
        // Released early: the tap.
        if (holdSeconds_ < threshold) {
            startBodyAction(holdTap_, holdTarget_, ctx);
        }
        disarm();
        return;
    }
    holdSeconds_ += dt;
    // The ring shows past a beat, so a tap never flashes it.
    constexpr f32 kRingDelay = 0.15f; // hand-tuned
    if (holdSeconds_ >= kRingDelay) {
        actionProgress_ = glm::min(holdSeconds_ / threshold, 1.0f);
    }
    if (holdSeconds_ >= threshold) {
        carried_ = holdTarget_;
        kneelTarget_ = ecs::Entity {};
        LOG_INFO("Carry: lifted a body");
        disarm();
    }
}

bool InteractionController::updateCarry(f32 /*dt*/,
                                        const InteractionContext& ctx) {
    if (carried_.id() == 0) {
        return false;
    }
    if (!carried_.is_alive() || !carried_.has<world::Transform>()) {
        carried_ = ecs::Entity {};
        return false;
    }
    // A fall, a fade (doors, sleep) or [E]: he is laid down.
    if (!ctx.playMode || !ctx.player || fadeDirection != 0 ||
        bodyHolds(ctx, ctx.playerEntity, gameplay::tags::Downed) ||
        bodyHolds(ctx, ctx.playerEntity, gameplay::tags::Dead) ||
        ctx.actions->pressed(ctx.input, InputAction::Interact)) {
        dropCarried(ctx);
        return true; // the press is spent
    }
    // Over the right shoulder, legs ahead of the eye, head down the back:
    // the lying pose stretches along the body's -Z from its feet.
    Vec3 forward { ctx.cameraForward.x, 0.0f, ctx.cameraForward.z };
    forward = glm::length(forward) > 1.0e-3f ? glm::normalize(forward)
                                             : Vec3 { 0.0f, 0.0f, 1.0f };
    const Vec3 right { -forward.z, 0.0f, forward.x };
    const Vec3 eye = ctx.player->position() +
                     Vec3 { 0.0f, ctx.statsTuning.eyeHeight, 0.0f };
    constexpr f32 kShoulderDrop = 0.55f; // hand-tuned
    constexpr f32 kShoulderSide = 0.3f;  // hand-tuned
    constexpr f32 kLegsAhead = 0.75f;    // hand-tuned
    auto& transform = carried_.get_mut<world::Transform>();
    transform.position = eye - Vec3 { 0.0f, kShoulderDrop, 0.0f } +
                         right * kShoulderSide + forward * kLegsAhead;
    transform.rotation = glm::angleAxis(std::atan2(forward.x, forward.z),
                                        Vec3 { 0.0f, 1.0f, 0.0f });
    // The only prompt: lay him down.
    promptEntity = carried_;
    promptKind = PromptKind::None;
    str name;
    if (carried_.has<world::RefId>()) {
        if (const data::Form* base =
                ctx.forms.get(carried_.get<world::RefId>().base)) {
            name = data::displayNameOf(ctx.forms, base->id);
        }
    }
    promptLabel_ = ctx.texts.format(
        "prompt.drop", name.empty() ? ctx.texts.get("prompt.body.name") : name);
    return true;
}

void InteractionController::dropCarried(const InteractionContext& ctx) {
    if (carried_.is_alive() && carried_.has<world::Transform>() &&
        ctx.player) {
        // Laid across in front of the player, on the ground he stands on.
        Vec3 forward { ctx.cameraForward.x, 0.0f, ctx.cameraForward.z };
        forward = glm::length(forward) > 1.0e-3f ? glm::normalize(forward)
                                                 : Vec3 { 0.0f, 0.0f, 1.0f };
        const Vec3 right { -forward.z, 0.0f, forward.x };
        constexpr f32 kLayAhead = 0.9f;  // hand-tuned
        constexpr f32 kLayAcross = 0.8f; // hand-tuned
        auto& transform = carried_.get_mut<world::Transform>();
        transform.position =
            ctx.player->position() + forward * kLayAhead + right * kLayAcross;
        transform.rotation = glm::angleAxis(std::atan2(right.x, right.z),
                                            Vec3 { 0.0f, 1.0f, 0.0f });
        LOG_INFO("Carry: laid a body down");
    }
    carried_ = ecs::Entity {};
    promptEntity = ecs::Entity {};
    promptLabel_.clear();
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
    holdTarget_ = ecs::Entity {};
    holdSeconds_ = 0.0f;
    carried_ = ecs::Entity {};
    actionProgress_ = -1.0f;
}

} // namespace game
