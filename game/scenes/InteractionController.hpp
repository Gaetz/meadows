#pragma once

#include <functional>

#include "engine/core/Defines.hpp"
#include "engine/core/Guid.hpp"
#include "engine/ecs/World.hpp"       // ecs::Entity, flecs::query
#include "engine/physics/Physics.hpp" // phys::BodyId
#include "game/InputActions.hpp"      // game::ActionMap
#include "world/scene/Components.hpp" // world::Transform, DoorTarget, RefId

namespace platform {
class Input;
}
namespace data {
class FormDatabase;
class TextTable;
}
namespace render {
class MeshCache;
struct TerrainParams;
}
namespace gameplay {
struct GameClock;
struct GameTuning;
class GameplayTagRegistry;
struct Event;
}

namespace game {

struct Npc;
class LooseProps;
class PendingSaveLayer;

// The scene systems the generic [E] interaction touches, bundled so the
// prompt scan, the travel/rest fade machine, and the talk toast are decoupled
// from LandscapeScene. The scene rebuilds it each call from its
// own members — references, a few scalars, and the actions that stay scene
// territory as closures (the SculptContext publish pattern). Mirrors
// EditorContext / StreamingContext / NpcContext.
struct InteractionContext {
    data::FormDatabase& forms;
    flecs::query<const world::Transform, const world::DoorTarget>& doorQuery;
    flecs::query<const world::Transform, const world::RefId>& interactQuery;
    const vector<uptr<Npc>>& npcs; // dead actors are searched, not talked to
    platform::Input& input;
    gameplay::GameClock& gameClock;
    const gameplay::GameTuning& gameTuning;
    const data::TextTable& texts; // Player-facing strings by key
    PendingSaveLayer& pendingSave; // item pickup flushes enabled = false
    phys::PhysicsWorld* physics;   // fade-in floor probe
    phys::CharacterBody* player;   // the aiming eye
    ecs::Entity playerEntity;
    Vec3 cameraForward;
    bool playMode; // mode == Play (prompts only exist in first person)
    // Scene actions fired by [E] or at the black of the fade:
    std::function<void(const core::Guid& targetReference)> travel;
    std::function<void(ecs::Entity partner, const core::Guid& dialogue)>
        openDialogue;
    std::function<void(ecs::Entity container)> openContainer;
    std::function<bool(const str& screen)> tryShowScreen; // workstation UI
    // [E]/[X] fires through the action layer, never a raw key.
    const ActionMap* actions { nullptr };
    // [E] on a grave = the homage (toast + cue —
    // scene territory); [F] on a dead FOLLOWER's corpse = bury him here
    // (FollowerController::buryOnSpot behind the closure).
    std::function<void(ecs::Entity grave)> homage;
    std::function<void(ecs::Entity corpse)> buryCorpse;
    // v1: [E] on a mount (furniture category
    // "mount", the grave idiom) — the scene destroys the capsule and
    // hands the frame over to RideController.
    std::function<void(ecs::Entity mount)> mountRide;
    // [E] on a container furniture (mine chest): the scene lazily rolls
    // the form's loadout into the Inventory, then opens the transfer UI.
    std::function<void(ecs::Entity chest)> openChest;
    // [E] on a lever (dungeon locks): the scene opens the paired barrier
    // (world::barrierForLever inverts lever reference -> barrier).
    std::function<void(ecs::Entity lever)> pullLever;
    // [E] on a ladder: the scene hands it to the player controller
    // (PlayerController::beginClimb), which climbs it.
    std::function<void(ecs::Entity ladder)> climbLadder;
    // Sleep in a bed, fired at the black of the fade: the scene runs
    // gameplay::sleepCharacter over the player (clock, needs, regen,
    // injury recovery — the time-skip path).
    std::function<void(f32 hours)> applySleep;
    // Wait (campfire): same skip WITHOUT the sleep-need restore.
    std::function<void(f32 hours)> applyWait;
    // The tag registry (the player's State.Sneaking; the stabilize and
    // knock-out calls sync the life-state mirror tags).
    const gameplay::GameplayTagRegistry* gameTags { nullptr };
    // [F] on an unconscious body: the player's finishing blow — a heavy
    // charged while [F] is held (PlayerController::beginFinish).
    std::function<void(ecs::Entity body)> finishActor;
    // The player holds a weapon: bare hands finish no one (no [F]).
    bool playerArmed { true };
    // Crouched [E] on an unaware peaceful actor: his pockets (the
    // container screen in pickpocket mode, UiRouter).
    std::function<void(ecs::Entity victim)> pickpocket;
    // [E] held on an object on the ground or a small prop: the grab. Its
    // body comes from the shared LooseProps (cooked from its mesh); the
    // scene retires its static collider. Null = no grab. The terrain is
    // null indoors (no ground snap there).
    LooseProps* looseProps { nullptr };
    const render::MeshCache* meshes { nullptr };
    const render::TerrainParams* terrain { nullptr };
    std::function<void(ecs::Entity prop)> retireCollider;
};

// Generic interaction extracted from LandscapeScene: the aim
// scan + [E] prompt (doors, items, actors, corpses, furniture), the fade
// state machine that carries travel and rest through black, and the talk
// toast. performTravel itself STAYS in the scene (a worldspace swap is
// streaming/scene territory); the machine fires it through ctx.travel.
class InteractionController {
public:
    // Per frame while the sim runs: prompt scan, [E] dispatch, fade advance.
    void update(f32 dt, const InteractionContext& ctx);

