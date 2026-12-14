#pragma once

#include <functional>

#include <glm/glm.hpp> // Vec2/Vec4 by value (Defines only forward-declares glm)

#include "engine/core/Defines.hpp"
#include "engine/ecs/World.hpp" // ecs::Entity
#include "gameplay/ability/DerivedStats.hpp"
#include "gameplay/ability/GameplayTags.hpp"
#include "gameplay/event/EventBus.hpp" // gameplay::Event
#include "gameplay/inventory/Inventory.hpp"
#include "gameplay/stats/GameClock.hpp"
#include "gameplay/stats/StatsTuning.hpp"

namespace core {
class Rng;
}
namespace data {
class FormDatabase;
class TextTable;
struct WeaponForm;
}
namespace render {
struct Camera3D;
}

namespace game {

struct Npc;
class InteractionController;
class ScreenStack;

// The scene systems the defeated player's fate touches. The scene rebuilds
// it per call (references plus the closures that stay its territory).
struct PlayerDefeatContext {
    const data::FormDatabase& forms;
    const data::TextTable& texts;
    const gameplay::GameplayTagRegistry& gameTags;
    const gameplay::DerivedStatRegistry& derivedStats;
    const gameplay::StatsTuningForm& statsTuning;
    gameplay::GameClock& gameClock;
    core::Rng& combatRng; // the finish rolls and the robbery (§8 seeded)
    const vector<uptr<Npc>>& npcs;
    InteractionController& interaction; // the fade, the toast
    ScreenStack& screenStack;           // the death screen
    ecs::Entity playerEntity;
    // The player's resolved equipment modifiers (the time skip ticks him).
    std::function<gameplay::StatModifiers()> equipmentMods;
    // Arms the fade whose black runs waitOut (the scene owns the wiring:
    // the closure re-enters this controller with a fresh context).
    std::function<void()> fadeToSkip;
    // What arms an NPC with no Equipment at all (wieldedWeapon).
    const data::WeaponForm* npcFallbackWeapon { nullptr };
};

// The defeated player (docs/STATS.md §4). When he falls unconscious, the
// hostiles within defeatEngageRadius each roll their finish chance (none
// for one with bare hands: he cannot finish anyone). The
// first success is his killer: the player's view turns to him over
// finishTurnSeconds, then he closes in and strikes (Npc::finishing; a hit
// on an unconscious actor kills him). A killer who falls before the blow
// lets the others spare him. Spared, the nearest robs him (the robbery rule
// is gameplay::robDefeated). An active follower able to come (alive,
// standing, within aidSearchRadius) gets aidWaitSeconds of real time to
// stabilize him (NpcScheduleController::tendAlly) under a dark veil; then
// the screen fades and the unconscious time skip runs at black — the
// general rule, he wakes or dies alone, stabilized or not; awake, his
// enemies leave him alone for defeatSpareHours. Dead, by any cause, the
// screen tints red, then black, then the death screen takes the game.
class PlayerDefeatController {
public:
    // Per frame, after the frame's hits landed: watches the player's life
    // state and runs the finish and the death clocks.
    void update(f32 dt, const PlayerDefeatContext& ctx);

    // After the player's own look input: while a killer comes for him,
    // turns the view to the killer (over finishTurnSeconds, then follows
    // him).
    void steerLook(render::Camera3D& camera,
                   const gameplay::StatsTuningForm& tuning);

    // The death tint drawn over the world (rgba, alpha 0 = none).
    Vec4 veil(const gameplay::StatsTuningForm& tuning) const;

    // At the black of the fade: the unconscious time skip, then the wake
    // (spare + toast) or the death.
    void waitOut(const PlayerDefeatContext& ctx);

    // A blow from the player ends the spare of the NPC he struck.
    void onHitTaken(const PlayerDefeatContext& ctx,
                    const gameplay::Event& event);

    // onEnter re-init.
    void reset();

private:
    // Standing; a killer coming (Finishing); spared and unconscious,
    // waiting for a follower under the dark veil (AwaitingAid), then the
    // fade armed whose black runs waitOut (FadingToSkip); Dead.
    enum class Phase : u8 { Standing, Finishing, AwaitingAid, FadingToSkip, Dead };
    // THE transition: sets the phase and restarts what it clocks.
    void enter(Phase phase);
    void beginSkip(const PlayerDefeatContext& ctx);

    void fall(const PlayerDefeatContext& ctx);
    void finish(f32 dt, const PlayerDefeatContext& ctx);
    void stopFinish(const PlayerDefeatContext& ctx);
    void spare(const PlayerDefeatContext& ctx, const vector<Npc*>& band);
    // While he lies unconscious waiting for a follower: true once the
    // skip should run (stabilized, no follower can come, or the wait is
    // over).
    bool aidSettled(f32 dt, const PlayerDefeatContext& ctx);
    void die();

    Phase phase_ { Phase::Standing };
    ecs::Entity killer_ {};          // the finisher, while Finishing
    f32 finishSeconds_ { 0.0f };     // since the killer was picked
    bool finishLanded_ { false };    // the killer's blow reached him
    bool lookArmed_ { false };       // lookFrom_ holds the turn's start
    Vec2 lookFrom_ { 0.0f };         // camera yaw, pitch when it began
    f32 deathSeconds_ { 0.0f };      // since death, drives the veil
    f32 aidSeconds_ { 0.0f };        // since the wait began
    str tender_;                     // the follower who knelt by him
    vector<u64> spared_;                  // entity ids of the robbers' band
    vector<gameplay::ItemStack> taken_;   // what was robbed, for the toast
    str robber_;                          // who robbed him, for the toast
};

} // namespace game
