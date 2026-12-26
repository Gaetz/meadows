#pragma once

#include <functional>
#include <map>
#include <optional>
#include <utility>

#include "engine/anim/FootPlant.hpp"
#include "engine/anim/Anim.hpp"
#include "engine/anim/Inertialize.hpp"
#include "engine/anim/Retarget.hpp" // anim::JointPath
#include "engine/core/Defines.hpp"
#include "engine/render/SceneView.hpp"
#include "engine/rhi/Rhi.hpp"
#include "game/CharacterLibrary.hpp"
#include "gameplay/combat/MeleeSwing.hpp"
#include "gameplay/combat/WeaponCarry.hpp"

namespace assets {
class AssetDatabase;
}
namespace data {
struct WeaponForm;
}
namespace rhi {
class Device;
}

namespace phys {
class PhysicsWorld;
}

namespace game {

struct RigData;

struct PlayerBodyContext {
    rhi::Device& device;
    data::FormDatabase& forms;
    assets::AssetDatabase& assetDb;
    CharacterLibrary& characters;
    // The look the player made (null = the data's default appearance).
    const world::CharacterDraft* look;
    // The skeleton and clips of a glTF asset, from the NPC rig cache.
    std::function<const RigData*(const core::Guid& asset)> rig;
    // The eye over the feet, upright: the body is made to that size.
    f32 eyeHeight { 1.7f };
};

// The player's own body, seen from its eyes (docs/PERSONNAGES.md,
// "première personne"). It is the character the creator made, whole but
// for the head, where the camera stands: whatever he looks at of himself,
// there is a body there and no hole in it. THE ANIMATION IS THE AUTHORITY OVER THE BLADE: the
// sword is drawn in the animated hand, and the melee hit test follows that
// same blade (PlayerController reads weaponSocket()), as it does for NPCs.
//
// It is built in layers. The BASE is the characters' own graph (idle, and
// walk, jog, sprint mixed by the speed), its legs turned the way he goes;
// its feet on the ground that is there and its trunk hung under the eye.
// Empty-handed it is all there is. A weapon's
// clips give the ARMS over it: they stay on their shoulders and take the
// hands where the clip has them before the eye, wherever it looks; the
// base's arm swing still reaches the hands in part.
//
// What the weapon layer plays is data (data::FirstPersonAnimForm). A clip
// gives the turns of the bones and where its hands go before its own eye;
// the arms are then bent to put this body's hands there, so the reach of a
// blow is an arm and a blade, whatever the clip.
//
// The weapon's swing timings stay the clock of the fight: the attack clip
// is warped onto them — its wind-up over the swing's wind-up, its fastest
// stretch over the active window, the rest over the recovery.
class PlayerBody {
public:
    // What the body does this frame.
    struct Frame {
        Vec3 feet { 0.0f };
        f32 yaw { 0.0f };   // the camera's
        f32 pitch { 0.0f }; // the camera's: the arms turn with the look
        f32 eyeHeight { 1.6f };
        Vec3 eye { 0.0f }; // the camera the picture is taken from
        // Of it, what the tilt of the head did: ahead and up. `eyeHeight`
        // leaves it out, the body does not follow it.
        Vec2 headShift { 0.0f };
        Vec3 velocity { 0.0f }; // over the ground, m/s
        bool grounded { true };
        bool jumping { false }; // off the ground by his own legs
        bool bentLow { false };
        // The eye over the feet as this stance has it. Knocked flat,
        // `eyeHeight` is far less: the body then sinks with the view.
        f32 stanceEyeHeight { 1.6f };
        f32 standingEyeHeight { 1.6f }; // the same, upright
        const phys::PhysicsWorld* physics { nullptr }; // under the feet
        // The weapon out, or on its way out or away (`carry`); null = none,
        // or one the body does not animate (the fists keep the simulated
        // viewmodel).
        const data::WeaponForm* weapon { nullptr };
        gameplay::WeaponCarry carry;
        // A bow: how far it is drawn (0..1, -1 = it is not), how far the next
        // arrow is on its way to the string (0..1, -1 = it is there), and
        // whether there is one.
        f32 pull { -1.0f };
        f32 nocking { -1.0f };
        bool arrow { true };
        bool visible { false };
        f32 trail { 0.0f }; // opacity of the blade's smear
        const gameplay::MeleeSwing* swing { nullptr };
        gameplay::SwingTiming timing {};
    };

