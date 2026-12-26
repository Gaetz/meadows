#pragma once

#include "data/forms/Form.hpp"
#include "data/forms/Vocabularies.hpp"

// Animation data Forms. The anim RUNTIME lives in
// engine/anim (flat structs, no data:: dependency); world/scene/AnimBridge
// maps these Forms onto it. Variable-cardinality data (events, states,
// transitions) follows the CHILD-RECORD convention: children carry
// `parent` and are queried via data::childrenOf (FormQuery.hpp) — a mod
// adds an anim event or a graph state by adding one record.
//
// HOW TO FILL: the graph model is deliberately minimal
// (float params + tag gates). Add layers/masks fields by APPENDING.

namespace data {

class FormTypeRegistry;

// One clip: an animation inside a glTF asset.
struct AnimClipForm : Form {
    core::Guid asset;   // glTF file (VFS guid)
    str animationName;  // named animation inside the glTF ("" = first)
    f32 rate { 1.0f };
    bool loop { true };
    // Plays only the [start, end] stretch of the animation (seconds; end
    // < 0 = to its end). start == end freezes one frame: a held pose.
    f32 start { 0.0f };
    f32 end { -1.0f };

    REFLECT_BEGIN(AnimClipForm, Form)
        REFLECT_FIELD(asset)
        REFLECT_FIELD(animationName)
        REFLECT_FIELD(rate)
        REFLECT_FIELD(loop)
        REFLECT_FIELD(start)
        REFLECT_FIELD(end)
    REFLECT_END()
};

// A tagged moment on a clip's timeline: hit frames (GAS damage windows),
// footsteps (audio by ground material), FX spawns. THE anim->gameplay
// bridge — the runtime fires `name` through a callback at `time`.
struct AnimEventForm : Form {
    core::Guid parent; // AnimClipForm
    f32 time { 0.0f }; // seconds, at rate 1
    str name;          // "Hit", "Footstep", "SpawnFx:Cue.Slash"...

    REFLECT_BEGIN(AnimEventForm, Form)
        REFLECT_FIELD(parent)
        REFLECT_FIELD(time)
        REFLECT_FIELD(name)
    REFLECT_END()
};

// An animation controller: states + transitions, evaluated per entity.
// Parameters are floats (speed, posture...) plus gameplay-tag gates
// resolved through a callback — the graph never touches gameplay types.
struct AnimGraphForm : Form {
    core::Guid initialState; // AnimStateForm

    REFLECT_BEGIN(AnimGraphForm, Form)
        REFLECT_FIELD(initialState)
    REFLECT_END()
};

struct AnimStateForm : Form {
    core::Guid parent; // AnimGraphForm
    core::Guid clip;   // AnimClipForm
    f32 speed { 1.0f };
    // Anti-foot-sliding (in-place animation): playback rate is
    // scaled by (entity speed / referenceSpeed) when > 0.
    f32 referenceSpeed { 0.0f };
    // The feet follow the ground under them where it is not level: standing,
    // walking. Leave it off for a jump, a seat, a body lying down.
    bool planted { false };

    REFLECT_BEGIN(AnimStateForm, Form)
        REFLECT_FIELD(parent)
        REFLECT_FIELD(clip)
        REFLECT_FIELD(speed)
        REFLECT_FIELD(referenceSpeed)
        REFLECT_FIELD(planted)
    REFLECT_END()
};

// One gait of a BLENDED state: a state with such children plays no clip of
// its own, it mixes the two gaits around the entity's speed, in step with
// each other (their left feet are lined up when the graph is built). `speed`
// = the ground speed the cycle was made for, m/s: get it right and no foot
// slides, at any speed in between.
struct AnimGaitForm : Form {
    core::Guid parent; // AnimStateForm
    core::Guid clip;   // AnimClipForm, a looping cycle
    f32 speed { 1.0f };
    // The legs are thrown this much further than the clip has them: a short
    // cycle made to cover more ground without scuttling. `speed` counts it in
    // (the clip's own x stride).
    f32 stride { 1.0f };

