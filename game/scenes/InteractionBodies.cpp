#include "game/scenes/InteractionController.hpp"

#include <cmath>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp> // the carried body's facing

#include "data/forms/FormDatabase.hpp"
#include "data/forms/LocForms.hpp"
#include "engine/core/Log.hpp"
#include "engine/physics/Physics.hpp"
#include "engine/platform/Input.hpp"
#include "game/scenes/InteractionDetail.hpp"
#include "gameplay/ability/AbilitySystem.hpp"
#include "gameplay/actors/ActorKit.hpp" // lifeStateOf
#include "gameplay/event/EventBus.hpp"  // gameplay::Event
#include "gameplay/stats/CoreAttributes.hpp"
#include "gameplay/stats/Damage.hpp" // gameplay::CombatState
#include "gameplay/stats/StatsTuning.hpp"

// The bodies on the ground: the stabilizing on the knees, the
// tap-or-hold gesture, the body over the shoulder.

namespace game {

using namespace interaction;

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
        str name = displayNameOf(ctx, handsTarget_);
        if (name.empty()) {
            name = "?";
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
    const str name = displayNameOf(ctx, handsTarget_);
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

} // namespace game