    // Bakes the body and fetches its clips; rebuilt when invalidated (a
    // new look). false = no character base on this machine: the game keeps
    // the bare sword it had.
    bool ensure(const PlayerBodyContext& ctx);
    void invalidate() { dirty_ = true; }
    void destroy(rhi::Device& device);
    bool ready() const { return assets_ != nullptr && vertices_.id != 0; }

    // Takes up a weapon's set of clips, built on first use. Call it every
    // frame, after ensure and before update.
    void wield(const PlayerBodyContext& ctx, const data::WeaponForm* weapon);

    // Tries another animation in a slot (idle, attack, heavy, block): the
    // first asset of `assets` that holds one named `animation`. To audition
    // clips from the console (`fp clip`); the data's AnimClipForms are what
    // a build ships. The message says what was found.
    str audition(const PlayerBodyContext& ctx, const str& slot,
                 const str& animation, const vector<core::Guid>& assets);

    // Freezes a slot of the set in hand at a moment of its clip (idle,
    // block, heavy, or an attack's number, with a "c" for it chained), to
    // look at it; an empty slot
    // lets go. Console `fp hold`. false = no such clip.
    bool hold(const str& slot, f32 seconds);

    void update(const Frame& frame, f32 dt);
    // The body has legs that walk: its steps are the ones to be heard.
    bool walks() const { return shown_ && base_ != nullptr; }
    // Feet that came down on the ground since last asked.
    u32 takeSteps() { return std::exchange(steps_, 0u); }
    void extract(render::RenderSnapshot& out) const;
    // What the attack does to the view: pitch, yaw, roll in Camera3D's own
    // senses, radians. The clip's, eased from one clip to the next.
    Vec3 eyeMotion() const { return eyeMotion_; }

    // Moves the hands of the set in use before the eye, to tune
    // FirstPersonAnimForm's viewRaise, viewOffset and strikeView live
    // (`fp view`).
    // false = no weapon in hand.
    bool setView(f32 raiseDegrees, const Vec3& offset, f32 strikeView);

    // The hand's weapon socket in world space, as of the last update: the
    // grip at its origin, the blade along its +y. nullopt while the body
    // is not shown or does not hold the weapon: the simulated one serves.
    std::optional<Mat4> weaponSocket() const;
    // The same, relative to Frame::eye: what the held weapon is drawn by
    // (RenderSnapshot::MeshInstance::eyeTransform).
    std::optional<Mat4> weaponSocketFromEye() const;
    // The body plays a weapon that is not in its hand yet, or no more:
    // nothing is to be drawn there.
    bool handEmpty() const { return shown_ && held_ && !inHand_; }
    // A bow in hand: how far its string is back (0..1), and the arrow, on
    // the string or in the fingers (nock at the origin, tip along +y,
    // relative to Frame::eye).
    f32 stringPull() const { return stringPull_; }
    std::optional<Mat4> arrowFromEye() const;

private:
    enum class ArrowPlace : u8 { None, Hand, String };