    REFLECT_BEGIN(AnimGaitForm, Form)
        REFLECT_FIELD(parent)
        REFLECT_FIELD(clip)
        REFLECT_FIELD(speed)
        REFLECT_FIELD(stride)
    REFLECT_END()
};

// A transition between two states of the same graph. Fires when the float
// param crosses the threshold (compare: "greater" | "less") AND the
// optional tag gate passes. `blendTime` = cross-fade seconds.
struct AnimTransitionForm : Form {
    core::Guid parent; // AnimGraphForm
    core::Guid from;   // AnimStateForm (0 = any state)
    core::Guid to;     // AnimStateForm
    str param;         // float parameter name ("speed"...), "" = always
    str compare { "greater" };
    f32 threshold { 0.0f };
    str requiredTag;   // gameplay tag gate ("" = none)
    str blockedTag;
    f32 blendTime { 0.15f };
    bool waitForEnd { false }; // only fire when the clip finished (attacks)

    REFLECT_BEGIN(AnimTransitionForm, Form)
        REFLECT_FIELD(parent)
        REFLECT_FIELD(from)
        REFLECT_FIELD(to)
        REFLECT_FIELD(param)
        REFLECT_FIELD_ENUM(compare, vocab::kAnimCompares)
        REFLECT_FIELD(threshold)
        REFLECT_FIELD(requiredTag)
        REFLECT_FIELD(blockedTag)
        REFLECT_FIELD(blendTime)
        REFLECT_FIELD(waitForEnd)
    REFLECT_END()
};

// A bone table for retargeting (engine/anim/Retarget.hpp): how the joints
// of one family of source skeletons map onto the character rig. By default
// a source joint maps to the rig joint of the same name, case and
// `sourcePrefix` aside; RetargetBoneForm children name the exceptions. The
// table that binds the most joints of an asset is the one applied to it —
// a mod supports a new animation pack by adding one table.
struct RetargetMapForm : Form {
    str sourcePrefix; // stripped from the source names ("mixamorig:")

    REFLECT_BEGIN(RetargetMapForm, Form)
        REFLECT_FIELD(sourcePrefix)
    REFLECT_END()
};

// One exception of a table: source joint (prefix stripped) -> rig joint.
// An empty target leaves the source joint out.
struct RetargetBoneForm : Form {
    core::Guid parent; // RetargetMapForm
    str source;
    str target;

