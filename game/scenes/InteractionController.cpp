#include "game/scenes/InteractionController.hpp"

#include <cmath>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp> // the carried body's facing

#include "data/forms/CoreForms.hpp"   // data::ActorForm
#include "data/forms/FormDatabase.hpp"
#include "data/forms/LocForms.hpp"
#include "data/forms/VisualForms.hpp" // StaticForm (the grab's props)
#include "engine/core/Log.hpp"
#include "engine/physics/Physics.hpp"
#include "engine/render/MeshCache.hpp"
#include "engine/terrain/TerrainNoise.hpp" // the ground under a held object
#include "engine/platform/Input.hpp"
#include "game/SaveGame.hpp" // PendingSaveLayer
#include "game/scenes/LooseProps.hpp"
#include "game/scenes/NpcDirector.hpp" // Npc (dead-actor check)
#include "data/forms/FormQuery.hpp"        // displayNameOf
#include "gameplay/ability/AbilitySystem.hpp"
#include "gameplay/ability/Tags.hpp"       // Downed, Dead, Stabilized
#include "gameplay/actors/ActorKit.hpp"   // lifeStateOf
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
    return gameplay::hasTag(body.get<gameplay::AbilitySystem>(), *ctx.gameTags,
                            name);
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
    bool handsFull = false;
    switch (hands_) {
    case Hands::Kneeling:
        handsFull = updateKneel(dt, ctx);
        break;
    case Hands::Carrying:
        handsFull = updateCarry(dt, ctx);
        break;
    case Hands::Grabbing:
        handsFull = updateGrab(dt, ctx);
        break;
    case Hands::Empty:
    case Hands::Arming:
        break;
    }
    if (fade_ == Fade::Clear && ctx.playMode && ctx.player && !handsFull) {
        // Aim test: nearest interactable within reach, roughly in front
        // of the eye. One scorer for every kind. The base reach and
        // the eye height are §5-tunable; the per-kind reach RATIOS stay
        // [cpp-tuning] (they encode relative ergonomics, not feel).
        const f32 reach = ctx.statsTuning.interactionRange;
        const Vec3 eye = ctx.player->position() +
                         Vec3 { 0.0f, ctx.statsTuning.eyeHeight, 0.0f };
        const Vec3 forward = ctx.cameraForward;
        f32 bestScore = 0.55f; // minimum facing alignment
        const auto always = [] { return true; };
        const auto consider = [&](flecs::entity e, const Vec3& position,
                                  PromptKind kind, f32 reach,
                                  const auto& accept) {
            // A standing target is aimed at the chest, a body on the
            // ground at the ground: close by, the chest of a lying body
            // sat outside the facing cone.
            const bool lying = kind == PromptKind::Unconscious ||
                               kind == PromptKind::Corpse ||
                               kind == PromptKind::Item ||
                               kind == PromptKind::Prop;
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
            if (facing > bestScore && accept()) {
                bestScore = facing;
                promptEntity = ecs::Entity { e };
                promptKind = kind;
            }
        };
        ctx.doorQuery.each([&](flecs::entity e,
                               const world::Transform& transform,
                               const world::DoorTarget&) {
            consider(e, transform.position, PromptKind::Door, reach, always);
        });
        ctx.interactQuery.each([&](flecs::entity e,
                                   const world::Transform& transform,
                                   const world::RefId& refId) {
                const ecs::Entity entity { e };
                if (entity.has<world::ItemMarker>()) {
                    consider(e, transform.position, PromptKind::Item,
                             reach * (2.4f / 3.0f), always);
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
                             reach * (2.8f / 3.0f), always);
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
                             reach * (2.4f / 3.0f), always);
                } else if (ctx.looseProps && entity.has<world::MeshRender>()) {
                    // A small prop the hand can move — its mesh is read
                    // only for the one that would win the aim.
                    consider(e, transform.position, PromptKind::Prop,
                             reach * (2.4f / 3.0f), [&] {
                                 return grabRadius(ctx, entity) >= 0.0f;
                             });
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
                if (grabRadius(ctx, promptEntity) >= 0.0f) {
                    promptLabel_ += ctx.texts.get("prompt.grabHold");
                }
                break;
            case PromptKind::Prop:
                promptLabel_ = label("prompt.grab", "prompt.grab.name");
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
                // Each layer names its TapAction (a companion: stabilize
                // then search, anyone else: search then stabilize; once
                // stabilized, only his name). Shift shows its own layer,
                // with the carry; the finishing blow spares companions.
                const bool companion = activeFollower(promptEntity);
                const bool stabilized =
                    gameplay::lifeStateOf(promptEntity) ==
                    gameplay::LifeState::Stabilized;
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
                beginTravel(
                    promptEntity.get<world::DoorTarget>().targetReference);
                break;
            case PromptKind::Item:
                // A tap takes it, a hold grabs it (updateHold settles
                // which); what the hand cannot grab is taken at once.
                if (grabRadius(ctx, promptEntity) >= 0.0f) {
                    armHold(promptEntity, TapAction::Take, HoldAction::Grab);
                } else {
                    takeItem(promptEntity, ctx);
                }
                break;
            case PromptKind::Prop:
                armHold(promptEntity, TapAction::None, HoldAction::Grab);
                break;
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
                    armHold(promptEntity,
                            searchOnly || tendFirst ? TapAction::Search
                                                    : TapAction::Stabilize,
                            HoldAction::Carry);
                } else {
                    startTapAction(tendFirst ? TapAction::Stabilize
                                             : TapAction::Search,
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
                    beginFade({ .kind = AtBlack::Kind::Rest, .hours = hours });
                }
                break;
            }
            default:
                break;
            }
        }

        if (hands_ == Hands::Arming) {
            updateHold(dt, ctx);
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
    tickFade(dt, ctx);
}

