#include "game/scenes/InteractionController.hpp"

#include "game/scenes/InteractionDetail.hpp"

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

namespace interaction {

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

str displayNameOf(const InteractionContext& ctx, ecs::Entity entity) {
    if (!entity.is_alive() || !entity.has<world::RefId>()) {
        return {};
    }
    const data::Form* base = ctx.forms.get(entity.get<world::RefId>().base);
    return base ? data::displayNameOf(ctx.forms, base->id) : str {};
}

} // namespace interaction

using namespace interaction;

void InteractionController::update(f32 dt, const InteractionContext& ctx) {
    promptEntity = ecs::Entity {};
    promptKind = PromptKind::None;
    actionProgress_ = -1.0f;
    if (talkTimer > 0.0f) {
        talkTimer -= dt;
    }
    // On his knees, under a body or an object in hand, the player has his
    // hands full: no prompt meanwhile (but the one that lets go).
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
        scanPrompt(ctx);
        promptLabel_ = promptEntity.is_alive() ? labelFor(ctx) : str {};
        if (promptEntity.is_alive() &&
            ctx.actions->pressed(ctx.input, InputAction::Interact)) {
            onInteract(ctx);
        }
        if (hands_ == Hands::Arming) {
            updateHold(dt, ctx);
        }
        if (promptEntity.is_alive() &&
            ctx.actions->pressed(ctx.input, InputAction::InteractAlt)) {
            onInteractAlt(ctx);
        }
    }
    tickFade(dt, ctx);
}

void InteractionController::scanPrompt(const InteractionContext& ctx) {
    // Aim test: nearest interactable within reach, roughly in front
    // of the eye. One scorer for every kind. The base reach and
    // the eye height are §5-tunable; the per-kind reach RATIOS stay
    // [cpp-tuning] (they encode relative ergonomics, not feel).
    const f32 reach = ctx.gameTuning.feel.interactionRange;
    const Vec3 eye = ctx.player->position() +
                     Vec3 { 0.0f, ctx.gameTuning.feel.eyeHeight, 0.0f };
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
                // Read from the life state itself: the scene's mirrors
                // lag a body finished on the ground.
                const gameplay::LifeState life = gameplay::lifeStateOf(entity);
                consider(e, transform.position,
                         life == gameplay::LifeState::Dead ? PromptKind::Corpse
                         : gameplay::isDown(life)          ? PromptKind::Unconscious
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
                case gameplay::FurnitureInteraction::Ladder:
                    kind = PromptKind::Ladder;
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
}

str InteractionController::labelFor(const InteractionContext& ctx) const {
    str out;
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
        out = label("prompt.door", "prompt.door.name");
        break;
    case PromptKind::Item:
        out = label("prompt.take", "prompt.take.name");
        if (grabRadius(ctx, promptEntity) >= 0.0f) {
            out += ctx.texts.get("prompt.grabHold");
        }
        break;
    case PromptKind::Prop:
        out = label("prompt.grab", "prompt.grab.name");
        break;
    case PromptKind::Actor:
        if (pocketable(ctx, promptEntity)) {
            out =
                label("prompt.pickpocket", "prompt.talk.name");
            break;
        }
        out = label("prompt.talk", "prompt.talk.name");
        // A LIVING follower actor also offers his gear on the
        // alternate action — the hint rides the same label (least
        // invasive: one suffix key, loc'd like the rest).
        if (followerActor(ctx, promptEntity)) {
            out += ctx.texts.get("prompt.gear");
        }
        break;
    case PromptKind::Corpse:
        if (ctx.actions->down(ctx.input, InputAction::SprintDodge)) {
            out =
                label("prompt.searchBody", "prompt.body.name") +
                ctx.texts.get("prompt.carryHold");
            break;
        }
        out = label("prompt.search", "prompt.search.name");
        // A dead FOLLOWER's corpse offers the burial on the
        // alternate action (the gear-suffix idiom).
        if (followerActor(ctx, promptEntity)) {
            out += ctx.texts.get("prompt.bury");
        }
        break;
    case PromptKind::Furniture:
        out = label("prompt.use", "prompt.use.name");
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
            out = label(shift ? "prompt.searchBody"
                                       : "prompt.search",
                                 "prompt.body.name");
        } else if (stabilized) {
            out =
                label("prompt.stabilized", "prompt.body.name");
        } else {
            out = label(shift ? "prompt.stabilizeShift"
                                       : "prompt.stabilize",
                                 "prompt.body.name");
        }
        if (shift) {
            out += ctx.texts.get("prompt.carryHold");
        } else if (ctx.playerArmed && !companion) {
            out += ctx.texts.get("prompt.finishHold");
        }
        break;
    }
    case PromptKind::Grave: // "[E] Pay respects — [F] Deposit"
        out = label("prompt.homage", "prompt.homage.name");
        out += ctx.texts.get("prompt.grave");
        break;
    case PromptKind::Mount: // "[E] Monter {}"
        out = label("prompt.mount", "prompt.mount.name");
        break;
    case PromptKind::Container: // "[E] Fouiller {}"
        out = label("prompt.search", "prompt.search.name");
        break;
    case PromptKind::Lever: // "[E] Utiliser {}"
        out = label("prompt.use", "prompt.use.name");
        break;
    case PromptKind::Ladder: // "[E] Grimper {}"
        out = label("prompt.climb", "prompt.climb.name");
        break;
    case PromptKind::None:
        break;
    }
    return out;
}