    REFLECT_BEGIN(RetargetBoneForm, Form)
        REFLECT_FIELD(parent)
        REFLECT_FIELD(source)
        REFLECT_FIELD(target)
    REFLECT_END()
};

// How a weapon is wielded seen from the player's own eyes
// (docs/PERSONNAGES.md, "première personne"): the clips its body plays,
// where their eye is, how the hands hold the grip. WeaponForm names one;
// a weapon that names none takes the one called "FirstPersonOneHanded", or
// "FirstPersonBow" if it shoots.
// The light attacks are FirstPersonAttackForm children, chained in order.
struct FirstPersonAnimForm : Form {
    core::Guid idle;  // AnimClipForm
    // AnimClipForm of the raised guard. Its last pose is held, or, with a
    // "Hold" event, it goes round from there to its end.
    core::Guid block;
    core::Guid parry; // AnimClipForm: a blow caught on that guard
    core::Guid heavy; // AnimClipForm of the charged swing; none = the light's
    core::Guid thrust; // AnimClipForm: an attack begun at a run; none = usual
    // AnimClipForms, played over WeaponForm.drawSeconds and sheatheSeconds.
    // The weapon is in the hand from the event "Take" on, until "Stow".
    core::Guid unsheathe;
    core::Guid sheathe;
    // A bow (offHand, projectileSpeed > 0): the clip of the string being
    // drawn, all of it over a full draw, and the one from the release to the
    // next arrow on the string, over WeaponForm.nockSeconds. Events say
    // where an arrow is: "ArrowOut" in the right hand, "Nock" on the string,
    // "Unnock" back in the hand, "ArrowAway" gone.
    core::Guid pull;
    core::Guid loose;
    // The left hand holds the weapon, the right one draws its string.
    bool offHand { false };
    // The eye the clips are seen from, in their own rig at rest: a joint
    // (a camera bone, the head) and an offset from it, metres.
    str eyeJoint { "head" };
    Vec3 eyeOffset { 0.0f };
    // A rig that carries a joint named "fp_eye" says it itself: its clips
    // are shown as they are, and the view fields below are not for them.
    // For clips posed to be seen from outside, which hold the hands low:
    // raises the weapon's about the eye (degrees), then moves it (metres; x
    // left, y up, z ahead). The arm bends to follow and never grows: past
    // its length the hand stays short.
    f32 viewRaise { 0.0f };
    Vec3 viewOffset { 0.0f };
    // The share of both left during a strike (0..1): such clips guard low
    // but strike before the eye already, and a raised strike passes over
    // its target's head.
    f32 strikeView { 1.0f };
    // Where the shoulders sit, off their place at rest (metres, the same
    // axes): brought forward, more of the arms shows. Looking down, they go
    // back to where shoulders are.
    Vec3 shoulderOffset { 0.0f };
    // The weapon in the fist, on top of the common grip: turned (degrees,
    // about x, then y, then z), then moved (metres), in the weapon's own
    // axes — the blade runs along +y.
    Vec3 gripTurn { 0.0f };
    Vec3 gripOffset { 0.0f };
    // Metres below the right hand where the left one holds the grip; 0 =
    // the left hand is free and plays the clip.
    f32 leftHandGrip { 0.0f };
    // How much of the arms' swing reaches the hands when the player walks or
    // runs (0..1): the weapon's, and the free hand's.
    f32 weaponSway { 0.2f };
    f32 freeHandSway { 0.7f };
    // How far the weapon falls behind a turn of the head before it swings
    // back: more for a heavier one, 0 = it is nailed to the view.
    f32 lookLag { 0.35f };

    REFLECT_BEGIN(FirstPersonAnimForm, Form)
        REFLECT_FIELD(idle)
        REFLECT_FIELD(block)
        REFLECT_FIELD(parry)
        REFLECT_FIELD(heavy)
        REFLECT_FIELD(thrust)
        REFLECT_FIELD(unsheathe)
        REFLECT_FIELD(sheathe)
        REFLECT_FIELD(pull)
        REFLECT_FIELD(loose)
        REFLECT_FIELD(offHand)
        REFLECT_FIELD(eyeJoint)
        REFLECT_FIELD(eyeOffset)
        REFLECT_FIELD(viewRaise)
        REFLECT_FIELD(viewOffset)
        REFLECT_FIELD(strikeView)
        REFLECT_FIELD(shoulderOffset)
        REFLECT_FIELD(gripTurn)
        REFLECT_FIELD(gripOffset)
        REFLECT_FIELD(leftHandGrip)
        REFLECT_FIELD(weaponSway)
        REFLECT_FIELD(freeHandSway)
        REFLECT_FIELD(lookLag)
    REFLECT_END()
};

// One light attack of a FirstPersonAnimForm. The strike runs from the
// clip's "HitOpen" event to its "HitClose"; a clip without them strikes
// where its blade moves fastest.
struct FirstPersonAttackForm : Form {
    core::Guid parent; // FirstPersonAnimForm
    core::Guid clip;   // AnimClipForm, wound up from the guard
    i32 order { 0 };   // place in the chain
    // AnimClipForm: the same blow wound up from the end of the one before,
    // played when it cuts in on it. None = `clip`.
    core::Guid chainClip;

    REFLECT_BEGIN(FirstPersonAttackForm, Form)
        REFLECT_FIELD(parent)
        REFLECT_FIELD(clip)
        REFLECT_FIELD(chainClip)
        REFLECT_FIELD(order)
    REFLECT_END()
};

void registerAnimFormTypes(FormTypeRegistry& registry);

} // namespace data