    // Menus' "wait N hours": clock + needs decay, NO bed recovery.
    void wait(f32 hours, const InteractionContext& ctx);

    // Arm a travel through the fade (doors do this internally; onEnter's
    // dev-start-interior boot uses it directly).
    void beginTravel(const core::Guid& targetReference);

    // Arm any scene action through the fade: out, `atBlack` runs at black,
    // in (the defeated player's time skip).
    void fadeThrough(std::function<void()> atBlack);

    // The toast line over the HUD (quest updates, saves, crime...).
    void say(str line, f32 seconds);

    // A blow on the player breaks off the stabilizing he was kneeling at.
    void onHitTaken(const gameplay::Event& event, ecs::Entity playerEntity);

    // On his knees by an unconscious body, stabilizing it: the player
    // controller holds him still and lowers his eye.
    bool kneeling() const { return holds(Hands::Kneeling); }
    // A body over the shoulder (Shift+[E] held on it): the player
    // controller sheathes, slows him down and forbids sprint, jump, dodge
    // and sneak; [E] lays the body down in front of him.
    bool carrying() const { return holds(Hands::Carrying); }
    // An object held in front of the eye ([E] held on it, then it stays
    // up by itself): the player controller keeps his hands off the
    // weapon; [E] sets it down, [F] throws it — held, [F] charges the
    // throw (the ring) and lets fly on release.
    bool grabbing() const { return holds(Hands::Grabbing); }
    // The world goes (map swap, scene exit): the grabbed object and the
    // carried body are let go.
    void dropHeld(const InteractionContext& ctx);
    // The progress ring at the crosshair: the stabilizing under way, 0..1;
    // negative = no ring.
    f32 actionProgress() const { return actionProgress_; }

    // onEnter re-init: clear fade, pending actions, prompt and toast.
    void reset();

    // HUD/ImGui reads (the scene ANDs its own playMode where relevant).
    bool promptVisible() const {
        return promptEntity.is_alive() && fade_ == Fade::Clear &&
               !promptLabel_.empty();
    }
    const str& promptLabel() const { return promptLabel_; }
    bool talkVisible() const {
        return talkTimer > 0.0f && !talkLine_.empty();
    }
    const str& talkLine() const { return talkLine_; }
    f32 fadeAlpha() const { return fadeAlpha_; }
    bool fading() const { return fade_ != Fade::Clear; }

private:
    // GENERIC interaction (E) — doors travel, items land
    // in the inventory, actors talk, furniture rests.
    enum class PromptKind : u8 { None, Door, Item, Actor, Corpse,
                                 Furniture,
                                 Unconscious, // stabilize, search, finish
                                 Prop,        // a small static to grab
                                 Grave,      // homage [E] / deposit [F]
                                 Mount,      // ride it
                                 Container,  // loot it (mine chest)
                                 Lever,      // pull it (dungeon locks)
                                 Ladder };   // climb it
    // The frame's prompt, in order: the aim scan (the nearest
    // interactable in front of the eye sets promptEntity / promptKind),
    // its label, then what [E] and [F] do on it.
    void scanPrompt(const InteractionContext& ctx);
    str labelFor(const InteractionContext& ctx) const;
    void onInteract(const InteractionContext& ctx);
    void onInteractAlt(const InteractionContext& ctx);

    // What the hands are at: one state and one target, every change
    // through setHands (which restarts the state's clock).
    enum class Hands : u8 {
        Empty,
        Arming,   // the tap-or-hold gesture, armed on handsTarget_
        Kneeling, // stabilizing handsTarget_
        Carrying, // handsTarget_ over the shoulder
        Grabbing, // handsTarget_ held in front of the eye
    };
    void setHands(Hands hands, ecs::Entity target = {});
    bool holds(Hands hands) const {
        return hands_ == hands && handsTarget_.is_alive();
    }
    // The grabbed object in the hand: held, being lowered ([E]) or its
    // throw being charged ([F] held).
    enum class GrabPhase : u8 { Held, SettingDown, Charging };