    // One clip of the body, on the base's reference skeleton. The right
    // side is [0], the left [1].
    struct Clip {
        anim::AnimClip clip;
        // Attack clips: where the wind-up ends and where the strike ends,
        // in clip seconds.
        f32 strikeStart { 0.0f };
        f32 strikeEnd { 0.0f };
        // A raised guard goes round from here to its end; < 0 = its last
        // pose is held.
        f32 holdFrom { -1.0f };
        // The weapon is in the hand from `take` until `stow`.
        f32 take { 0.0f };
        f32 stow { 1.0e9f };
        // Where an archer's arrow is from each moment on (FirstPersonAnimForm
        // names the events), in order.
        vector<std::pair<f32, ArrowPlace>> arrow;
        // Where the clip's hands and elbows go from its own eye, at this
        // body's arm length. Empty = the body's pose stands.
        array<anim::JointPath, 2> hand;
        array<anim::JointPath, 2> elbow;
        // Made for the first person: its rig holds the eye it is seen from
        // (a joint "fp_eye"), and it is shown as it is.
        bool asAuthored { false };
        // How the clip moves its eye, 60 keys a second: turns about the
        // body's x, y and z (radians). Empty = it does not.
        vector<Vec3> eye;
        // Attack clips: the blade over the strike and a little past it, the
        // grip end and the tip, in the body's space before it follows the
        // look (the trail is drawn from it).
        struct Blade {
            Vec3 grip { 0.0f };
            Vec3 tip { 0.0f };
        };
        vector<Blade> blade;
    };
    // One light attack: from the guard, and from the end of the one before.
    struct Attack {
        Clip clip;
        Clip chained;
    };
    // A FirstPersonAnimForm, ready to play.
    struct Set {
        str eyeJoint;
        Vec3 eyeOffset { 0.0f };
        f32 viewRaise { 0.0f }; // radians
        Vec3 viewOffset { 0.0f };
        f32 strikeView { 1.0f };
        Vec3 shoulderOffset { 0.0f };
        Mat4 grip { 1.0f };
        f32 leftHandGrip { 0.0f };
        array<f32, 2> sway { 0.0f, 0.0f }; // weapon hand, free hand
        f32 lookLag { 0.0f };
        bool offHand { false }; // held in the left hand: a bow
        size_t weaponHand() const { return offHand ? 1 : 0; }
        Clip idle;
        Clip block;
        Clip parry;
        Clip heavy;
        Clip thrust;
        Clip unsheathe;
        Clip sheathe;
        Clip pull;
        Clip loose;
        vector<Attack> attacks;
    };
    Clip* slotOf(Set& set, const str& slot);
    bool fitClip(const PlayerBodyContext& ctx, const core::Guid& asset,
                 const str& animation, f32 start, f32 end, const Set* set,
                 Clip& out);
    bool fetchClip(const PlayerBodyContext& ctx, const core::Guid& id,
                   const Set* set, Clip& out);
    void findStrike(Clip& clip);
    // Records an attack clip's blade (Clip::blade).
    void traceBlade(const Set& set, Clip& clip);
    void extractTrail(render::RenderSnapshot& out) const;
    void pose(const Clip& clip, f32 time, anim::Pose& out);
    // Where the weapon is held before: the eye, tilted and carried by it.
    struct Look {
        f32 pitch { 0.0f };
        Vec2 shift { 0.0f }; // Frame::headShift
    };
    // `view` = the share of the set's raise and offset in force.
    // `sway` = how far the stride carries each hand off its place, `lag` =
    // how far the hands are behind the view (turns about y and x, radians),
    // `look` = what they follow. `over` = the clip's pose, `out` = the
    // body whose arms take it.
    void reach(const Set& set, const Clip& clip, f32 time, f32 view,
               const array<Vec3, 2>& sway, const Vec2& lag, const Look& look,
               const anim::Pose& over, anim::Pose& out);
    // A bow: the right hand brought onto the string, as far as it holds it;
    // reads back how far that draws it.
    void holdString(const Set& set, bool drawing, anim::Pose& out);
    // Where the arrow is at a moment of a clip, and how far it is between
    // the quiver and the string (0..1).
    std::pair<ArrowPlace, f32> arrowAt(const Clip& clip, f32 time) const;
    // The weapon's frame in the body's space: its origin the middle of the
    // fist (a bow) or the guard above it.
    Mat4 socketOf(const Set& set, const vector<Mat4>& model) const;
    void buildLocomotion(const PlayerBodyContext& ctx);
    // The base layer this frame, and the arms' swing in it.
    void locomotion(const Frame& frame, f32 dt, anim::Pose& out);
    void followLook(const Frame& frame, f32 dt);
    void hangFromEye(anim::Pose& out);
    Vec3 handPlace(const anim::Pose& posed, size_t side);