void InteractionController::onInteract(const InteractionContext& ctx) {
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
    case PromptKind::Ladder:
        if (ctx.climbLadder) {
            ctx.climbLadder(promptEntity);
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
    case PromptKind::None:
        break;
    }
}

void InteractionController::onInteractAlt(const InteractionContext& ctx) {
    switch (promptKind) {
    case PromptKind::Unconscious:
        // The finishing blow, charged while [F] stays held (the player
        // controller owns the swing); it spares companions.
        if (ctx.playerArmed && !activeFollower(promptEntity) && ctx.finishActor) {
            ctx.finishActor(promptEntity);
        }
        break;
    case PromptKind::Actor:
        // A LIVING follower actor opens his gear — the two-panel container
        // screen (transfer + the base-kit/carry guards live in UiRouter).
        // Gated by his opinion: followerAffinity < 0 = a refusal toast
        // (docs/FOLLOWERS.md §5).
        if (const data::ActorForm* actor = followerActor(ctx, promptEntity)) {
            const auto& state = promptEntity.get<gameplay::FollowerState>();
            if (state.followerAffinity < 0.0f) {
                say(ctx.texts.format("follower.gearRefused", actor->displayName),
                    4.0f);
            } else if (ctx.openContainer) {
                ctx.openContainer(promptEntity);
            }
        }
        break;
    case PromptKind::Grave:
        // The dead follower's inventory — the same container screen,
        // deposits (flowers) and retrievals both ways.
        if (ctx.openContainer) {
            ctx.openContainer(promptEntity);
        }
        break;
    case PromptKind::Corpse:
        // "Bury here" — dead FOLLOWERS only (a bandit stays plain
        // lootable). The closure destructs the corpse: drop the prompt
        // reference right away.
        if (ctx.buryCorpse && followerActor(ctx, promptEntity)) {
            ctx.buryCorpse(promptEntity);
            promptEntity = ecs::Entity {};
            promptKind = PromptKind::None;
        }
        break;
    case PromptKind::None:
    case PromptKind::Door:
    case PromptKind::Item:
    case PromptKind::Furniture:
    case PromptKind::Prop:
    case PromptKind::Mount:
    case PromptKind::Container:
    case PromptKind::Lever:
    case PromptKind::Ladder:
        break;
    }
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

void InteractionController::say(str line, f32 seconds) {
    talkLine_ = std::move(line);
    talkTimer = seconds;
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