    // The fade through black: out, the armed action at black, in.
    enum class Fade : u8 { Clear, Out, In };
    // What runs at the black of the fade — one action at a time.
    struct AtBlack {
        enum class Kind : u8 { None, Travel, Rest, Action };
        Kind kind { Kind::None };
        core::Guid travel {};            // Travel: the target marker reference
        f32 hours { 0.0f };              // Rest: the rest/sleep
        std::function<void()> action {}; // Action: a scene action
    };
    void beginFade(AtBlack atBlack);
    void tickFade(f32 dt, const InteractionContext& ctx);

    // Rest/sleep on furniture, at the black of the
    // fade — gameplay::sleep() advances the game clock (the sky follows
    // on the next frame), decays hunger/thirst over the skipped time,
    // restores the sleep need, and accrues Rest (the injury/resonance
    // recovery precondition). NPC schedules re-evaluate on their next
    // slot check and warp forward.
    void rest(f32 hours, const InteractionContext& ctx);

    // The stabilizing on the knees: advances it, breaks it off (a step
    // taken once kneeling, attacking, jumping, the body no longer in need
    // or out of reach) or completes it (gameplay::stabilize). True while
    // the player kneels.
    bool updateKneel(f32 dt, const InteractionContext& ctx);

    // What a quick press does on a target whose hold does something
    // else. On a body, a companion (active follower) is tended first —
    // [E] stabilizes, Shift+[E] searches — anyone else searched first —
    // [E] searches, Shift+[E] stabilizes; a corpse is searched either
    // way. An object on the ground is taken; a prop has no tap.
    enum class TapAction : u8 { None, Take, Search, Stabilize };
    void startTapAction(TapAction action, ecs::Entity target,
                        const InteractionContext& ctx);
    // Into the inventory; the reference stays disabled (pending layer).
    void takeItem(ecs::Entity item, const InteractionContext& ctx);
    // What the hold does: Shift+[E] lifts a body onto the shoulder, [E]
    // grabs an object or a prop.
    enum class HoldAction : u8 { Carry, Grab };

    // The tap-or-hold gesture, armed on the press: released before
    // interactHoldSeconds it runs holdTap_, held that long it runs
    // holdAction_ (the ring shows the hold). Dropped when the target gets
    // out of reach.
    void armHold(ecs::Entity target, TapAction tap, HoldAction hold);
    void updateHold(f32 dt, const InteractionContext& ctx);
    // An object the hand can take: on the ground or a small prop (a
    // StaticForm that snaps to the ground and carries no light, flame or
    // sound), its mesh resident and no larger than grabMaxRadius (its
    // largest half extent). Returns that half extent, negative when not.
    f32 grabRadius(const InteractionContext& ctx, ecs::Entity target) const;
    void startGrab(ecs::Entity target, const InteractionContext& ctx);
    // The grabbed object follows the eye, kinematic (it shoves what it
    // meets), kept out of the player's capsule and off the ground under
    // it; [E], [F], a fall or a fade let it go. True while grabbing: the
    // scan stays off and the prompt names the two ways out.
    bool updateGrab(f32 dt, const InteractionContext& ctx);
    // Dynamic again, at `velocity` (zero = set down).
    void releaseGrab(const InteractionContext& ctx, const Vec3& velocity);
    // The body on the shoulder follows the eye; [E] (a fall, a fade)
    // lays him down. True while carrying: the scan stays off.
    bool updateCarry(f32 dt, const InteractionContext& ctx);
    void dropCarried(const InteractionContext& ctx);

    ecs::Entity promptEntity {};
    PromptKind promptKind { PromptKind::None };
    str promptLabel_;
    str talkLine_; // placeholder dialogue bubble / toast
    f32 talkTimer { 0.0f };
    Hands hands_ { Hands::Empty };
    ecs::Entity handsTarget_ {};
    f32 handsSeconds_ { 0.0f }; // in the state: the hold, the kneel
    // Kneeling: a move key still held from the walk up does not break the
    // kneel, only a step pressed once every move key was let go.
    bool kneelMoveReleased_ { false };
    // Arming: what the tap and the hold do.
    TapAction holdTap_ { TapAction::None };
    HoldAction holdAction_ { HoldAction::Carry };
    // Grabbing: the object's body, its half extent, how far its mesh
    // reaches below its pivot, and the phase's clock (SettingDown: the
    // seconds lowered; Charging: the throw's charge, 0..1).
    phys::BodyId grabBody_ { 0 };
    f32 grabRadius_ { 0.0f };
    f32 grabBelow_ { 0.0f };
    GrabPhase grabPhase_ { GrabPhase::Held };
    f32 grabClock_ { 0.0f };
    f32 actionProgress_ { -1.0f };
    Fade fade_ { Fade::Clear };
    AtBlack atBlack_;
    f32 fadeAlpha_ { 0.0f }; // 0 = clear, 1 = black
    // Travel fade: extra seconds spent holding at black while the arrival
    // floor's collider is still cooking (see the fade-in probe).
    f32 fadeHoldSeconds { 0.0f };
};

} // namespace game