void InteractionController::setHands(Hands hands, ecs::Entity target) {
    hands_ = hands;
    handsTarget_ = target;
    handsSeconds_ = 0.0f;
    kneelMoveReleased_ = false;
    grabPhase_ = GrabPhase::Held;
    grabClock_ = 0.0f;
    if (hands != Hands::Grabbing) {
        grabBody_ = 0;
    }
}

void InteractionController::beginFade(AtBlack atBlack) {
    atBlack_ = std::move(atBlack);
    fade_ = Fade::Out;
}

// Out -> the armed action at black -> in (duration §5-tunable).
void InteractionController::tickFade(f32 dt, const InteractionContext& ctx) {
    const f32 speed = 1.0f / glm::max(ctx.statsTuning.travelFadeSeconds, 0.01f);
    switch (fade_) {
    case Fade::Clear:
        break;
    case Fade::Out: {
        fadeAlpha_ += dt * speed;
        if (fadeAlpha_ < 1.0f) {
            break;
        }
        fadeAlpha_ = 1.0f;
        // Taken out first: the action may arm the next fade's.
        AtBlack atBlack = std::move(atBlack_);
        atBlack_ = AtBlack {};
        switch (atBlack.kind) {
        case AtBlack::Kind::None:
            break;
        case AtBlack::Kind::Travel:
            ctx.travel(atBlack.travel);
            break;
        case AtBlack::Kind::Rest:
            rest(atBlack.hours, ctx);
            break;
        case AtBlack::Kind::Action:
            atBlack.action();
            break;
        }
        fade_ = Fade::In;
        break;
    }
    case Fade::In:
        // Hold at black until the world is SOLID under the player: after
        // a travel the arrival cell's meshes may still be decoding and
        // the collider cook is budgeted — fading in before the floor
        // exists dropped the player through it.
        // Timeout keeps an authoring hole from freezing the game black.
        if (fadeAlpha_ >= 1.0f && ctx.playMode && ctx.player && ctx.physics) {
            fadeHoldSeconds += dt;
            const phys::RayHit floor = ctx.physics->rayCast(
                ctx.player->position() + Vec3 { 0.0f, 0.5f, 0.0f },
                { 0.0f, -1.0f, 0.0f }, 6.0f);
            if (!floor.hit && fadeHoldSeconds < 5.0f) {
                break; // still cooking — stay black, player stays frozen
            }
        }
        fadeHoldSeconds = 0.0f;
        fadeAlpha_ -= dt * speed;
        if (fadeAlpha_ <= 0.0f) {
            fadeAlpha_ = 0.0f;
            fade_ = Fade::Clear;
        }
        break;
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
    beginFade({ .kind = AtBlack::Kind::Travel, .travel = targetReference });
}

void InteractionController::fadeThrough(std::function<void()> atBlack) {
    beginFade({ .kind = AtBlack::Kind::Action, .action = std::move(atBlack) });
}

void InteractionController::say(str line, f32 seconds) {
    talkLine_ = std::move(line);
    talkTimer = seconds;
}

bool InteractionController::updateKneel(f32 dt,
                                        const InteractionContext& ctx) {
    const auto stop = [this] {
        setHands(Hands::Empty);
        return false;
    };
    if (!handsTarget_.is_alive() || fade_ != Fade::Clear || !ctx.playMode ||
        !ctx.player || !ctx.gameTags) {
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
    if (gameplay::lifeStateOf(handsTarget_) !=
            gameplay::LifeState::Unconscious ||
        !handsTarget_.has<world::Transform>()) {
        return stop();
    }
    const f32 distance =
        glm::length(handsTarget_.get<world::Transform>().position -
                    ctx.player->position());
    if (distance > ctx.statsTuning.interactionRange * 1.5f) { // hand-tuned
        return stop();
    }
    handsSeconds_ += dt;
    const f32 duration =
        glm::max(ctx.statsTuning.stabilizeActionSeconds, 1.0e-3f);
    actionProgress_ = glm::min(handsSeconds_ / duration, 1.0f);
    if (handsSeconds_ < duration) {
        return true;
    }
    gameplay::StatBlock body {
        handsTarget_.get_mut<gameplay::CoreAttributes>(),
        handsTarget_.get_mut<gameplay::AttributeSet>(),
        handsTarget_.get_mut<gameplay::AbilitySystem>(),
        handsTarget_.get_mut<gameplay::CombatState>()
    };
    if (gameplay::stabilize(body, *ctx.gameTags, ctx.statsTuning)) {
        str name = "?";
        if (handsTarget_.has<world::RefId>()) {
            if (const data::Form* base =
                    ctx.forms.get(handsTarget_.get<world::RefId>().base)) {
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
    if (hands_ == Hands::Kneeling && event.target == playerEntity) {
        setHands(Hands::Empty); // a blow breaks it off
    }
}

void InteractionController::startTapAction(TapAction action,
                                           ecs::Entity target,
                                           const InteractionContext& ctx) {
    switch (action) {
    case TapAction::None:
        break;
    case TapAction::Take:
        takeItem(target, ctx);
        break;
    case TapAction::Search:
        if (ctx.openContainer) {
            ctx.openContainer(target);
        }
        break;
    case TapAction::Stabilize:
        if (gameplay::lifeStateOf(target) == gameplay::LifeState::Unconscious) {
            setHands(Hands::Kneeling, target); // down on his knees
        }
        break;
    }
}

void InteractionController::takeItem(ecs::Entity item,
                                     const InteractionContext& ctx) {
    if (!item.is_alive() || !item.has<world::RefId>()) {
        return;
    }
    // Into the inventory; the entity leaves the world and the PENDING
    // layer remembers: the reference stays disabled when its cell
    // reloads, and the disk save flushes enabled = false. A loose body
    // goes with the entity (LooseProps::sync).
    const auto& ref = item.get<world::RefId>();
    if (const data::Form* base = ctx.forms.get(ref.base)) {
        if (!ctx.playerEntity.has<gameplay::Inventory>()) {
            ctx.playerEntity.set<gameplay::Inventory>({});
        }
        gameplay::addItem(ctx.playerEntity.get_mut<gameplay::Inventory>(),
                          base->id, 1);
        LOG_INFO("Taken: {}", base->editorId);
    }
    if (ref.referenceId.isValid()) {
        ctx.pendingSave.disableReference(ref.referenceId, ctx.forms, item);
    }
    if (promptEntity == item) {
        promptEntity = ecs::Entity {};
    }
    item.destruct();
}

f32 InteractionController::grabRadius(const InteractionContext& ctx,
                                       ecs::Entity target) const {
    if (!ctx.looseProps || !ctx.meshes || !ctx.physics ||
        !target.is_alive() || !target.has<world::MeshRender>() ||
        !target.has<world::Transform>() || !target.has<world::RefId>()) {
        return -1.0f;
    }
    if (!target.has<world::ItemMarker>()) {
        const data::FormHandle base = target.get<world::RefId>().base;
        const reflect::TypeInfo* type = ctx.forms.typeOf(base);
        if (!type || !type->isA(data::StaticForm::staticTypeInfo().id)) {
            return -1.0f;
        }
        const auto* form =
            static_cast<const data::StaticForm*>(ctx.forms.get(base));
        if (!form || !form->snapToGround || form->light.isValid() ||
            form->flameParticles.isValid() || form->smokeParticles.isValid() ||
            form->hazeParticles.isValid() || form->sound.isValid()) {
            return -1.0f; // a building piece, a torch, a hearth
        }
    }
    const render::MeshCache::CpuMesh* cpu =
        ctx.meshes->cpuMesh(target.get<world::MeshRender>().model);
    if (!cpu) {
        return -1.0f;
    }
    const Vec3 half = (cpu->boundsMax - cpu->boundsMin) * 0.5f *
                      target.get<world::Transform>().scale;
    const f32 radius = glm::max(half.x, glm::max(half.y, half.z));
    return radius <= ctx.statsTuning.grabMaxRadius ? radius : -1.0f;
}

void InteractionController::startGrab(ecs::Entity target,
                                      const InteractionContext& ctx) {
    const f32 radius = grabRadius(ctx, target);
    if (radius < 0.0f) {
        return;
    }
    const phys::BodyId body = ctx.looseProps->loosen(
        *ctx.physics, *ctx.meshes, ctx.terrain, target,
        ctx.statsTuning.grabDensity, ctx.retireCollider);
    if (body == 0) {
        return;
    }
    const auto& transform = target.get<world::Transform>();
    ctx.physics->setKinematic(body, true);
    ctx.physics->holdKinematic(body, transform.position, transform.rotation);
    setHands(Hands::Grabbing, target);
    grabBody_ = body;
    grabRadius_ = radius;
    grabBelow_ = 0.0f;
    if (const render::MeshCache::CpuMesh* cpu =
            ctx.meshes->cpuMesh(target.get<world::MeshRender>().model)) {
        grabBelow_ = glm::max(-cpu->boundsMin.y * transform.scale.y, 0.0f);
    }
    LOG_INFO("Grab: took hold of an object");
}

bool InteractionController::updateGrab(f32 dt,
                                       const InteractionContext& ctx) {
    if (!handsTarget_.is_alive() || !ctx.looseProps || !ctx.physics ||
        ctx.looseProps->bodyOf(handsTarget_) != grabBody_) {
        setHands(Hands::Empty); // gone with its cell
        return false;
    }
    // A fall or a fade (doors, sleep) drops it where it is.
    if (!ctx.playMode || !ctx.player || fade_ != Fade::Clear ||
        gameplay::outOfFight(gameplay::lifeStateOf(ctx.playerEntity))) {
        releaseGrab(ctx, Vec3 { 0.0f });
        return true;
    }
    // [E] sets it down: it is lowered to the ground ahead over
    // kSetDownSeconds, then leaves the hand at rest.
    constexpr f32 kSetDownSeconds = 0.25f; // hand-tuned
    // [F] throws along the look, a little lofted; held, it charges from
    // throwMinSpeed to throwMaxSpeed over throwChargeSeconds.
    const gameplay::StatsTuningForm& tuning = ctx.statsTuning;
    switch (grabPhase_) {
    case GrabPhase::Held:
        if (ctx.actions->pressed(ctx.input, InputAction::Interact)) {
            grabPhase_ = GrabPhase::SettingDown;
            grabClock_ = 0.0f;
        } else if (ctx.actions->pressed(ctx.input, InputAction::InteractAlt)) {
            grabPhase_ = GrabPhase::Charging;
            grabClock_ = 0.0f;
        }
        break;
    case GrabPhase::SettingDown:
        grabClock_ += dt;
        if (grabClock_ >= kSetDownSeconds) {
            releaseGrab(ctx, Vec3 { 0.0f }); // on the ground since last frame
            return true;
        }
        break;
    case GrabPhase::Charging:
        break;
    }
    if (grabPhase_ == GrabPhase::Charging) {
        if (ctx.actions->down(ctx.input, InputAction::InteractAlt)) {
            grabClock_ = glm::min(
                grabClock_ + dt / glm::max(tuning.throwChargeSeconds, 0.05f),
                1.0f);
            actionProgress_ = grabClock_;
        } else {
            constexpr f32 kLoft = 0.15f; // hand-tuned
            const f32 speed = glm::mix(tuning.throwMinSpeed,
                                       tuning.throwMaxSpeed, grabClock_);
            const Vec3 direction = glm::normalize(
                ctx.cameraForward + Vec3 { 0.0f, kLoft, 0.0f });
            LOG_INFO("Grab: thrown at {:.1f} m/s", speed);
            releaseGrab(ctx, direction * speed);
            return true;
        }
    }
    // Ahead of the eye along the look; out of the player's capsule (seen
    // from above) and above the ground under it — a kinematic body inside
    // either is shoved out violently once it is let go.
    constexpr f32 kHoldReach = 1.1f;      // hand-tuned, plus the half extent
    constexpr f32 kCapsuleClear = 0.55f;  // hand-tuned, plus the half extent
    constexpr f32 kGroundClear = 0.05f;   // hand-tuned
    const Vec3 feet = ctx.player->position();
    const Vec3 eye = feet + Vec3 { 0.0f, tuning.eyeHeight, 0.0f };
    Vec3 target = eye + ctx.cameraForward * (kHoldReach + grabRadius_);
    Vec2 ahead { target.x - feet.x, target.z - feet.z };
    const f32 clearance = kCapsuleClear + grabRadius_;
    if (glm::length(ahead) < clearance) {
        Vec2 flat { ctx.cameraForward.x, ctx.cameraForward.z };
        flat = glm::length(flat) > 1.0e-3f ? glm::normalize(flat)
                                           : Vec2 { 0.0f, 1.0f };
        ahead = flat * clearance;
        target.x = feet.x + ahead.x;
        target.z = feet.z + ahead.y;
    }
    f32 ground = feet.y;
    if (ctx.terrain) {
        ground = glm::max(ground,
                          render::terrain::height(*ctx.terrain, target.x,
                                                  target.z));
    }
    const f32 floor = ground + grabBelow_ + kGroundClear;
    target.y = glm::max(target.y, floor);
    if (grabPhase_ == GrabPhase::SettingDown) {
        target.y = glm::mix(target.y, floor,
                            glm::min(grabClock_ / (kSetDownSeconds * 0.8f),
                                     1.0f));
    }
    ctx.physics->holdKinematic(grabBody_, target,
                               handsTarget_.get<world::Transform>().rotation);
    // The only prompt: set it down or throw it.
    promptEntity = handsTarget_;
    promptKind = PromptKind::None;
    str name;
    if (const data::Form* base =
            ctx.forms.get(handsTarget_.get<world::RefId>().base)) {
        name = data::displayNameOf(ctx.forms, base->id);
    }
    promptLabel_ =
        ctx.texts.format("prompt.drop",
                         name.empty() ? ctx.texts.get("prompt.grab.name")
                                      : name) +
        ctx.texts.get("prompt.throwHold");
    return true;
}

void InteractionController::releaseGrab(const InteractionContext& ctx,
                                        const Vec3& velocity) {
    if (hands_ != Hands::Grabbing) {
        return;
    }
    if (handsTarget_.is_alive() && ctx.physics && ctx.looseProps &&
        ctx.looseProps->bodyOf(handsTarget_) == grabBody_) {
        ctx.physics->setKinematic(grabBody_, false);
        ctx.physics->setLinearVelocity(grabBody_, velocity);
    }
    setHands(Hands::Empty);
    promptEntity = ecs::Entity {};
    promptLabel_.clear();
}

void InteractionController::dropHeld(const InteractionContext& ctx) {
    switch (hands_) {
    case Hands::Grabbing:
        releaseGrab(ctx, Vec3 { 0.0f });
        break;
    case Hands::Carrying:
        dropCarried(ctx);
        break;
    case Hands::Arming:
        setHands(Hands::Empty);
        break;
    case Hands::Empty:
    case Hands::Kneeling:
        break;
    }
    promptEntity = ecs::Entity {};
    promptLabel_.clear();
}

void InteractionController::armHold(ecs::Entity target, TapAction tap,
                                    HoldAction hold) {
    setHands(Hands::Arming, target);
    holdTap_ = tap;
    holdAction_ = hold;
}

void InteractionController::updateHold(f32 dt,
                                       const InteractionContext& ctx) {
    const ecs::Entity target = handsTarget_;
    // Walking on while the key is down keeps the gesture: only a body
    // gone or out of reach drops it (the kneel's leash).
    if (!target.is_alive() || !target.has<world::Transform>() ||
        glm::length(target.get<world::Transform>().position -
                    ctx.player->position()) >
            ctx.statsTuning.interactionRange * 1.5f) { // hand-tuned
        setHands(Hands::Empty);
        return;
    }
    const f32 threshold = glm::max(ctx.statsTuning.interactHoldSeconds, 0.05f);
    if (!ctx.actions->down(ctx.input, InputAction::Interact)) {
        // Released early: the tap.
        const bool tapped = handsSeconds_ < threshold;
        setHands(Hands::Empty);
        if (tapped) {
            startTapAction(holdTap_, target, ctx);
        }
        return;
    }
    handsSeconds_ += dt;
    // The ring shows past a beat, so a tap never flashes it.
    constexpr f32 kRingDelay = 0.15f; // hand-tuned
    if (handsSeconds_ >= kRingDelay) {
        actionProgress_ = glm::min(handsSeconds_ / threshold, 1.0f);
    }
    if (handsSeconds_ >= threshold) {
        setHands(Hands::Empty);
        switch (holdAction_) {
        case HoldAction::Carry:
            setHands(Hands::Carrying, target);
            LOG_INFO("Carry: lifted a body");
            break;
        case HoldAction::Grab:
            startGrab(target, ctx);
            break;
        }
    }
}

bool InteractionController::updateCarry(f32 /*dt*/,
                                        const InteractionContext& ctx) {
    if (!handsTarget_.is_alive() || !handsTarget_.has<world::Transform>()) {
        setHands(Hands::Empty);
        return false;
    }
    // A fall, a fade (doors, sleep) or [E]: he is laid down.
    if (!ctx.playMode || !ctx.player || fade_ != Fade::Clear ||
        gameplay::outOfFight(gameplay::lifeStateOf(ctx.playerEntity)) ||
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
    auto& transform = handsTarget_.get_mut<world::Transform>();
    transform.position = eye - Vec3 { 0.0f, kShoulderDrop, 0.0f } +
                         right * kShoulderSide + forward * kLegsAhead;
    transform.rotation = glm::angleAxis(std::atan2(forward.x, forward.z),
                                        Vec3 { 0.0f, 1.0f, 0.0f });
    // The only prompt: lay him down.
    promptEntity = handsTarget_;
    promptKind = PromptKind::None;
    str name;
    if (handsTarget_.has<world::RefId>()) {
        if (const data::Form* base =
                ctx.forms.get(handsTarget_.get<world::RefId>().base)) {
            name = data::displayNameOf(ctx.forms, base->id);
        }
    }
    promptLabel_ = ctx.texts.format(
        "prompt.drop", name.empty() ? ctx.texts.get("prompt.body.name") : name);
    return true;
}

void InteractionController::dropCarried(const InteractionContext& ctx) {
    if (handsTarget_.is_alive() && handsTarget_.has<world::Transform>() &&
        ctx.player) {
        // Laid across in front of the player, on the ground he stands on.
        Vec3 forward { ctx.cameraForward.x, 0.0f, ctx.cameraForward.z };
        forward = glm::length(forward) > 1.0e-3f ? glm::normalize(forward)
                                                 : Vec3 { 0.0f, 0.0f, 1.0f };
        const Vec3 right { -forward.z, 0.0f, forward.x };
        constexpr f32 kLayAhead = 0.9f;  // hand-tuned
        constexpr f32 kLayAcross = 0.8f; // hand-tuned
        auto& transform = handsTarget_.get_mut<world::Transform>();
        transform.position =
            ctx.player->position() + forward * kLayAhead + right * kLayAcross;
        transform.rotation = glm::angleAxis(std::atan2(right.x, right.z),
                                            Vec3 { 0.0f, 1.0f, 0.0f });
        LOG_INFO("Carry: laid a body down");
    }
    setHands(Hands::Empty);
    promptEntity = ecs::Entity {};
    promptLabel_.clear();
}

void InteractionController::reset() {
    promptEntity = ecs::Entity {};
    promptKind = PromptKind::None;
    promptLabel_.clear();
    talkLine_.clear();
    talkTimer = 0.0f;
    atBlack_ = AtBlack {};
    fadeAlpha_ = 0.0f;
    fade_ = Fade::Clear;
    fadeHoldSeconds = 0.0f;
    setHands(Hands::Empty);
    actionProgress_ = -1.0f;
}

} // namespace game
