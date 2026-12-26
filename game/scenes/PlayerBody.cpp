#include "game/scenes/PlayerBody.hpp"

#include "game/scenes/FootGround.hpp"

#include <algorithm>
#include <utility>
#include <tuple>
#include <map>
#include <cmath>
#include <cstdio>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include "data/forms/AnimForms.hpp"
#include "data/forms/CoreForms.hpp" // WeaponForm
#include "data/forms/FormQuery.hpp"
#include "engine/anim/Retarget.hpp"
#include "engine/anim/TwoBoneIk.hpp"
#include "engine/core/Log.hpp"
#include "engine/core/Math.hpp" // kPi
#include "engine/rhi/Device.hpp"
#include "game/WeaponMeshes.hpp"       // the bow's measures
#include "game/scenes/NpcDirector.hpp" // kSwordGrip, RigData
#include "gameplay/actors/CharacterForms.hpp"
#include "world/scene/AnimBridge.hpp" // resolveRetargetMap

namespace game {

namespace {

// The body in the snapshot: an id no entity carries.
constexpr u64 kPlayerBodyId = 0xC4A2AC70B0D10000ull;
// The body stands a little behind the eye: its chest out of the near
// plane, its arms still in view. [cpp-tuning]
constexpr f32 kBodyBack = 0.10f;
constexpr f32 kStateFade = 0.25f; // seconds from one clip to the next
constexpr f32 kGuardFade = 0.14f; // a guard is raised in a hurry
constexpr f32 kParryFade = 0.03f; // a shock and a release have no ease
constexpr f32 kLooseFade = 0.05f;
// The blade's smear: how finely the strike is recorded (keys a second), how
// long it is, how far it outlives the strike (seconds).
constexpr f32 kTrailRate = 240.0f;
constexpr f32 kTrailSeconds = 0.085f;
constexpr f32 kTrailTail = 0.10f;
constexpr f32 kEyeRate = 60.0f;
// A blow held back this long shows as the heavy one, seconds: a press a
// little slow to let go stays the light one it is. [cpp-tuning]
constexpr f32 kShowsCharge = 0.15f;
// The end of the heavy's wind-up, clip seconds, is drawn out over the charge:
// a blade held back is never quite still.
constexpr f32 kChargeDraw = 0.29f;
// The set of a weapon that names none, and of a bow that does.
constexpr const char* kDefaultSets[2] = { "FirstPersonOneHanded",
                                          "FirstPersonBow" };
// Faster over the ground than this, an attack from rest is the thrust, m/s.
constexpr f32 kRunsThrough = 6.4f;
// A bow in the left fist: its limbs along the thumb, the target along the
// fingers (game/WeaponMeshes: +y the upper limb, +z the target).
const Mat4 kBowGrip { Vec4 { -1.0f, 0.0f, 0.0f, 0.0f },
                      Vec4 { 0.0f, 0.0f, 1.0f, 0.0f },
                      Vec4 { 0.0f, 1.0f, 0.0f, 0.0f },
                      Vec4 { 0.0f, 0.0f, 0.0f, 1.0f } };
// The arrow lies on the shelf, against the left side of the bow, m.
constexpr f32 kArrowAside = 0.019f;
constexpr f32 kStringRate = 16.0f; // 1/s: the hand takes hold of the string
// Held drawn, the arms tremble: more by the second, up to this, m.
constexpr f32 kMostTremble = 0.0035f;
// The joint by which a rig says where its first-person clips are seen from.
constexpr const char* kAuthoredEye = "fp_eye";
// The graph the base layer plays: the characters'.
constexpr const char* kBaseGraph = "CharacterGraph";
// Beyond this off straight ahead one walks backwards, radians; back under
// the second, forwards again.
constexpr f32 kTurnsBack = 1.85f;
constexpr f32 kTurnsAhead = 1.4f;
constexpr f32 kLegTurnRate = 10.0f; // 1/s
constexpr f32 kSwingWhole = 1.5f;   // m/s: slower, the arms swing less
constexpr f32 kSwayInBlow = 0.2f;   // what is left of the sway in a blow
// The weapon on its spring behind the view: stiffness as a rate, and how
// much of a bounce is left in it (1 = none).
constexpr f32 kLagRate = 13.0f; // 1/s
constexpr f32 kLagDamping = 0.65f;
constexpr f32 kMostLag = 0.13f;     // radians
constexpr f32 kBladeLag = 0.8f;     // the blade turns this much more
constexpr const char* kHands[2] = { "hand_r", "hand_l" };

} // namespace

bool PlayerBody::fitClip(const PlayerBodyContext& ctx, const core::Guid& asset,
                         const str& animation, f32 start, f32 end,
                         const Set* set, Clip& out) {
    out = {};
    const RigData* rig = ctx.rig(asset);
    if (!rig) {
        return false;
    }
    const auto named = std::find_if(
        rig->clips.begin(), rig->clips.end(),
        [&](const anim::GltfClip& clip) { return clip.name == animation; });
    if (named == rig->clips.end()) {
        return false;
    }
    const anim::AnimClip* fitted = ctx.characters.retargeted(
        ctx.forms, *assets_, asset, named->name, rig->skeleton, named->clip);
    if (!fitted) {
        return false;
    }
    const bool sliced = start > 0.0f || end >= 0.0f;
    out.clip = sliced ? anim::sliceClip(*fitted, start, end) : *fitted;
    if (!set) {
        return true;
    }

    // Where the clip's own hands and elbows go before its own eye.
    const anim::Skeleton& source = rig->skeleton;
    anim::Pose rest;
    vector<Mat4> restModel;
    anim::bindPose(source, rest);
    anim::modelMatrices(source, rest, restModel);
    const auto restAt = [&](i32 joint) {
        return Vec3 { restModel[static_cast<size_t>(joint)][3] };
    };
    const i32 ownEye = source.findJoint(kAuthoredEye);
    out.asAuthored = ownEye >= 0;
    const i32 eyeJoint =
        out.asAuthored ? ownEye : source.findJoint(set->eyeJoint);
    if (eyeJoint < 0) {
        LOG_WARN("player body: no joint '{}' in the rig of '{}', its hands "
                 "stay where the body carries them", set->eyeJoint, animation);
        return true;
    }
    if (out.asAuthored) {
        const anim::AnimClip seen =
            sliced ? anim::sliceClip(named->clip, start, end) : named->clip;
        const anim::JointTrack& track =
            seen.tracks[static_cast<size_t>(ownEye)];
        if (!track.rotations.empty()) {
            const Quat still =
                source.joints[static_cast<size_t>(ownEye)].bindRotation;
            const Quat rootTurn = glm::normalize(glm::quat_cast(
                Mat3 { restModel[static_cast<size_t>(ownEye)] }));
            const u32 keys =
                1 + static_cast<u32>(std::ceil(seen.duration * kEyeRate));
            anim::Pose sampled;
            for (u32 k = 0; k < keys; ++k) {
                anim::bindPose(source, sampled);
                anim::samplePose(seen,
                                 std::min(static_cast<f32>(k) / kEyeRate,
                                          seen.duration), sampled);
                const Quat turned = glm::normalize(
                    rootTurn * glm::inverse(still) *
                    sampled[static_cast<size_t>(ownEye)].rotation *
                    glm::inverse(rootTurn));
                // Small turns: the quaternion's own axes, doubled.
                const f32 sign = turned.w < 0.0f ? -2.0f : 2.0f;
                out.eye.push_back(
                    Vec3 { turned.x, turned.y, turned.z } * sign);
            }
        }
    }
    const Vec3 eye =
        restAt(eyeJoint) + (out.asAuthored ? Vec3 { 0.0f } : set->eyeOffset);
    const anim::RetargetMap map =
        world::resolveRetargetMap(ctx.forms, source, assets_->reference);
    const auto sourceOf = [&](i32 joint) {
        const str& name = skeleton_.joints[static_cast<size_t>(joint)].name;
        for (const auto& [from, to] : map.bones) {
            if (to == name) {
                return source.findJoint(from);
            }
        }
        return -1;
    };
    const anim::AnimClip own =
        sliced ? anim::sliceClip(named->clip, start, end) : named->clip;
    for (size_t side = 0; side < 2; ++side) {
        const i32 hand = hands_[side];
        const i32 elbow =
            hand >= 0 ? skeleton_.joints[static_cast<size_t>(hand)].parent : -1;
        const i32 shoulder =
            elbow >= 0 ? skeleton_.joints[static_cast<size_t>(elbow)].parent
                       : -1;
        if (shoulder < 0) {
            continue;
        }
        const i32 from[3] = { sourceOf(shoulder), sourceOf(elbow),
                              sourceOf(hand) };
        if (from[0] < 0 || from[1] < 0 || from[2] < 0) {
            continue;
        }
        const f32 sourceArm = glm::length(restAt(from[1]) - restAt(from[0])) +
                              glm::length(restAt(from[2]) - restAt(from[1]));
        const f32 ownArm =
            glm::length(skeleton_.joints[static_cast<size_t>(elbow)]
                            .bindPosition) +
            glm::length(skeleton_.joints[static_cast<size_t>(hand)]
                            .bindPosition);
        if (sourceArm < 1.0e-3f) {
            continue;
        }
        const f32 scale = ownArm / sourceArm;
        out.hand[side] = anim::jointPath(source, own, from[2], eye, scale);
        out.elbow[side] = anim::jointPath(source, own, from[1], eye, scale);
    }
    return true;
}

bool PlayerBody::fetchClip(const PlayerBodyContext& ctx, const core::Guid& id,
                           const Set* set, Clip& out) {
    out = {};
    if (!id.isValid()) {
        return false;
    }
    const auto* form = ctx.forms.find<data::AnimClipForm>(id);
    if (!form || !fitClip(ctx, form->asset, form->animationName, form->start,
                          form->end, set, out)) {
        LOG_WARN("player body: the clip '{}' cannot be played",
                 form ? form->editorId : id.toString());
        return false;
    }
    // The authored moments; of the strike, else, the one its blade shows.
    f32 open = -1.0f;
    f32 close = -1.0f;
    data::childrenOf<data::AnimEventForm>(
        ctx.forms, id, [&](const data::AnimEventForm& event) {
            if (event.name == "HitOpen") {
                open = event.time;
            } else if (event.name == "HitClose") {
                close = event.time;
            } else if (event.name == "Hold") {
                out.holdFrom = event.time;
            } else if (event.name == "Take") {
                out.take = event.time;
            } else if (event.name == "Stow") {
                out.stow = event.time;
            } else if (event.name == "ArrowOut" || event.name == "Unnock") {
                out.arrow.emplace_back(event.time, ArrowPlace::Hand);
            } else if (event.name == "Nock") {
                out.arrow.emplace_back(event.time, ArrowPlace::String);
            } else if (event.name == "ArrowAway") {
                out.arrow.emplace_back(event.time, ArrowPlace::None);
            }
        });
    std::stable_sort(out.arrow.begin(), out.arrow.end(),
                     [](const auto& a, const auto& b) {
                         return a.first < b.first;
                     });
    if (open >= 0.0f && close > open) {
        out.strikeStart = std::min(open, out.clip.duration);
        out.strikeEnd = std::min(close, out.clip.duration);
    } else if (set) {
        findStrike(out);
    }
    return true;
}

void PlayerBody::wield(const PlayerBodyContext& ctx,
                       const data::WeaponForm* weapon) {
    const Set* before = set_;
    set_ = nullptr;
    if (!ready() || !weapon) {
        frozen_ = nullptr;
        return;
    }
    const auto* form = ctx.forms.find<data::FirstPersonAnimForm>(
        weapon->firstPersonAnims);
    if (!form) {
        const size_t kind = weapon->projectileSpeed > 0.0f ? 1 : 0;
        core::Guid& common = defaultSets_[kind];
        if (!common.isValid()) {
            const auto* found = data::findByEditorId<data::FirstPersonAnimForm>(
                ctx.forms, kDefaultSets[kind]);
            if (!found) {
                return;
            }
            common = found->id;
        }
        form = ctx.forms.find<data::FirstPersonAnimForm>(common);
        if (!form) {
            return;
        }
    }
    const auto [it, added] = sets_.try_emplace(form->id);
    Set& set = it->second;
    if (added) {
        set.eyeJoint = form->eyeJoint;
        set.eyeOffset = form->eyeOffset;
        set.viewRaise = glm::radians(form->viewRaise);
        set.viewOffset = form->viewOffset;
        set.strikeView = std::clamp(form->strikeView, 0.0f, 1.0f);
        set.shoulderOffset = form->shoulderOffset;
        set.leftHandGrip = form->leftHandGrip;
        set.sway = { form->weaponSway, form->freeHandSway };
        set.lookLag = form->lookLag;
        const Vec3 turn = glm::radians(form->gripTurn);
        set.grip =
            glm::translate(Mat4 { 1.0f }, form->gripOffset) *
            glm::mat4_cast(glm::angleAxis(turn.z, Vec3 { 0.0f, 0.0f, 1.0f }) *
                           glm::angleAxis(turn.y, Vec3 { 0.0f, 1.0f, 0.0f }) *
                           glm::angleAxis(turn.x, Vec3 { 1.0f, 0.0f, 0.0f }));
        fetchClip(ctx, form->idle, &set, set.idle);
        set.offHand = form->offHand;
        fetchClip(ctx, form->block, &set, set.block);
        fetchClip(ctx, form->parry, &set, set.parry);
        fetchClip(ctx, form->unsheathe, &set, set.unsheathe);
        fetchClip(ctx, form->sheathe, &set, set.sheathe);
        fetchClip(ctx, form->pull, &set, set.pull);
        fetchClip(ctx, form->loose, &set, set.loose);
        if (fetchClip(ctx, form->thrust, &set, set.thrust)) {
            traceBlade(set, set.thrust);
        }
        if (fetchClip(ctx, form->heavy, &set, set.heavy)) {
            traceBlade(set, set.heavy);
        }
        vector<const data::FirstPersonAttackForm*> attacks =
            data::collectChildren<data::FirstPersonAttackForm>(ctx.forms,
                                                               form->id);
        std::stable_sort(attacks.begin(), attacks.end(),
                         [](const auto* a, const auto* b) {
                             return a->order < b->order;
                         });
        for (const data::FirstPersonAttackForm* attack : attacks) {
            Attack loaded;
            const Clip& clip = loaded.clip;
            if (fetchClip(ctx, attack->clip, &set, loaded.clip)) {
                fetchClip(ctx, attack->chainClip, &set, loaded.chained);
                traceBlade(set, loaded.clip);
                traceBlade(set, loaded.chained);
                LOG_INFO("player body: '{}' attack {} — {:.2f} s, strike "
                         "from {:.2f} to {:.2f} s", form->editorId,
                         set.attacks.size(), clip.clip.duration,
                         clip.strikeStart, clip.strikeEnd);
                set.attacks.push_back(std::move(loaded));
            }
        }
    }
    if ((set.attacks.empty() && set.pull.clip.duration <= 0.0f) ||
        set.idle.clip.duration <= 0.0f) {
        return; // nothing to fight with: the simulated blade serves
    }
    set_ = &set;
    if (set_ != before) {
        frozen_ = nullptr;
    }
}

void PlayerBody::pose(const Clip& clip, f32 time, anim::Pose& out) {
    anim::bindPose(skeleton_, out);
    if (clip.clip.duration > 0.0f) {
        anim::samplePose(clip.clip, std::clamp(time, 0.0f, clip.clip.duration),
                         out);
        anim::rescaleHips(out, assets_->hips, assets_->reference, skeleton_);
    }
    hangFromEye(out);
}

// The capsule owns movement, and the eye is where the head is: the body
// goes under it, whether the clip lunges, leans into a run or crouches.
void PlayerBody::hangFromEye(anim::Pose& out) {
    if (assets_->hips < 0) {
        return;
    }
    const size_t hips = static_cast<size_t>(assets_->hips);
    out[hips].position.x = skeleton_.joints[hips].bindPosition.x;
    out[hips].position.z = skeleton_.joints[hips].bindPosition.z;
    if (head_ < 0) {
        return;
    }
    anim::modelMatrices(skeleton_, out, jointModel_);
    const Vec3 off =
        headRest_ - Vec3 { jointModel_[static_cast<size_t>(head_)][3] };
    const i32 parent = skeleton_.joints[hips].parent;
    const Mat3 above =
        parent >= 0 ? Mat3 { jointModel_[static_cast<size_t>(parent)] }
                    : Mat3 { 1.0f };
    out[hips].position +=
        glm::inverse(above) * Vec3 { off.x, 0.0f, off.z };
}

namespace {

// How far down the weapon follows the look, radians: looking at his feet he
// holds it out before him, not into his own belly.
f32 followedPitch(f32 pitch) {
    constexpr f32 kWhole = 0.7f;
    constexpr f32 kRest = 0.26f;
    const f32 past = -pitch - kWhole;
    return past > 0.0f ? -(kWhole + kRest * std::tanh(past / kRest)) : pitch;
}

} // namespace

void PlayerBody::reach(const Set& set, const Clip& clip, f32 time, f32 view,
                       const array<Vec3, 2>& sway, const Vec2& lag,
                       const Look& look, const anim::Pose& over,
                       anim::Pose& out) {
    if (clip.asAuthored) {
        view = 0.0f;
    }
    const Vec3 eye { 0.0f, bodyEyeHeight_ + look.shift.y,
                     kBodyBack + look.shift.x };
    // The character faces +z: raising is a turn about -x.
    const Quat raise =
        glm::angleAxis(-set.viewRaise * view, Vec3 { 1.0f, 0.0f, 0.0f });
    const auto rotationOf = [&](i32 joint) {
        return glm::normalize(glm::quat_cast(
            Mat3 { jointModel_[static_cast<size_t>(joint)] }));
    };
    const auto positionOf = [&](i32 joint) {
        return Vec3 { jointModel_[static_cast<size_t>(joint)][3] };
    };
    const Quat tilt = glm::angleAxis(-look.pitch, Vec3 { 1.0f, 0.0f, 0.0f });
    // The hands' turns are the clip's own, whatever body the arms are on.
    anim::modelMatrices(skeleton_, over, jointModel_);
    const Quat still { 1.0f, 0.0f, 0.0f, 0.0f };
    const auto behind = [&](f32 share) {
        return glm::angleAxis(lag.x * share, Vec3 { 0.0f, 1.0f, 0.0f }) *
               glm::angleAxis(lag.y * share, Vec3 { 1.0f, 0.0f, 0.0f });
    };
    const Quat late = behind(1.0f);
    const size_t main = set.weaponHand();
    Quat turned[2] = { still, still };
    for (size_t side = 0; side < 2; ++side) {
        if (hands_[side] < 0) {
            continue;
        }
        // Swung forward, a fist dips its blade; swung in, it leans it.
        turned[side] =
            side == main
                ? behind(1.0f + kBladeLag) *
                      glm::angleAxis(sway[side].z * 0.6f,
                                     Vec3 { 1.0f, 0.0f, 0.0f }) *
                      glm::angleAxis(-sway[side].x * 0.8f,
                                     Vec3 { 0.0f, 0.0f, 1.0f }) *
                      raise * rotationOf(hands_[side])
                : late * rotationOf(hands_[side]);
    }
    anim::layerPose(over, weaponLayer_, out);
    // Brought forward, the shoulders show more of the arms; looked at, they
    // are where shoulders are.
    const Vec3 forward =
        set.shoulderOffset * (1.0f - glm::smoothstep(0.3f, 0.8f, -look.pitch));
    for (size_t side = 0; side < 2; ++side) {
        if (hands_[side] < 0 || clip.hand[side].keys.empty()) {
            continue;
        }
        const Vec3 at = clip.hand[side].at(time);
        // What is held before the eye goes where it looks. A free hand that
        // hangs stays by the body.
        const f32 follows =
            side == main ? 1.0f
                      : glm::smoothstep(0.2f, 0.7f,
                                        at.z / std::max(glm::length(at),
                                                        1.0e-3f));
        const Quat turn = glm::slerp(still, tilt, follows);
        // Only the weapon is brought into view.
        const auto seen = [&](const Vec3& place, f32 swayed) {
            return eye + turn * (late * (side == main ? raise * place +
                                                         set.viewOffset * view
                                                   : place) +
                                 sway[side] * swayed);
        };
        const Vec3 target = seen(at, 1.0f);
        // The elbow leans where the clip has it, a little lower: two arms
        // stretched before the eye would otherwise stick out sideways.
        const Vec3 pole = seen(clip.elbow[side].at(time), 0.5f) -
                          Vec3 { 0.0f, 0.15f, 0.0f };
        const i32 elbow =
            skeleton_.joints[static_cast<size_t>(hands_[side])].parent;
        const i32 shoulder =
            skeleton_.joints[static_cast<size_t>(elbow)].parent;
        const i32 collar =
            skeleton_.joints[static_cast<size_t>(shoulder)].parent;
        anim::modelMatrices(skeleton_, out, jointModel_);
        out[static_cast<size_t>(shoulder)].position +=
            glm::inverse(rotationOf(collar)) * forward;
        anim::loosenLimb(skeleton_, out, hands_[side], target, jointModel_);
        anim::reachWithLimb(skeleton_, out, hands_[side], target,
                            glm::normalize(turn * turned[side]), pole,
                            jointModel_);
    }
    if (set.leftHandGrip <= 0.0f || hands_[0] < 0 || hands_[1] < 0 ||
        knuckles_[0] < 0 || knuckles_[1] < 0) {
        return;
    }
    // The left fist under the right one, both around the grip: what is laid
    // on it is the palm, a fist's depth ahead of the wrist.
    anim::modelMatrices(skeleton_, out, jointModel_);
    const Mat4 socket = socketOf(set, jointModel_);
    const Vec3 down = -glm::normalize(Vec3 { socket[1] });
    const auto palm = [&](size_t side) {
        return (positionOf(knuckles_[side]) - positionOf(hands_[side])) * 0.9f;
    };
    const Vec3 wrist = positionOf(hands_[0]) + palm(0) +
                       down * set.leftHandGrip - palm(1);
    const i32 elbow = skeleton_.joints[static_cast<size_t>(hands_[1])].parent;
    const Vec3 bend = positionOf(elbow);
    const Quat fist = rotationOf(hands_[1]);
    anim::loosenLimb(skeleton_, out, hands_[1], wrist, jointModel_);
    anim::reachWithLimb(skeleton_, out, hands_[1], wrist,
                        fist, bend, jointModel_);
}

Mat4 PlayerBody::socketOf(const Set& set, const vector<Mat4>& model) const {
    const Mat4& hand = model[static_cast<size_t>(hands_[set.weaponHand()])];
    return set.offHand ? hand * offHandFrame_ * kBowGrip * set.grip
                       : hand * handFrame_ * kSwordGrip * set.grip;
}

void PlayerBody::holdString(const Set& set, bool drawing, anim::Pose& out) {
    if (hands_[0] < 0 || hands_[1] < 0) {
        return;
    }
    anim::modelMatrices(skeleton_, out, jointModel_);
    const Mat4 bow = socketOf(set, jointModel_);
    const Mat4& hand = jointModel_[static_cast<size_t>(hands_[0])];
    const Vec3 fist { (hand * handFrame_)[3] };
    if (drawing) {
        // The clip's own hand says how far it has come.
        const f32 back = -(glm::inverse(bow) * Vec4 { fist, 1.0f }).z;
        stringPull_ = std::clamp((back - kBowBrace) / (kBowDraw - kBowBrace),
                                 0.0f, 1.0f);
    }
    if (stringHold_ <= 0.001f) {
        return;
    }
    const Vec3 nock { bow * Vec4 { 0.0f, kArrowRest,
                                   -glm::mix(kBowBrace, kBowDraw, stringPull_),
                                   1.0f } };
    const Vec3 wrist = Vec3 { hand[3] } + (nock - fist) * stringHold_;
    const i32 elbow = skeleton_.joints[static_cast<size_t>(hands_[0])].parent;
    const Vec3 bend { jointModel_[static_cast<size_t>(elbow)][3] };
    const Quat turn = glm::normalize(glm::quat_cast(Mat3 { hand }));
    anim::loosenLimb(skeleton_, out, hands_[0], wrist, jointModel_);
    anim::reachWithLimb(skeleton_, out, hands_[0], wrist, turn, bend,
                        jointModel_);
}

std::pair<PlayerBody::ArrowPlace, f32> PlayerBody::arrowAt(const Clip& clip,
                                                           f32 time) const {
    if (clip.arrow.empty()) {
        return { ArrowPlace::String, 1.0f };
    }
    // Before the first event: on the string if it is taken off it there.
    const bool fetched = clip.arrow.back().second == ArrowPlace::String;
    ArrowPlace place = fetched ? ArrowPlace::None : ArrowPlace::String;
    f32 since = 0.0f;
    f32 until = clip.clip.duration;
    for (const auto& [at, next] : clip.arrow) {
        if (time < at) {
            until = at;
            break;
        }
        place = next;
        since = at;
    }
    const f32 share =
        std::clamp((time - since) / std::max(until - since, 1.0e-3f), 0.0f,
                   1.0f);
    return { place, fetched ? share : 1.0f - share };
}

// Where the blade moves fastest: the strike. The swing's active window is
// laid over it, the wind-up before, the recovery after.
void PlayerBody::findStrike(Clip& clip) {
    const f32 duration = clip.clip.duration;
    clip.strikeStart = duration * 0.35f;
    clip.strikeEnd = duration * 0.6f;
    if (duration <= 0.0f || hands_[0] < 0) {
        return;
    }
    constexpr int kSamples = 48;
    vector<Vec3> tip(kSamples + 1);
    anim::Pose sampled;
    vector<Mat4> model;
    for (int i = 0; i <= kSamples; ++i) {
        pose(clip, duration * static_cast<f32>(i) / kSamples, sampled);
        anim::modelMatrices(skeleton_, sampled, model);
        const Mat4 socket = model[static_cast<size_t>(hands_[0])] *
                            handFrame_ * kSwordGrip;
        tip[static_cast<size_t>(i)] =
            Vec3 { socket[3] } + glm::normalize(Vec3 { socket[1] }) * 0.9f;
    }
    f32 fastest = 0.0f;
    vector<f32> speed(kSamples, 0.0f);
    for (int i = 0; i < kSamples; ++i) {
        speed[static_cast<size_t>(i)] = glm::length(
            tip[static_cast<size_t>(i + 1)] - tip[static_cast<size_t>(i)]);
        fastest = std::max(fastest, speed[static_cast<size_t>(i)]);
    }
    if (fastest <= 1.0e-5f) {
        return;
    }
    // The run of samples above half the top speed that holds the fastest.
    int peak = 0;
    for (int i = 0; i < kSamples; ++i) {
        if (speed[static_cast<size_t>(i)] == fastest) {
            peak = i;
        }
    }
    int first = peak;
    int last = peak;
    while (first > 0 && speed[static_cast<size_t>(first - 1)] > fastest * 0.5f) {
        --first;
    }
    while (last + 1 < kSamples &&
           speed[static_cast<size_t>(last + 1)] > fastest * 0.5f) {
        ++last;
    }
    clip.strikeStart = duration * static_cast<f32>(first) / kSamples;
    clip.strikeEnd = duration * static_cast<f32>(last + 1) / kSamples;
}

void PlayerBody::traceBlade(const Set& set, Clip& clip) {
    clip.blade.clear();
    if (clip.clip.duration <= 0.0f || hands_[0] < 0) {
        return;
    }
    const u32 keys = 1 + static_cast<u32>(std::ceil(
                             (clip.strikeEnd - clip.strikeStart + kTrailTail) *
                             kTrailRate));
    anim::Pose sampled;
    for (u32 k = 0; k < keys; ++k) {
        const f32 time = clip.strikeStart + static_cast<f32>(k) / kTrailRate;
        pose(clip, time, sampled);
        reach(set, clip, std::min(time, clip.clip.duration), set.strikeView,
              {}, {}, {}, anim::Pose { sampled }, sampled);
        anim::modelMatrices(skeleton_, sampled, jointModel_);
        const Mat4 socket = socketOf(set, jointModel_);
        // The tip's share of the blade is all that blurs.
        const Vec3 grip { socket[3] };
        const Vec3 along = glm::normalize(Vec3 { socket[1] });
        clip.blade.push_back({ grip + along * 0.35f, grip + along });
    }
}

namespace {

// Without its head the body is open at the neck, and seen from above it would
// be a hollow shell: a low dome of skin closes it.
void closeNeck(vector<render::SkinnedVertex>& vertices, vector<u32>& indices) {
    // Corners at one place are one corner: the mesh is split along its UV
    // seams, and those are no holes.
    std::map<std::tuple<f32, f32, f32>, u32> places;
    const auto placeOf = [&](u32 index) {
        const Vec3& at = vertices[index].position;
        return places.emplace(std::tuple { at.x, at.y, at.z }, index)
            .first->second;
    };
    std::map<std::pair<u32, u32>, std::pair<u32, u32>> open;
    for (size_t i = 0; i + 2 < indices.size(); i += 3) {
        for (size_t k = 0; k < 3; ++k) {
            const u32 a = indices[i + k];
            const u32 b = indices[i + (k + 1) % 3];
            const u32 at = placeOf(a);
            const u32 to = placeOf(b);
            if (!open.erase({ to, at })) {
                open.emplace(std::pair { at, to }, std::pair { a, b });
            }
        }
    }
    // The neck is the highest hole.
    f32 top = -1.0e9f;
    for (const auto& [place, edge] : open) {
        top = std::max(top, vertices[edge.first].position.y);
    }
    constexpr f32 kNeckBand = 0.1f; // the cut is not level, m
    Vec3 middle { 0.0f };
    u32 count = 0;
    for (auto it = open.begin(); it != open.end();) {
        if (vertices[it->second.first].position.y < top - kNeckBand) {
            it = open.erase(it);
            continue;
        }
        middle += vertices[it->second.first].position;
        ++count;
        ++it;
    }
    if (count < 3) {
        return;
    }
    middle /= static_cast<f32>(count);
    render::SkinnedVertex crown = vertices[open.begin()->second.first];
    crown.position = middle + Vec3 { 0.0f, 0.02f, 0.0f };
    crown.normal = Vec3 { 0.0f, 1.0f, 0.0f };
    const u32 centre = static_cast<u32>(vertices.size());
    vertices.push_back(crown);
    for (const auto& [place, edge] : open) {
        indices.insert(indices.end(), { edge.second, edge.first, centre });
    }
}

} // namespace

bool PlayerBody::ensure(const PlayerBodyContext& ctx) {
    if (!dirty_) {
        return ready();
    }
    dirty_ = false;
    destroy(ctx.device);

    // The player's own look, else the appearance the data sets aside for
    // it, else the first that names a character base.
    world::CharacterDraft draft;
    if (ctx.look) {
        draft = *ctx.look;
    } else {
        const gameplay::AppearanceForm* seed = nullptr;
        data::forEach<gameplay::AppearanceForm>(
            ctx.forms, [&](const gameplay::AppearanceForm& appearance) {
                if (appearance.character.isValid() &&
                    (!seed || appearance.editorId == "PlayerAppearance")) {
                    seed = &appearance;
                }
            });
        if (!seed) {
            return false;
        }
        draft = world::draftOf(ctx.forms, *seed);
    }
    auto look = world::lookOf(ctx.forms, draft);
    if (!look) {
        return false;
    }
    // Seen from inside: no eyes, no hair, no brows — the skin alone.
    look->parts.clear();
    assets_ = ctx.characters.load(ctx.assetDb, ctx.forms, *look);
    if (!assets_) {
        if (!failed_) {
            LOG_WARN("player body: no character base on this machine, the "
                     "sword is drawn alone");
            failed_ = true;
        }
        return false;
    }
    character::BakedCharacter baked =
        ctx.characters.bake(ctx.assetDb, *assets_, *look);
    // Every player looks from the same height, whatever size he made himself:
    // from in there his body is that tall too, or his neck would hang far
    // below his eyes, or his feet above the ground. Its build is his own.
    f32 top = 0.0f;
    for (const render::SkinnedVertex& vertex : baked.mesh.vertices) {
        top = std::max(top, vertex.position.y);
    }
    constexpr f32 kEyeShare = 0.935f; // of the whole height
    const f32 size = ctx.eyeHeight / std::max(top * kEyeShare, 0.5f);
    bodyEyeHeight_ = ctx.eyeHeight;
    for (render::SkinnedVertex& vertex : baked.mesh.vertices) {
        vertex.position *= size;
    }
    for (anim::Joint& joint : baked.skeleton.joints) {
        joint.bindPosition *= size;
        joint.inverseBind[3] = Vec4 { Vec3 { joint.inverseBind[3] } * size,
                                      1.0f };
    }
    skeleton_ = std::move(baked.skeleton);
    handFrame_ = assets_->weaponHandFrame;
    handFrame_[3] = Vec4 { Vec3 { handFrame_[3] } * size, 1.0f };
    offHandFrame_ = assets_->offHandFrame;
    offHandFrame_[3] = Vec4 { Vec3 { offHandFrame_[3] } * size, 1.0f };
    for (size_t side = 0; side < 2; ++side) {
        hands_[side] = skeleton_.findJoint(kHands[side]);
        knuckles_[side] =
            skeleton_.findJoint(side == 0 ? "middle_01_r" : "middle_01_l");
    }
    chest_ = skeleton_.findJoint("spine_03");
    head_ = skeleton_.findJoint("head");
    if (head_ >= 0) {
        anim::Pose rest;
        anim::bindPose(skeleton_, rest);
        anim::modelMatrices(skeleton_, rest, jointModel_);
        headRest_ = Vec3 { jointModel_[static_cast<size_t>(head_)][3] };
    }
    // Parents come first: a joint is of the arm when its parent is.
    weaponLayer_.assign(skeleton_.joints.size(), 0.0f);
    for (size_t i = 0; i < skeleton_.joints.size(); ++i) {
        const i32 parent = skeleton_.joints[i].parent;
        if (skeleton_.joints[i].name.starts_with("upperarm") ||
            (parent >= 0 && weaponLayer_[static_cast<size_t>(parent)] > 0.0f)) {
            weaponLayer_[i] = 1.0f;
        }
    }

    // All of it but the head, which the camera stands in: a triangle goes
    // when one of its corners rides the neck or what it carries above all.
    vector<u8> gone(skeleton_.joints.size(), 0);
    for (size_t j = 0; j < skeleton_.joints.size(); ++j) {
        const i32 parent = skeleton_.joints[j].parent;
        gone[j] = skeleton_.joints[j].name.starts_with("neck") ||
                  static_cast<i32>(j) == head_ ||
                  (parent >= 0 && gone[static_cast<size_t>(parent)]);
    }
    const auto ofHead = [&](u32 index) {
        const render::SkinnedVertex& vertex = baked.mesh.vertices[index];
        f32 weight = 0.0f;
        for (int i = 0; i < 4; ++i) {
            const size_t joint = static_cast<size_t>(vertex.joints[i] + 0.5f);
            if (joint < gone.size() && gone[joint]) {
                weight += vertex.weights[i];
            }
        }
        return weight > 0.5f;
    };
    vector<u32> indices;
    vector<render::SkinnedVertex> vertices;
    vector<u32> movedTo(baked.mesh.vertices.size(), ~0u);
    for (const character::Section& section : baked.sections) {
        if (section.name != "skin") {
            continue;
        }
        for (u32 i = section.firstIndex;
             i + 2 < section.firstIndex + section.indexCount; i += 3) {
            const u32* corners = &baked.mesh.indices[i];
            if (ofHead(corners[0]) || ofHead(corners[1]) ||
                ofHead(corners[2])) {
                continue;
            }
            for (int k = 0; k < 3; ++k) {
                u32& moved = movedTo[corners[k]];
                if (moved == ~0u) {
                    moved = static_cast<u32>(vertices.size());
                    vertices.push_back(baked.mesh.vertices[corners[k]]);
                }
                indices.push_back(moved);
            }
        }
    }
    closeNeck(vertices, indices);
    if (indices.empty()) {
        assets_ = nullptr;
        return false;
    }
    vertices_ = ctx.device.createBuffer(
        { .usage = rhi::BufferUsage::Vertex,
          .size = vertices.size() * sizeof(render::SkinnedVertex) },
        vertices.data());
    indices_ = ctx.device.createBuffer(
        { .usage = rhi::BufferUsage::Index,
          .size = indices.size() * sizeof(u32) },
        indices.data());
    indexCount_ = static_cast<u32>(indices.size());
    skin_ = {};
    skin_.indexCount = indexCount_;
    skin_.tint = look->skinTint;
    skin_.albedoTexture = look->skinTexture;
    skin_.material = 1;

    const auto* unarmed =
        data::findByEditorId<data::AnimClipForm>(ctx.forms, "CharIdle");
    fetchClip(ctx, unarmed ? unarmed->id : core::Guid {}, nullptr, idle_);
    buildLocomotion(ctx);
    LOG_INFO("player body built — {} vertices, {} triangles", vertices.size(),
             indices.size() / 3);
    return true;
}

void PlayerBody::buildLocomotion(const PlayerBodyContext& ctx) {
    const auto* form =
        data::findByEditorId<data::AnimGraphForm>(ctx.forms, kBaseGraph);
    if (!form) {
        return;
    }
    auto graph = world::buildAnimGraph(
        ctx.forms, form->id,
        [&](const core::Guid& asset,
            const str& name) -> std::optional<anim::AnimClip> {
            const RigData* rig = ctx.rig(asset);
            if (!rig) {
                return std::nullopt;
            }
            for (const anim::GltfClip& clip : rig->clips) {
                if (name.empty() || clip.name == name) {
                    const anim::AnimClip* fitted = ctx.characters.retargeted(
                        ctx.forms, *assets_, asset, clip.name, rig->skeleton,
                        clip.clip);
                    return fitted ? std::optional { *fitted } : std::nullopt;
                }
            }
            return std::nullopt;
        },
        &assets_->reference);
    if (!graph) {
        return;
    }
    baseGraph_ = std::make_unique<anim::GraphDesc>(std::move(*graph));
    base_ = std::make_unique<anim::GraphInstance>(*baseGraph_);
    base_->setEventSink([this](std::string_view name) {
        steps_ += name == world::kFootstepEvent ? 1u : 0u;
    });

    waist_ = skeleton_.findJoint("spine_01");
    feet_.bind(skeleton_);
    if (chest_ < 0) {
        return;
    }
    constexpr u32 kSamples = 24;
    anim::Pose sampled;
    for (const anim::AnimClip& clip : baseGraph_->clips) {
        array<Vec3, 2> mean { Vec3 { 0.0f }, Vec3 { 0.0f } };
        for (u32 k = 0; k < kSamples; ++k) {
            anim::bindPose(skeleton_, sampled);
            anim::samplePose(clip, clip.duration * static_cast<f32>(k) /
                                       static_cast<f32>(kSamples), sampled);
            anim::rescaleHips(sampled, assets_->hips, assets_->reference,
                              skeleton_);
            hangFromEye(sampled);
            for (size_t side = 0; side < 2; ++side) {
                mean[side] += handPlace(sampled, side) /
                              static_cast<f32>(kSamples);
            }
        }
        handMean_.push_back(mean);
    }
}

// Where a hand is for the eye's purposes: ahead of and beside the chest,
// which the eye goes with, but at its true height — the body's rise and fall
// is felt in what it carries.
Vec3 PlayerBody::handPlace(const anim::Pose& posed, size_t side) {
    if (hands_[side] < 0 || chest_ < 0) {
        return Vec3 { 0.0f };
    }
    anim::modelMatrices(skeleton_, posed, jointModel_);
    const Vec3 hand { jointModel_[static_cast<size_t>(hands_[side])][3] };
    const Vec3 chest { jointModel_[static_cast<size_t>(chest_)][3] };
    return { hand.x - chest.x, hand.y, hand.z - chest.z };
}

void PlayerBody::locomotion(const Frame& frame, f32 dt, anim::Pose& out) {
    swing_ = { Vec3 { 0.0f }, Vec3 { 0.0f } };
    if (!base_) {
        const f32 duration = std::max(idle_.clip.duration, 1.0e-3f);
        baseTime_ = std::fmod(baseTime_ + dt, duration);
        pose(idle_, baseTime_, out);
        return;
    }
    const Vec3 ahead { std::sin(frame.yaw), 0.0f, -std::cos(frame.yaw) };
    const Vec3 left { -std::cos(frame.yaw), 0.0f, -std::sin(frame.yaw) };
    const f32 speed = glm::length(Vec2 { frame.velocity.x, frame.velocity.z });
    // The legs go where he goes. Past the side they walk backwards rather
    // than turn round under him.
    f32 heading = 0.0f;
    if (speed > 0.1f) {
        heading = std::atan2(glm::dot(frame.velocity, left),
                             glm::dot(frame.velocity, ahead));
        backwards_ =
            std::abs(heading) > (backwards_ ? kTurnsAhead : kTurnsBack);
        if (backwards_) {
            heading += heading > 0.0f ? -core::kPi : core::kPi;
        }
    }
    legTurn_ += (heading - legTurn_) * (1.0f - std::exp(-kLegTurnRate * dt));

    airSeconds_ = frame.grounded ? 0.0f : airSeconds_ + dt;
    base_->setParam("speed", speed);
    base_->setParam("crouch", frame.bentLow ? 1.0f : 0.0f);
    base_->setParam("jump", frame.jumping ? 1.0f : 0.0f);
    base_->setParam("air", airSeconds_);
    base_->update(dt, backwards_ ? -speed : speed);
    steps_ = frame.grounded ? steps_ : 0;
    anim::bindPose(skeleton_, out);
    base_->evaluate(out);
    anim::rescaleHips(out, assets_->hips, assets_->reference, skeleton_);
    hangFromEye(out);

    if (handMean_.size() == baseGraph_->clips.size()) {
        const auto meanOf = [&](u32 index, size_t side) {
            const anim::GraphState& state = baseGraph_->states[index];
            if (state.gaits.empty()) {
                return handMean_[state.clip][side];
            }
            const anim::GaitMix gait = anim::gaitMixAt(state.gaits, speed);
            return glm::mix(handMean_[state.gaits[gait.from].clip][side],
                            handMean_[state.gaits[gait.to].clip][side],
                            gait.weight);
        };
        const anim::GraphInstance::StateMix mix = base_->stateMix();
        const auto strides = [&](u32 index) {
            return baseGraph_->states[index].gaits.empty() ? 0.0f : 1.0f;
        };
        const f32 share =
            glm::smoothstep(0.0f, kSwingWhole, speed) *
            glm::mix(strides(mix.from), strides(mix.to), mix.weight);
        for (size_t side = 0; side < 2; ++side) {
            swing_[side] = (handPlace(out, side) -
                            glm::mix(meanOf(mix.from, side),
                                     meanOf(mix.to, side), mix.weight)) *
                           share;
        }
    }

    // Turned at the pelvis, the waist turned back: the chest keeps facing
    // the way he looks.
    if (assets_->hips >= 0 && waist_ >= 0 && std::abs(legTurn_) > 1.0e-3f) {
        anim::modelMatrices(skeleton_, out, jointModel_);
        const auto turnOf = [&](i32 joint) {
            return joint < 0 ? Quat { 1.0f, 0.0f, 0.0f, 0.0f }
                             : glm::normalize(glm::quat_cast(Mat3 {
                                   jointModel_[static_cast<size_t>(joint)] }));
        };
        const size_t hips = static_cast<size_t>(assets_->hips);
        const Quat turned =
            glm::angleAxis(legTurn_, Vec3 { 0.0f, 1.0f, 0.0f }) *
            turnOf(assets_->hips);
        out[static_cast<size_t>(waist_)].rotation =
            glm::normalize(glm::inverse(turned) * turnOf(waist_));
        out[hips].rotation = glm::normalize(
            glm::inverse(turnOf(skeleton_.joints[hips].parent)) * turned);
    }

    // Hung under the eye however high this stance has it, the feet on the
    // ground: the knees make up the difference.
    if (feet_.ready()) {
        anim::FootPlanter::Stance stance;
        stance.hips = assets_->hips;
        stance.floor = bodyEyeHeight_ - frame.stanceEyeHeight;
        if (head_ >= 0) {
            anim::modelMatrices(skeleton_, out, jointModel_);
            stance.rise = headRest_.y -
                          jointModel_[static_cast<size_t>(head_)][3].y +
                          frame.stanceEyeHeight - frame.standingEyeHeight;
        }
        stance.stride = base_->stride();
        stance.ahead = { std::sin(legTurn_), 0.0f, std::cos(legTurn_) };
        stance.weight = base_->planted();
        array<anim::FootPlanter::Ground, 2> ground {};
        if (frame.physics && frame.grounded) {
            ground = groundUnderFeet(*frame.physics, world_, frame.feet.y,
                                     feet_.feet(skeleton_, out, stance));
        }
        feet_.apply(skeleton_, out, stance, ground, dt);
    }
}

// The weapon has weight: when the view turns it stays behind, then swings
// back into place, a little past it.
void PlayerBody::followLook(const Frame& frame, f32 dt) {
    const Vec2 look { frame.yaw, frame.pitch };
    if (lookedAt_) {
        lag_ += Vec2 { std::remainder(look.x - lookedAt_->x,
                                      2.0f * core::kPi),
                       look.y - lookedAt_->y };
    }
    lookedAt_ = look;
    for (f32 left = std::min(dt, 0.1f); left > 0.0f; left -= 1.0f / 240.0f) {
        const f32 step = std::min(left, 1.0f / 240.0f);
        lagSpeed_ += (-kLagRate * kLagRate * lag_ -
                      2.0f * kLagDamping * kLagRate * lagSpeed_) *
                     step;
        lag_ += lagSpeed_ * step;
    }
}

PlayerBody::Clip* PlayerBody::slotOf(Set& set, const str& slot) {
    const std::pair<const char*, Clip*> slots[] = {
        { "idle", &set.idle },         { "block", &set.block },
        { "parry", &set.parry },       { "heavy", &set.heavy },
        { "thrust", &set.thrust },     { "draw", &set.unsheathe },
        { "sheathe", &set.sheathe },   { "pull", &set.pull },
        { "loose", &set.loose },
    };
    for (const auto& [name, clip] : slots) {
        if (slot == name) {
            return clip;
        }
    }
    return nullptr;
}

str PlayerBody::audition(const PlayerBodyContext& ctx, const str& slot,
                         const str& animation,
                         const vector<core::Guid>& assets) {
    if (!assets_ || !set_) {
        return "draw a melee weapon first";
    }
    Clip* target = slot == "attack" && !set_->attacks.empty()
                       ? &set_->attacks.front().clip
                       : slotOf(*set_, slot);
    if (!target) {
        return "slots: attack, idle, heavy, block, parry, thrust, draw, "
               "sheathe, pull, loose";
    }
    str known;
    for (const core::Guid& asset : assets) {
        const RigData* rig = ctx.rig(asset);
        if (!rig) {
            continue;
        }
        for (const anim::GltfClip& named : rig->clips) {
            if (named.name.find("Sword") != str::npos ||
                named.name.find("Melee") != str::npos ||
                named.name.find("Shield") != str::npos) {
                known += named.name + " ";
            }
            if (named.name != animation) {
                continue;
            }
            Clip tried;
            if (!fitClip(ctx, asset, animation, 0.0f, -1.0f, set_, tried)) {
                return "that clip's skeleton has no retargeting table";
            }
            findStrike(tried);
            traceBlade(*set_, tried);
            *target = std::move(tried);
            if (slot == "attack") {
                set_->attacks.resize(1); // it alone, swing after swing
                set_->attacks.front().chained = {};
            }
            playing_ = nullptr;
            char line[160];
            std::snprintf(line, sizeof(line),
                          "%s: %s, %.2f s, strike %.2f to %.2f s", slot.c_str(),
                          animation.c_str(),
                          static_cast<f64>(target->clip.duration),
                          static_cast<f64>(target->strikeStart),
                          static_cast<f64>(target->strikeEnd));
            return line;
        }
    }
    return "no animation named '" + animation + "'; fighting clips: " + known;
}

void PlayerBody::destroy(rhi::Device& device) {
    if (vertices_.id != 0) {
        device.destroyBuffer(vertices_);
        device.destroyBuffer(indices_);
    }
    vertices_ = {};
    indices_ = {};
    indexCount_ = 0;
    assets_ = nullptr;
    shown_ = false;
    sets_.clear();
    set_ = nullptr;
    defaultSets_ = {};
    playing_ = nullptr;
    frozen_ = nullptr;
    base_.reset();
    baseGraph_.reset();
    steps_ = 0;
    airSeconds_ = 0.0f;
    lag_ = lagSpeed_ = Vec2 { 0.0f };
    lookedAt_.reset();
    handMean_.clear();
    pose_.clear();
    before_.clear();
    transition_.stop();
    eyeTransition_.stop();
    eye_ = { anim::JointPose {} };
    eyeMotion_ = Vec3 { 0.0f };
    trailClip_ = nullptr;
}

void PlayerBody::update(const Frame& frame, f32 dt) {
    shown_ = ready() && frame.visible;
    if (!shown_) {
        eyeMotion_ = Vec3 { 0.0f };
        return;
    }
    // The camera looks along (sin yaw, ., -cos yaw); the character's front
    // is +z. Its eyes are brought to the camera's height.
    const f32 turn = 3.14159265f - frame.yaw;
    const Vec3 forward { std::sin(frame.yaw), 0.0f, -std::cos(frame.yaw) };
    const Vec3 origin =
        frame.feet - forward * kBodyBack +
        Vec3 { 0.0f, frame.eyeHeight - bodyEyeHeight_, 0.0f };
    const Mat4 facing =
        glm::rotate(Mat4 { 1.0f }, turn, Vec3 { 0.0f, 1.0f, 0.0f });
    world_ = glm::translate(Mat4 { 1.0f }, origin) * facing;
    // From the eye: the eye's height cancels out of it, what is left is the
    // small gap between the eye and the feet it stands over.
    const Vec3 over { frame.feet.x - frame.eye.x,
                      frame.feet.y + frame.eyeHeight - frame.eye.y,
                      frame.feet.z - frame.eye.z };
    fromEye_ = glm::translate(Mat4 { 1.0f },
                              over - forward * kBodyBack -
                                  Vec3 { 0.0f, bodyEyeHeight_, 0.0f }) *
               facing;

    // Which clip, and where in it.
    held_ = set_ != nullptr && frame.weapon != nullptr;
    const gameplay::SwingPhase phase =
        held_ && frame.swing ? frame.swing->phase : gameplay::SwingPhase::Idle;
    const bool swinging = phase != gameplay::SwingPhase::Idle;
    const gameplay::CarryPhase carried = frame.carry.phase;
    const bool taking = held_ && !swinging &&
                        carried == gameplay::CarryPhase::Drawing &&
                        set_->unsheathe.clip.duration > 0.0f;
    const bool stowing = held_ && !swinging &&
                         carried == gameplay::CarryPhase::Sheathing &&
                         set_->sheathe.clip.duration > 0.0f;
    const bool guarding = held_ && !swinging && !taking && !stowing &&
                          frame.swing && frame.swing->guardSeconds >= 0.0f &&
                          set_->block.clip.duration > 0.0f;
    const f32 guardHit = guarding ? frame.swing->guardHit : -1.0f;
    const bool parrying =
        guardHit >= 0.0f && guardHit < set_->parry.clip.duration;
    const bool struckAgain = parrying && guardHit < lastGuardHit_;
    lastGuardHit_ = parrying ? guardHit : 1.0e9f;
    const u32 combo = swinging ? frame.swing->combo : 0;
    const bool newSwing =
        phase == gameplay::SwingPhase::Windup &&
        (lastPhase_ != gameplay::SwingPhase::Windup || combo != lastCombo_);
    if (newSwing) {
        charged_ = false;
        const Vec2 over { frame.velocity.x, frame.velocity.z };
        thrusting_ = combo == 0 && set_->thrust.clip.duration > 0.0f &&
                     glm::length(over) > kRunsThrough;
    }
    charged_ |= phase == gameplay::SwingPhase::Charging &&
                frame.swing->t >= kShowsCharge;
    lastPhase_ = phase;
    lastCombo_ = combo;

    const Clip* clip = &idle_;
    if (swinging && set_->attacks.empty()) {
        clip = &set_->idle;
    } else if (swinging) {
        const Attack& attack = set_->attacks[combo % set_->attacks.size()];
        clip = charged_ && set_->heavy.clip.duration > 0.0f ? &set_->heavy
               : thrusting_ && combo == 0 ? &set_->thrust
               : combo > 0 && attack.chained.clip.duration > 0.0f
                   ? &attack.chained
                   : &attack.clip;
    } else if (held_) {
        clip = taking                 ? &set_->unsheathe
               : stowing              ? &set_->sheathe
               : parrying             ? &set_->parry
               : guarding             ? &set_->block
               : frame.pull >= 0.0f && set_->pull.clip.duration > 0.0f
                   ? &set_->pull
               : frame.nocking >= 0.0f && set_->loose.clip.duration > 0.0f
                   ? &set_->loose
                   : &set_->idle;
    }
    const bool afterParry = held_ && playing_ == &set_->parry;
    const bool changed = clip != playing_ || newSwing || struckAgain;
    const bool fromPose = changed && playing_ && !pose_.empty();
    if (changed) {
        // Past a parry the guard is up already.
        time_ = afterParry && clip == &set_->block
                    ? std::max(clip->holdFrom, 0.0f)
                    : 0.0f;
        playing_ = clip;
    }

    const f32 duration = clip->clip.duration;
    f32 time = 0.0f;
    f32 view = 1.0f;
    if (swinging) {
        const gameplay::MeleeSwing& swing = *frame.swing;
        const gameplay::SwingTiming& timing = frame.timing;
        const auto through = [&](f32 length) {
            return std::clamp(swing.t / std::max(length, 1.0e-3f), 0.0f, 1.0f);
        };
        switch (phase) {
        case gameplay::SwingPhase::Windup:
            time = clip->strikeStart * through(timing.windup);
            view = glm::mix(1.0f, set_->strikeView,
                            glm::smoothstep(0.0f, 1.0f,
                                            through(timing.windup)));
            break;
        case gameplay::SwingPhase::Charging:
            // Held cocked, the heavy drawn back to its last as it fills.
            time = clip->strikeStart;
            if (clip == &set_->heavy) {
                const f32 filled =
                    (swing.t - kShowsCharge) /
                    std::max(timing.charge - kShowsCharge, 1.0e-3f);
                time = std::max(
                    time - kChargeDraw *
                               (1.0f - glm::smoothstep(0.0f, 1.0f, filled)),
                    0.0f);
            }
            cockedAt_ = time;
            view = set_->strikeView;
            break;
        case gameplay::SwingPhase::Active:
            // Let go early, the blow starts from as far back as it got.
            time = glm::mix(clip == &set_->heavy ? cockedAt_
                                                 : clip->strikeStart,
                            clip->strikeEnd,
                            gameplay::swingSweepT(swing, timing));
            view = set_->strikeView;
            break;
        case gameplay::SwingPhase::Recovery:
            time = glm::mix(clip->strikeEnd, duration,
                            through(timing.recovery));
            view = glm::mix(set_->strikeView, 1.0f,
                            glm::smoothstep(0.0f, 1.0f,
                                            through(timing.recovery)));
            break;
        default:
            break;
        }
    } else {
        time_ += dt;
        // What the game has the clock of follows it. A guard goes up, then
        // round in its raised pose or holds the last; the idles loop.
        const f32 round = duration - clip->holdFrom;
        time = duration <= 0.0f     ? 0.0f
               : taking || stowing  ? frame.carry.done * duration
               : parrying           ? guardHit
               : guarding && clip->holdFrom >= 0.0f && round > 0.0f &&
                       time_ > clip->holdFrom
                   ? clip->holdFrom +
                         std::fmod(time_ - clip->holdFrom, round)
               : guarding           ? std::min(time_, duration)
               : held_ && clip == &set_->pull
                   ? std::clamp(frame.pull, 0.0f, 1.0f) * duration
               : held_ && clip == &set_->loose
                   ? std::clamp(frame.nocking, 0.0f, 1.0f) * duration
                   : std::fmod(time_, duration);
    }
    if (frozen_ && held_) {
        clip = playing_ = frozen_;
        time = frozenAt_;
        view = clip == &set_->idle || clip == &set_->block ? 1.0f
                                                           : set_->strikeView;
        transition_.stop();
    }
    inHand_ = held_ && time >= clip->take && time < clip->stow;
    const bool bow = held_ && set_->offHand;
    arrowPlace_ = ArrowPlace::None;
    if (bow) {
        const bool letGo = clip == &set_->loose && changed;
        std::tie(arrowPlace_, arrowWay_) = arrowAt(*clip, time);
        if (!frame.arrow) {
            arrowPlace_ = ArrowPlace::None;
        }
        const f32 onString = arrowPlace_ == ArrowPlace::String ? 1.0f : 0.0f;
        stringHold_ = letGo || frozen_ ? onString
                                       : stringHold_ + (onString - stringHold_) *
                                             (1.0f - std::exp(-kStringRate * dt));
        const bool drawn = clip == &set_->pull;
        pullSeconds_ = drawn && frame.pull >= 1.0f ? pullSeconds_ + dt : 0.0f;
        // Let go, it hums for a moment.
        stringPull_ = clip == &set_->loose && !frozen_
                          ? 0.09f * std::exp(-time * 26.0f) *
                                std::abs(std::cos(time * 150.0f))
                          : 0.0f;
    } else {
        stringHold_ = stringPull_ = pullSeconds_ = 0.0f;
    }
    const f32 pitch = followedPitch(frame.pitch);
    anim::Pose target;
    followLook(frame, dt);
    locomotion(frame, dt, target);
    if (held_) {
        anim::Pose over;
        pose(*clip, time, over);
        if (!base_) {
            target = over;
        }
        swayShare_ += ((swinging ? kSwayInBlow : 1.0f) - swayShare_) *
                      (1.0f - std::exp(-kLegTurnRate * dt));
        array<Vec3, 2> sway;
        for (size_t side = 0; side < 2; ++side) {
            const size_t share = side == set_->weaponHand() ? 0 : 1;
            sway[side] = frozen_ ? Vec3 { 0.0f }
                                 : swing_[side] * set_->sway[share] *
                                       swayShare_;
        }
        if (bow && pullSeconds_ > 0.0f) {
            // The two arms pull against each other: they shake as one.
            const f32 most =
                kMostTremble * (1.0f - std::exp(-pullSeconds_ * 0.7f));
            const Vec3 shake { std::sin(pullSeconds_ * 23.0f) +
                                   0.6f * std::sin(pullSeconds_ * 41.0f),
                               std::sin(pullSeconds_ * 29.0f + 1.3f) +
                                   0.5f * std::sin(pullSeconds_ * 53.0f),
                               0.0f };
            sway[0] += shake * (most * 0.6f);
            sway[1] += shake * (most * 0.6f);
        }
        const f32 lagShare = frozen_ ? 0.0f : set_->lookLag * swayShare_;
        const auto eased = [&](f32 lag) {
            return kMostLag * std::tanh(lag * lagShare / kMostLag);
        };
        reach(*set_, *clip, time, view, sway,
              { eased(lag_.x), eased(lag_.y) }, { pitch, frame.headShift },
              over, target);
        if (bow) {
            holdString(*set_, clip == &set_->pull, target);
        }
    }
    if (fromPose && !frozen_) {
        // Settled by the time the strike opens: the blade that hits is the
        // clip's own.
        const f32 seconds = swinging    ? frame.timing.windup * 0.95f
                            : parrying  ? kParryFade
                            : clip == &set_->loose && held_ ? kLooseFade
                            : guarding  ? kGuardFade
                                        : kStateFade;
        transition_.start(pose_, before_, beforeDt_, target, seconds);
    }
    transition_.apply(target, dt);

    anim::Pose eyeTarget { anim::JointPose {} };
    if (!clip->eye.empty()) {
        const size_t key = std::min(
            static_cast<size_t>(std::max(time, 0.0f) * kEyeRate),
            clip->eye.size() - 1);
        const size_t next = std::min(key + 1, clip->eye.size() - 1);
        eyeTarget[0].position =
            glm::mix(clip->eye[key], clip->eye[next],
                     glm::fract(std::max(time, 0.0f) * kEyeRate));
    }
    if (fromPose && !frozen_) {
        eyeTransition_.start(eye_, eyeBefore_, beforeDt_, eyeTarget,
                             kStateFade);
    }
    eyeTransition_.apply(eyeTarget, dt);
    eyeBefore_ = eye_;
    eye_ = eyeTarget;
    // The body looks along +z with x to its left: a turn about x bows the
    // head, about y turns it left, about z leans it right.
    eyeMotion_ = { -eye_[0].position.x, -eye_[0].position.y,
                   eye_[0].position.z };
    before_ = std::move(pose_);
    beforeDt_ = dt;
    pose_ = std::move(target);

    anim::modelMatrices(skeleton_, pose_, jointModel_);
    trailClip_ = (frozen_ && held_) ||
                         phase == gameplay::SwingPhase::Active ||
                         phase == gameplay::SwingPhase::Recovery
                     ? clip
                     : nullptr;
    trailTime_ = time;
    trailOpacity_ = frame.trail;
    palette_.resize(jointModel_.size());
    for (size_t i = 0; i < jointModel_.size(); ++i) {
        palette_[i] = jointModel_[i] * skeleton_.joints[i].inverseBind;
    }

    // The blade's path was recorded for a level look.
    const Vec3 eye { 0.0f, bodyEyeHeight_, kBodyBack };
    const Vec3 tilted =
        eye + Vec3 { 0.0f, frame.headShift.y, frame.headShift.x };
    lookWorld_ = world_ * glm::translate(Mat4 { 1.0f }, tilted) *
                 glm::rotate(Mat4 { 1.0f }, -pitch, Vec3 { 1.0f, 0.0f, 0.0f }) *
                 glm::translate(Mat4 { 1.0f }, -eye);
}

void PlayerBody::extract(render::RenderSnapshot& out) const {
    if (!shown_ || palette_.empty()) {
        return;
    }
    extractTrail(out);
    out.skinned.push_back({ kPlayerBodyId, world_, Vec4 { 1.0f }, vertices_,
                            indices_, indexCount_, palette_,
                            { skin_ }, true, fromEye_ });
}

// The ribbon the blade left over the last instants: read from the clip's own
// path, so it is whole however few frames the strike was given.
void PlayerBody::extractTrail(render::RenderSnapshot& out) const {
    if (!trailClip_ || trailOpacity_ <= 0.0f || trailClip_->blade.size() < 2) {
        return;
    }
    const vector<Clip::Blade>& path = trailClip_->blade;
    const f32 since = trailTime_ - trailClip_->strikeStart;
    const f32 head = std::min(since * kTrailRate,
                              static_cast<f32>(path.size() - 1));
    const f32 tail = std::max((since - kTrailSeconds) * kTrailRate, 0.0f);
    // It goes out as a whole when the blade slows down, never from the
    // blade's side: a smear that lets go of its edge is a ghost.
    const f32 over = since - (trailClip_->strikeEnd - trailClip_->strikeStart);
    const f32 opacity =
        trailOpacity_ *
        (1.0f - glm::smoothstep(-0.02f, kTrailTail * 0.9f, over));
    if (opacity < 0.005f) {
        return;
    }
    const auto at = [&](f32 key) {
        const size_t before =
            std::min(static_cast<size_t>(key), path.size() - 2);
        const f32 t = key - static_cast<f32>(before);
        const Clip::Blade& a = path[before];
        const Clip::Blade& b = path[before + 1];
        const f32 age = (since * kTrailRate - key) /
                        (kTrailSeconds * kTrailRate);
        const f32 young = std::clamp(1.0f - age, 0.0f, 1.0f);
        return std::pair { Clip::Blade { glm::mix(a.grip, b.grip, t),
                                         glm::mix(a.tip, b.tip, t) },
                           opacity * young * young };
    };
    const auto world = [&](const Vec3& point, f32 w) {
        return Vec4 { Vec3 { lookWorld_ * Vec4 { point, 1.0f } }, w };
    };
    for (f32 key = tail; key + 1.0e-3f < head; key += 1.0f) {
        const auto [from, fromOpacity] = at(key);
        const auto [to, toOpacity] = at(std::min(key + 1.0f, head));
        if (fromOpacity + toOpacity < 0.005f) {
            continue;
        }
        out.fxTrails.push_back({ world(from.grip, fromOpacity),
                                 world(from.tip, 0.0f),
                                 world(to.grip, toOpacity),
                                 world(to.tip, 0.0f) });
    }
}

std::optional<Mat4> PlayerBody::weaponSocket() const {
    return socketIn(world_);
}

std::optional<Mat4> PlayerBody::weaponSocketFromEye() const {
    return socketIn(fromEye_);
}

std::optional<Mat4> PlayerBody::socketIn(const Mat4& space) const {
    if (!shown_ || !held_ || !inHand_ || !set_) {
        return std::nullopt;
    }
    const i32 hand = hands_[set_->weaponHand()];
    if (hand < 0 || static_cast<size_t>(hand) >= jointModel_.size()) {
        return std::nullopt;
    }
    return space * socketOf(*set_, jointModel_);
}

std::optional<Mat4> PlayerBody::arrowFromEye() const {
    if (arrowPlace_ == ArrowPlace::None || hands_[0] < 0) {
        return std::nullopt;
    }
    const std::optional<Mat4> bow = socketIn(fromEye_);
    if (!bow) {
        return std::nullopt;
    }
    const auto at = [&](const Vec3& place) {
        return Vec3 { *bow * Vec4 { place, 1.0f } };
    };
    const Mat4 hand = fromEye_ *
                      jointModel_[static_cast<size_t>(hands_[0])] * handFrame_;
    const bool strung = arrowPlace_ == ArrowPlace::String;
    // On its way to the string the hand has it by the nock.
    const Vec3 onString =
        at({ 0.0f, kArrowRest, -glm::mix(kBowBrace, kBowDraw, stringPull_) });
    const Vec3 nock =
        glm::mix(Vec3 { hand[3] }, onString, strung ? 1.0f : 0.0f);
    const Vec3 shelf = at({ kArrowAside, kArrowRest, 0.0f });
    Vec3 along = glm::normalize(shelf - nock);
    if (!strung) {
        // Out of the quiver it hangs from the fingers, then swings up.
        const Vec3 hangs = glm::normalize(Vec3 { hand[1] });
        along = glm::normalize(glm::mix(
            hangs, along, glm::smoothstep(0.25f, 0.85f, arrowWay_)));
    }
    const Vec3 side = glm::normalize(Vec3 { (*bow)[0] });
    const Vec3 up = glm::normalize(glm::cross(side, along));
    return Mat4 { Vec4 { glm::cross(along, up), 0.0f }, Vec4 { along, 0.0f },
                  Vec4 { up, 0.0f }, Vec4 { nock, 1.0f } };
}

bool PlayerBody::hold(const str& slot, f32 seconds) {
    frozen_ = nullptr;
    if (slot.empty() || !set_) {
        return slot.empty();
    }
    const Clip* clip = slotOf(*set_, slot);
    if (!clip) {
        const size_t attack = static_cast<size_t>(std::atoi(slot.c_str()));
        if (attack >= set_->attacks.size()) {
            return false;
        }
        clip = slot.ends_with('c') ? &set_->attacks[attack].chained
                                   : &set_->attacks[attack].clip;
        if (clip->clip.duration <= 0.0f) {
            return false;
        }
    }
    frozen_ = clip;
    frozenAt_ = seconds;
    return true;
}

bool PlayerBody::setView(f32 raiseDegrees, const Vec3& offset,
                         f32 strikeView) {
    if (!set_) {
        return false;
    }
    set_->viewRaise = glm::radians(raiseDegrees);
    set_->viewOffset = offset;
    set_->strikeView = std::clamp(strikeView, 0.0f, 1.0f);
    return true;
}

} // namespace game
