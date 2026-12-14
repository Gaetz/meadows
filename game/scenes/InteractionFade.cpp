#include "game/scenes/InteractionController.hpp"

#include <cmath>

#include <glm/glm.hpp>

#include "data/forms/LocForms.hpp"
#include "engine/core/Log.hpp"
#include "engine/physics/Physics.hpp"
#include "game/scenes/InteractionDetail.hpp"
#include "gameplay/stats/GameClock.hpp"
#include "gameplay/stats/StatsTuning.hpp"

// The fade through black and what it carries: travel, rest, a scene
// action; the menus' wait.

namespace game {

using namespace interaction;

void InteractionController::beginFade(AtBlack atBlack) {
    atBlack_ = std::move(atBlack);
    fade_ = Fade::Out;
}

// Out -> the armed action at black -> in (duration §5-tunable).
void InteractionController::tickFade(f32 dt, const InteractionContext& ctx) {
    const f32 speed = 1.0f / glm::max(ctx.gameTuning.feel.travelFadeSeconds, 0.01f);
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
    say(ctx.texts.get(hours >= ctx.gameTuning.stats.comfortableSleepHours ? "rest.sleep" : "rest.nap"), 3.0f);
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

} // namespace game
