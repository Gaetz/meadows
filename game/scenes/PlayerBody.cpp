#include "game/scenes/PlayerBody.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include "data/forms/AnimForms.hpp"
#include "data/forms/FormQuery.hpp"
#include "engine/anim/Retarget.hpp"
#include "engine/core/Log.hpp"
#include "engine/rhi/Device.hpp"
#include "game/scenes/NpcDirector.hpp" // kSwordGrip, RigData
#include "gameplay/actors/CharacterForms.hpp"

namespace game {

namespace {

// The body in the snapshot: an id no entity carries.
constexpr u64 kPlayerBodyId = 0xC4A2AC70B0D10000ull;
// The body stands a little behind the eye: its chest out of the near
// plane, its arms still in view. [cpp-tuning]
constexpr f32 kBodyBack = 0.16f;
constexpr f32 kStateFade = 0.12f; // seconds between two clip families

} // namespace

bool PlayerBody::fetchClip(const PlayerBodyContext& ctx, const char* editorId,
                           Clip& out) {
    out = {};
    const data::AnimClipForm* form = nullptr;
    data::forEach<data::AnimClipForm>(
        ctx.forms, [&](const data::AnimClipForm& clip) {
            if (clip.editorId == editorId) {
                form = &clip;
            }
        });
    if (!form) {
        LOG_WARN("player body: no AnimClipForm named '{}'", editorId);
        return false;
    }
    const RigData* rig = ctx.rig(form->asset);
    if (!rig) {
        return false;
    }
    for (const anim::GltfClip& named : rig->clips) {
        if (named.name != form->animationName) {
            continue;
        }
        const anim::AnimClip* fitted = ctx.characters.retargeted(
            ctx.forms, *assets_, form->asset, named.name, rig->skeleton,
            named.clip);
        if (!fitted) {
            return false;
        }
        out.clip = form->end > form->start
                       ? anim::sliceClip(*fitted, form->start, form->end)
                       : *fitted;
        return true;
    }
    LOG_WARN("player body: no animation '{}' for '{}'", form->animationName,
             editorId);
    return false;
}

void PlayerBody::pose(const Clip& clip, f32 time, anim::Pose& out) const {
    anim::bindPose(skeleton_, out);
    if (clip.clip.duration > 0.0f) {
        anim::samplePose(clip.clip, std::clamp(time, 0.0f, clip.clip.duration),
                         out);
        anim::rescaleHips(out, assets_->hips, assets_->reference, skeleton_);
    }
}

// Where the blade moves fastest: the strike. The swing's active window is
// laid over it, the wind-up before, the recovery after.
void PlayerBody::findStrike(Clip& clip) const {
    const f32 duration = clip.clip.duration;
    clip.strikeStart = duration * 0.35f;
    clip.strikeEnd = duration * 0.6f;
    if (duration <= 0.0f || handJoint_ < 0) {
        return;
    }
    constexpr int kSamples = 48;
    vector<Vec3> tip(kSamples + 1);
    anim::Pose sampled;
    vector<Mat4> model;
    for (int i = 0; i <= kSamples; ++i) {
        pose(clip, duration * static_cast<f32>(i) / kSamples, sampled);
        anim::modelMatrices(skeleton_, sampled, model);
        const Mat4 socket = model[static_cast<size_t>(handJoint_)] *
                            assets_->weaponHandFrame * kSwordGrip;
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
    skeleton_ = std::move(baked.skeleton);
    handJoint_ = skeleton_.findJoint("hand_r");
    // Parents come first: a joint is of the upper body when its parent is.
    upperBody_.assign(skeleton_.joints.size(), 0);
    const i32 chest = skeleton_.findJoint("spine_03");
    for (size_t i = 0; i < skeleton_.joints.size(); ++i) {
        const i32 parent = skeleton_.joints[i].parent;
        upperBody_[i] = static_cast<i32>(i) == chest ||
                        (parent >= 0 && upperBody_[static_cast<size_t>(parent)]);
    }

    f32 top = 0.0f;
    for (const render::SkinnedVertex& vertex : baked.mesh.vertices) {
        top = std::max(top, vertex.position.y);
    }
    bodyEyeHeight_ = top * 0.935f;

    // Seen from the eyes, a body is its arms and, looking down, its legs.
    // The chest, the neck and the head go: the camera stands inside them,
    // and the arms are carried before the eye on their own (update).
    // A triangle stays when its three corners ride the same group above
    // all — the forearms and the hands (an upper arm would show where it
    // was cut from the shoulder), or the pelvis and the legs.
    vector<u8> group(skeleton_.joints.size(), 0); // 1 = arm, 2 = lower body
    for (size_t j = 0; j < skeleton_.joints.size(); ++j) {
        const str& name = skeleton_.joints[j].name;
        const bool arm = name.starts_with("lowerarm") ||
                         name.starts_with("hand") ||
                         name.starts_with("thumb") ||
                         name.starts_with("index") ||
                         name.starts_with("middle") ||
                         name.starts_with("ring") || name.starts_with("pinky");
        const bool lower = name == "pelvis" || name.starts_with("thigh") ||
                           name.starts_with("calf") ||
                           name.starts_with("foot") || name.starts_with("ball");
        group[j] = arm ? 1 : lower ? 2 : 0;
    }
    const auto groupOf = [&](u32 index) -> u8 {
        const render::SkinnedVertex& vertex = baked.mesh.vertices[index];
        f32 weight[3] { 0.0f, 0.0f, 0.0f };
        for (int i = 0; i < 4; ++i) {
            const size_t joint = static_cast<size_t>(vertex.joints[i] + 0.5f);
            if (joint < group.size()) {
                weight[group[joint]] += vertex.weights[i];
            }
        }
        return weight[1] > 0.5f ? 1 : weight[2] > 0.5f ? 2 : 0;
    };
    vector<u32> indices;
    for (const character::Section& section : baked.sections) {
        if (section.name != "skin") {
            continue;
        }
        for (u32 i = section.firstIndex;
             i + 2 < section.firstIndex + section.indexCount; i += 3) {
            const u32 a = baked.mesh.indices[i];
            const u32 b = baked.mesh.indices[i + 1];
            const u32 c = baked.mesh.indices[i + 2];
            const u8 kept = groupOf(a);
            if (kept == 0 || groupOf(b) != kept || groupOf(c) != kept) {
                continue;
            }
            indices.push_back(a);
            indices.push_back(b);
            indices.push_back(c);
        }
    }
    if (indices.empty()) {
        assets_ = nullptr;
        return false;
    }
    vertices_ = ctx.device.createBuffer(
        { .usage = rhi::BufferUsage::Vertex,
          .size = baked.mesh.vertices.size() * sizeof(render::SkinnedVertex) },
        baked.mesh.vertices.data());
    indices_ = ctx.device.createBuffer(
        { .usage = rhi::BufferUsage::Index,
          .size = indices.size() * sizeof(u32) },
        indices.data());
    indexCount_ = static_cast<u32>(indices.size());
    render::RenderSnapshot::SkinnedPart skin;
    skin.indexCount = indexCount_;
    skin.tint = look->skinTint;
    skin.albedoTexture = look->skinTexture;
    skin.material = 1;
    parts_ = { skin };

    fetchClip(ctx, "CharIdle", idle_);
    fetchClip(ctx, "PlayerSwordIdle", swordIdle_);
    fetchClip(ctx, "PlayerSwordAttack", swordAttack_);
    fetchClip(ctx, "PlayerSwordBlock", swordBlock_);
    findStrike(swordAttack_);
    LOG_INFO("player body built — attack clip {:.2f} s, strike from {:.2f} "
             "to {:.2f} s", swordAttack_.clip.duration,
             swordAttack_.strikeStart, swordAttack_.strikeEnd);
    state_ = -1;
    blend_ = 1.0f;
    return true;
}

str PlayerBody::audition(const PlayerBodyContext& ctx, const str& slot,
                         const str& animation,
                         const vector<core::Guid>& assets) {
    if (!assets_) {
        return "no player body yet (enter play first)";
    }
    Clip* target = slot == "idle" ? &swordIdle_
                   : slot == "attack" ? &swordAttack_
                   : slot == "block" ? &swordBlock_ : nullptr;
    if (!target) {
        return "slots: idle, attack, block";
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
            const anim::AnimClip* fitted = ctx.characters.retargeted(
                ctx.forms, *assets_, asset, named.name, rig->skeleton,
                named.clip);
            if (!fitted) {
                return "that clip's skeleton has no retargeting table";
            }
            target->clip = *fitted;
            findStrike(*target);
            state_ = -1;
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
}

void PlayerBody::update(const Frame& frame, f32 dt) {
    shown_ = ready() && frame.visible;
    if (!shown_) {
        return;
    }
    // Which clip, and where in it.
    const gameplay::MeleeSwing* swing = frame.swing;
    const bool swinging =
        swing && swing->phase != gameplay::SwingPhase::Idle &&
        frame.weaponDrawn && swordAttack_.clip.duration > 0.0f;
    blocking_ = swing && swing->guardSeconds >= 0.0f && frame.weaponDrawn;
    const i32 state = swinging ? 2 : blocking_ ? 3 : frame.weaponDrawn ? 1 : 0;
    if (state != state_) {
        if (state_ >= 0) {
            blendFrom_ = pose_;
            blend_ = 0.0f;
        }
        state_ = state;
        time_ = 0.0f;
    }
    anim::Pose target;
    if (swinging) {
        const Clip& clip = swordAttack_;
        const gameplay::SwingTiming& timing = frame.timing;
        f32 time = 0.0f;
        switch (swing->phase) {
        case gameplay::SwingPhase::Windup:
            time = clip.strikeStart *
                   std::clamp(swing->t / std::max(timing.windup, 1.0e-3f),
                              0.0f, 1.0f);
            break;
        case gameplay::SwingPhase::Charging:
            time = clip.strikeStart; // held cocked
            break;
        case gameplay::SwingPhase::Active:
            time = glm::mix(clip.strikeStart, clip.strikeEnd,
                            gameplay::swingSweepT(*swing, timing));
            break;
        case gameplay::SwingPhase::Recovery:
            time = glm::mix(clip.strikeEnd, clip.clip.duration,
                            std::clamp(swing->t /
                                           std::max(timing.recovery, 1.0e-3f),
                                       0.0f, 1.0f));
            break;
        default:
            break;
        }
        pose(clip, time, target);
    } else {
        const Clip& clip = blocking_ && swordBlock_.clip.duration > 0.0f
                               ? swordBlock_
                               : frame.weaponDrawn ? swordIdle_ : idle_;
        time_ += dt;
        const f32 duration = clip.clip.duration;
        // A guard holds its last pose; the idles loop.
        const f32 time = duration <= 0.0f
                             ? 0.0f
                             : blocking_ ? std::min(time_, duration)
                                         : std::fmod(time_, duration);
        pose(clip, time, target);
    }
    if (blend_ < 1.0f && blendFrom_.size() == target.size()) {
        blend_ = std::min(blend_ + dt / kStateFade, 1.0f);
        anim::blendPose(blendFrom_, target, blend_, pose_);
    } else {
        pose_ = std::move(target);
    }

    // The arms turn with the look, about the eye: seen from the eye they
    // stay where the clip put them whether one looks up or down, as a
    // weapon held before the face does. The torso below stays upright —
    // leaning it would swing the back into view. A drawn weapon is carried
    // higher than the clip holds it, which was posed to be seen from
    // outside: raised into the lower part of the view.
    anim::modelMatrices(skeleton_, pose_, jointModel_);
    const f32 carry = frame.weaponDrawn ? carryRaise : 0.0f;
    const Vec3 eye { 0.0f, bodyEyeHeight_, kBodyBack };
    // The character faces +z: looking up is a turn about -x.
    const Mat4 turnWithLook =
        glm::translate(Mat4 { 1.0f }, eye) *
        glm::rotate(Mat4 { 1.0f }, -(frame.pitch + carry),
                    Vec3 { 1.0f, 0.0f, 0.0f }) *
        glm::translate(Mat4 { 1.0f },
                       -eye + Vec3 { 0.0f, 0.0f,
                                     frame.weaponDrawn ? carryForward : 0.0f });
    for (size_t i = 0; i < jointModel_.size(); ++i) {
        if (upperBody_[i]) {
            jointModel_[i] = turnWithLook * jointModel_[i];
        }
    }
    palette_.resize(jointModel_.size());
    for (size_t i = 0; i < jointModel_.size(); ++i) {
        palette_[i] = jointModel_[i] * skeleton_.joints[i].inverseBind;
    }

    // The camera looks along (sin yaw, ., -cos yaw); the character's front
    // is +z. Its eyes are brought to the camera's height.
    const f32 turn = 3.14159265f - frame.yaw;
    const Vec3 forward { std::sin(frame.yaw), 0.0f, -std::cos(frame.yaw) };
    const Vec3 origin =
        frame.feet - forward * kBodyBack +
        Vec3 { 0.0f, frame.eyeHeight - bodyEyeHeight_, 0.0f };
    world_ = glm::translate(Mat4 { 1.0f }, origin) *
             glm::rotate(Mat4 { 1.0f }, turn, Vec3 { 0.0f, 1.0f, 0.0f });
}

void PlayerBody::extract(render::RenderSnapshot& out) const {
    if (!shown_ || palette_.empty()) {
        return;
    }
    out.skinned.push_back({ kPlayerBodyId, world_, Vec4 { 1.0f }, vertices_,
                            indices_, indexCount_, palette_, parts_ });
}

std::optional<Mat4> PlayerBody::weaponSocket() const {
    if (!shown_ || handJoint_ < 0 ||
        static_cast<size_t>(handJoint_) >= jointModel_.size()) {
        return std::nullopt;
    }
    return world_ * jointModel_[static_cast<size_t>(handJoint_)] *
           assets_->weaponHandFrame *
           (blocking_ ? kSwordGuardGrip : kSwordGrip);
}

} // namespace game