    CharacterAssets* assets_ { nullptr };
    bool dirty_ { true };
    bool failed_ { false };
    anim::Skeleton skeleton_;
    anim::Pose pose_;
    anim::Pose before_; // the frame before: the speed a new clip inherits
    f32 beforeDt_ { 0.0f };
    anim::Inertializer transition_;
    // The eye's motion rides the same transitions, as a pose of one joint.
    anim::Pose eye_ { anim::JointPose {} };
    anim::Pose eyeBefore_ { anim::JointPose {} };
    anim::Inertializer eyeTransition_;
    Vec3 eyeMotion_ { 0.0f };
    const Clip* playing_ { nullptr }; // last frame's
    vector<Mat4> jointModel_;
    vector<Mat4> palette_;
    Clip idle_; // empty hands, where the data has no graph for the base
    uptr<anim::GraphDesc> baseGraph_; // `base_` references it
    u32 steps_ { 0 };
    uptr<anim::GraphInstance> base_;
    vector<f32> weaponLayer_; // per joint: 1 from the upper arms down
    i32 waist_ { -1 };
    i32 head_ { -1 };
    Vec3 headRest_ { 0.0f }; // model space
    // Per clip of the base graph: where the hands are on average over it;
    // their swing is what they do around that.
    vector<array<Vec3, 2>> handMean_;
    anim::FootPlanter feet_;
    f32 airSeconds_ { 0.0f };
    // How far the weapon is behind the view, and how fast it catches up:
    // turns about the body's y and x, radians, before FirstPersonAnimForm's
    // share.
    Vec2 lag_ { 0.0f };
    Vec2 lagSpeed_ { 0.0f };
    std::optional<Vec2> lookedAt_; // last frame's yaw and pitch
    array<Vec3, 2> swing_ { Vec3 { 0.0f }, Vec3 { 0.0f } };
    f32 baseTime_ { 0.0f };
    f32 legTurn_ { 0.0f };    // the legs' heading off the body's, radians
    bool backwards_ { false };
    f32 swayShare_ { 1.0f };  // eased down while a blow is struck
    std::map<core::Guid, Set> sets_; // by form; addresses are kept
    Set* set_ { nullptr };           // the weapon's in hand
    array<core::Guid, 2> defaultSets_; // a melee weapon's, a bow's
    f32 time_ { 0.0f };
    const Clip* frozen_ { nullptr }; // `fp hold`
    f32 frozenAt_ { 0.0f };
    gameplay::SwingPhase lastPhase_ { gameplay::SwingPhase::Idle };
    u32 lastCombo_ { 0 };
    bool charged_ { false };   // the swing in flight was held back
    bool thrusting_ { false }; // the swing in flight was begun at a run
    f32 lastGuardHit_ { -1.0f };
    bool inHand_ { false };    // the weapon has been taken, not yet let go
    f32 stringHold_ { 0.0f };  // 1 = the right hand is on the string
    f32 stringPull_ { 0.0f };
    ArrowPlace arrowPlace_ { ArrowPlace::None };
    f32 arrowWay_ { 0.0f };
    f32 pullSeconds_ { 0.0f }; // the bow has been held drawn
    f32 cockedAt_ { 0.0f };    // how far into its clip, seconds
    array<i32, 2> hands_ { -1, -1 };
    Mat4 handFrame_ { 1.0f }; // hand joint -> grip (CharacterAssets)
    Mat4 offHandFrame_ { 1.0f };
    array<i32, 2> knuckles_ { -1, -1 }; // the middle finger's
    i32 chest_ { -1 };
    f32 bodyEyeHeight_ { 1.55f };

    std::optional<Mat4> socketIn(const Mat4& space) const;
    Mat4 world_ { 1.0f };
    Mat4 fromEye_ { 1.0f }; // world_, relative to the camera's position
    Mat4 lookWorld_ { 1.0f }; // the weapon's space: the look followed
    const Clip* trailClip_ { nullptr }; // null = no blade in flight
    f32 trailTime_ { 0.0f };
    f32 trailOpacity_ { 0.0f };
    bool shown_ { false };
    bool held_ { false }; // the weapon is in the animated hand

    rhi::BufferHandle vertices_ {};
    rhi::BufferHandle indices_ {};
    u32 indexCount_ { 0 };
    render::RenderSnapshot::SkinnedPart skin_;
};

} // namespace game
