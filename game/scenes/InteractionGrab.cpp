#include "game/scenes/InteractionController.hpp"

#include <glm/glm.hpp>

#include "data/forms/FormDatabase.hpp"
#include "data/forms/LocForms.hpp"
#include "data/forms/VisualForms.hpp" // StaticForm (the grab's props)
#include "engine/core/Log.hpp"
#include "engine/physics/Physics.hpp"
#include "engine/platform/Input.hpp"
#include "engine/render/MeshCache.hpp"
#include "engine/terrain/TerrainNoise.hpp" // the ground under a held object
#include "game/scenes/InteractionDetail.hpp"
#include "game/scenes/LooseProps.hpp"
#include "gameplay/actors/ActorKit.hpp" // lifeStateOf
#include "gameplay/stats/StatsTuning.hpp"

// The object in the hand: what can be grabbed, the hold in front of the
// eye, the set-down and the throw.

namespace game {

using namespace interaction;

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
    return radius <= ctx.gameTuning.feel.grabMaxRadius ? radius : -1.0f;
}

void InteractionController::startGrab(ecs::Entity target,
                                      const InteractionContext& ctx) {
    const f32 radius = grabRadius(ctx, target);
    if (radius < 0.0f) {
        return;
    }
    const phys::BodyId body = ctx.looseProps->loosen(
        *ctx.physics, *ctx.meshes, ctx.terrain, target,
        ctx.gameTuning.feel.grabDensity, ctx.retireCollider);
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
    const gameplay::GameTuning& tuning = ctx.gameTuning;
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
                grabClock_ + dt / glm::max(tuning.feel.throwChargeSeconds, 0.05f),
                1.0f);
            actionProgress_ = grabClock_;
        } else {
            constexpr f32 kLoft = 0.15f; // hand-tuned
            const f32 speed = glm::mix(tuning.feel.throwMinSpeed,
                                       tuning.feel.throwMaxSpeed, grabClock_);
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
    const Vec3 eye = feet + Vec3 { 0.0f, tuning.feel.eyeHeight, 0.0f };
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
    const str name = displayNameOf(ctx, handsTarget_);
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

} // namespace game
